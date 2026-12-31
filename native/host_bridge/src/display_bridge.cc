// Zero-Copy 120Hz Display Bridge (AHardwareBuffer + ASurfaceControl + ASurfaceTransaction)
//
// Features:
//  - Allocates real hardware DMA-BUF buffers via public Android NDK AHardwareBuffer_allocate()
//  - Shares handles zero-copy with guest processes via AHardwareBuffer_sendHandleToUnixSocket()
//  - Presents guest layers directly to host Hardware Composer via ASurfaceTransaction
//    with hardware sync_file fences, Choreographer VSYNC phase locking, and Android 14+ HDR
//  - Hardware DPU Adaptive Resolution Scaling tuned for MediaTek Mali-G57 MC2 (Redmi Note 15 Pro 4G):
//    renders guest at 720p/900p/1080p and lets the DPU scale cleanly to 1080x2392@120Hz for FREE!
//  - Built-in Zero-Copy 120Hz AHardwareBuffer Live Benchmark & Demo Renderer so users can
//    validate 120Hz zero-copy scanout immediately on their device.

#include "bridge_protocol.h"

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/surface_control.h>
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "FiveOSDisplay", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FiveOSDisplay", __VA_ARGS__)

namespace fiveos::host {

namespace {

using SetHdrBrightnessFn = void (*)(ASurfaceTransaction*, ASurfaceControl*, float, float);
using SetDataSpaceFn     = void (*)(ASurfaceTransaction*, ASurfaceControl*, int32_t);
using SetFrameRateFn     = void (*)(ASurfaceTransaction*, ASurfaceControl*, float, int8_t);

struct DynamicNdkFns {
    SetHdrBrightnessFn set_hdr_brightness = nullptr;
    SetDataSpaceFn     set_data_space = nullptr;
    SetFrameRateFn     set_frame_rate = nullptr;
    bool resolved = false;

    void resolve() {
        if (resolved) return;
        resolved = true;
        void* lib = dlopen("libandroid.so", RTLD_NOW);
        if (!lib) return;
        set_hdr_brightness = reinterpret_cast<SetHdrBrightnessFn>(
            dlsym(lib, "ASurfaceTransaction_setExtendedRangeBrightness"));
        set_data_space = reinterpret_cast<SetDataSpaceFn>(
            dlsym(lib, "ASurfaceTransaction_setBufferDataSpace"));
        set_frame_rate = reinterpret_cast<SetFrameRateFn>(
            dlsym(lib, "ASurfaceTransaction_setFrameRate"));
    }
};

static DynamicNdkFns g_ndk{};

static uint64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

struct HostedBuffer {
    uint64_t id = 0;
    AHardwareBuffer* ahb = nullptr;
    uint32_t w = 0;
    uint32_t h = 0;
    uint32_t stride = 0;
    uint32_t format = 0;
};

struct DisplayState {
    std::mutex mu;
    ANativeWindow* host_window = nullptr;
    ASurfaceControl* root_sc = nullptr;
    ASurfaceControl* layer_sc[bridge::kMaxLayers] = {};
    bool layer_visible[bridge::kMaxLayers] = {};

    uint32_t panel_w = 1080;
    uint32_t panel_h = 2392;
    uint32_t render_w = 720;   // Default Mali-G57 MC2 sweet-spot (DPU-scaled to 1080x2392!)
    uint32_t render_h = 1594;
    uint32_t panel_hz = 120;
    uint32_t scale_percent = 75;

    std::atomic<bool> visible{false};
    std::atomic<bool> running{false};
    std::atomic<bool> demo_mode{false};
    std::atomic<uint64_t> last_vsync_ns{0};
    std::atomic<uint64_t> vsync_period_ns{8333333ULL};

    int listen_fd = -1;
    int client_fd = -1;
    pthread_t server_thread{};
    pthread_t demo_thread{};
    bool server_started = false;
    bool demo_started = false;

    uint64_t next_buf_id = 1;
    std::unordered_map<uint64_t, HostedBuffer> buffers;

    bridge::MtkSafeFrameStats stats{};
    uint64_t fps_window_start_ns = 0;
    uint32_t fps_window_frames = 0;
};

static DisplayState g_disp{};

static void release_surface_controls_locked() {
    for (uint32_t i = 0; i < bridge::kMaxLayers; ++i) {
        if (g_disp.layer_sc[i]) {
            ASurfaceControl_release(g_disp.layer_sc[i]);
            g_disp.layer_sc[i] = nullptr;
            g_disp.layer_visible[i] = false;
        }
    }
    if (g_disp.root_sc) {
        ASurfaceControl_release(g_disp.root_sc);
        g_disp.root_sc = nullptr;
    }
    if (g_disp.host_window) {
        ANativeWindow_release(g_disp.host_window);
        g_disp.host_window = nullptr;
    }
}

struct InFlightTx {
    uint64_t seq;
    uint64_t submit_ns;
    int client_fd;
};

static void on_transaction_complete(void* ctx, ASurfaceTransactionStats* stats) {
    auto* tx = reinterpret_cast<InFlightTx*>(ctx);
    uint64_t elapsed_us = (now_ns() - tx->submit_ns) / 1000ULL;
    g_disp.stats.avg_present_us = static_cast<uint32_t>(
        (g_disp.stats.avg_present_us * 7U + static_cast<uint32_t>(elapsed_us)) / 8U);

    // Notify guest compositor that the frame has latched on the DPU
    if (tx->client_fd >= 0 && tx->seq > 0) {
        bridge::MsgHeader hdr{bridge::kProtoMagic, bridge::MSG_FRAME_DONE, sizeof(uint64_t), 0};
        struct iovec iov[2] = {{&hdr, sizeof(hdr)}, {&tx->seq, sizeof(tx->seq)}};
        msghdr mh{};
        mh.msg_iov = iov;
        mh.msg_iovlen = 2;
        sendmsg(tx->client_fd, &mh, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
    (void)stats;
    delete tx;
}

static bool recv_exact_with_fds(int fd, void* buf, size_t len, int* out_fds, int max_fds, int& got_fds) {
    got_fds = 0;
    auto* p = reinterpret_cast<uint8_t*>(buf);
    size_t done = 0;
    while (done < len) {
        iovec iov{p + done, len - done};
        char cbuf[CMSG_SPACE(sizeof(int) * 16)];
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cbuf;
        mh.msg_controllen = sizeof(cbuf);

        ssize_t r = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        done += static_cast<size_t>(r);

        for (cmsghdr* cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                int count = static_cast<int>((cm->cmsg_len - CMSG_LEN(0)) / sizeof(int));
                auto* fds = reinterpret_cast<int*>(CMSG_DATA(cm));
                for (int i = 0; i < count; ++i) {
                    if (got_fds < max_fds) out_fds[got_fds++] = fds[i];
                    else close(fds[i]);
                }
            }
        }
    }
    return true;
}

static void record_frame_presented_locked(uint32_t layer_count) {
    uint64_t t = now_ns();
    if (g_disp.fps_window_start_ns == 0) g_disp.fps_window_start_ns = t;
    g_disp.fps_window_frames++;
    uint32_t next_frames = g_disp.stats.frames_presented + 1U;
    g_disp.stats.frames_presented = next_frames;
    g_disp.stats.active_layers = layer_count;
    g_disp.stats.render_width = g_disp.render_w;
    g_disp.stats.render_height = g_disp.render_h;
    g_disp.stats.panel_hz = g_disp.panel_hz;

    uint64_t dt = t - g_disp.fps_window_start_ns;
    if (dt >= 500000000ULL) {
        uint32_t fps_x10 = static_cast<uint32_t>(
            (static_cast<uint64_t>(g_disp.fps_window_frames) * 10000000000ULL) / dt);
        g_disp.stats.current_fps_x10 = fps_x10;
        g_disp.fps_window_start_ns = t;
        g_disp.fps_window_frames = 0;
    }
}

static void present_layers_locked(const bridge::PresentReq& req, int* fence_fds, int nfds, int client_fd) {
    if (!g_disp.visible.load(std::memory_order_acquire) || !g_disp.root_sc) {
        for (int i = 0; i < nfds; ++i) if (fence_fds[i] >= 0) close(fence_fds[i]);
        return;
    }

    g_ndk.resolve();
    ASurfaceTransaction* tx = ASurfaceTransaction_create();
    uint32_t count = req.layer_count > bridge::kMaxLayers ? bridge::kMaxLayers : req.layer_count;

    // Hardware DPU scaling factor from guest render resolution -> physical panel resolution
    float sx = static_cast<float>(g_disp.panel_w) / static_cast<float>(g_disp.render_w ? g_disp.render_w : 1);
    float sy = static_cast<float>(g_disp.panel_h) / static_cast<float>(g_disp.render_h ? g_disp.render_h : 1);

    for (uint32_t i = 0; i < count; ++i) {
        const auto& l = req.layers[i];
        ASurfaceControl* sc = g_disp.layer_sc[i];
        if (!sc) continue;

        ARect src{l.src_left, l.src_top, l.src_right, l.src_bottom};
        ARect dst{
            static_cast<int32_t>(l.dst_left * sx),
            static_cast<int32_t>(l.dst_top * sy),
            static_cast<int32_t>(l.dst_right * sx),
            static_cast<int32_t>(l.dst_bottom * sy),
        };

        ASurfaceTransaction_setZOrder(tx, sc, static_cast<int32_t>(i + 1));
        if (!g_disp.layer_visible[i]) {
            ASurfaceTransaction_setVisibility(tx, sc, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
            g_disp.layer_visible[i] = true;
            if (g_ndk.set_frame_rate) {
                g_ndk.set_frame_rate(tx, sc, static_cast<float>(g_disp.panel_hz), 0);
            }
        }

        if (l.flags & 1U) {
            // Solid color layer (no buffer needed; crop bounds set via geometry)
            float r = static_cast<float>((l.color_argb >> 16) & 0xff) / 255.0f;
            float g = static_cast<float>((l.color_argb >> 8) & 0xff) / 255.0f;
            float b = static_cast<float>(l.color_argb & 0xff) / 255.0f;
            ASurfaceTransaction_setGeometry(tx, sc, dst, dst, 0);
            ASurfaceTransaction_setColor(tx, sc, r, g, b, l.alpha, ADATASPACE_SRGB);
        } else {
            auto it = g_disp.buffers.find(l.buffer_id);
            if (it == g_disp.buffers.end() || !it->second.ahb) continue;
            int fence = -1;
            if (l.fence_fd_index >= 0 && l.fence_fd_index < nfds) {
                fence = fence_fds[l.fence_fd_index];
                fence_fds[l.fence_fd_index] = -1;
            }
            ASurfaceTransaction_setBuffer(tx, sc, it->second.ahb, fence);
            ASurfaceTransaction_setGeometry(tx, sc, src, dst, static_cast<int32_t>(l.transform));
            ASurfaceTransaction_setBufferAlpha(tx, sc, l.alpha);
            ASurfaceTransaction_setBufferTransparency(
                tx, sc, (l.flags & 2U) ? ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE
                                       : ASURFACE_TRANSACTION_TRANSPARENCY_TRANSLUCENT);
            if (l.hdr_ratio > 1.0f && g_ndk.set_hdr_brightness && g_ndk.set_data_space) {
                g_ndk.set_data_space(tx, sc, 0x18810000);  // Extended sRGB
                g_ndk.set_hdr_brightness(tx, sc, l.hdr_ratio, l.hdr_ratio);
            }
        }
    }

    for (uint32_t i = count; i < bridge::kMaxLayers; ++i) {
        if (g_disp.layer_visible[i] && g_disp.layer_sc[i]) {
            ASurfaceTransaction_setVisibility(tx, g_disp.layer_sc[i], ASURFACE_TRANSACTION_VISIBILITY_HIDE);
            g_disp.layer_visible[i] = false;
        }
    }

    // Lock presentation to host Choreographer VSYNC slot to prevent 120Hz frame doubling
    uint64_t vs = g_disp.last_vsync_ns.load(std::memory_order_relaxed);
    uint64_t vp = g_disp.vsync_period_ns.load(std::memory_order_relaxed);
    if (vs > 0 && vp > 0) {
        ASurfaceTransaction_setDesiredPresentTime(tx, static_cast<int64_t>(vs + vp));
    }

    auto* inflight = new InFlightTx{req.seq, now_ns(), client_fd};
    ASurfaceTransaction_setOnComplete(tx, inflight, on_transaction_complete);
    ASurfaceTransaction_apply(tx);
    ASurfaceTransaction_delete(tx);

    for (int i = 0; i < nfds; ++i) if (fence_fds[i] >= 0) close(fence_fds[i]);
    record_frame_presented_locked(count);
}

static void* display_server_loop(void* /*arg*/) {
    while (g_disp.running.load(std::memory_order_acquire)) {
        pollfd pfd{g_disp.listen_fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 200);
        if (pr <= 0) continue;

        int cfd = accept4(g_disp.listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) continue;
        LOGI("Guest display client connected (fd=%d)", cfd);

        {
            std::lock_guard<std::mutex> lk(g_disp.mu);
            g_disp.client_fd = cfd;
            // Push initial display geometry (with Mali-G57 adaptive render dimensions)
            bridge::MsgHeader hdr{bridge::kProtoMagic, bridge::MSG_CONFIG_DISPLAY, sizeof(bridge::DisplayConfigMsg), 0};
            bridge::DisplayConfigMsg cfg{
                g_disp.render_w, g_disp.render_h,
                g_disp.panel_w, g_disp.panel_h,
                388, g_disp.panel_hz, 1
            };
            send(cfd, &hdr, sizeof(hdr), MSG_NOSIGNAL);
            send(cfd, &cfg, sizeof(cfg), MSG_NOSIGNAL);
        }

        while (g_disp.running.load(std::memory_order_acquire)) {
            bridge::MsgHeader hdr{};
            int fds[16];
            int nfds = 0;
            if (!recv_exact_with_fds(cfd, &hdr, sizeof(hdr), fds, 16, nfds)) break;
            for (int i = 0; i < nfds; ++i) close(fds[i]);
            if (hdr.magic != bridge::kProtoMagic) break;

            if (hdr.type == bridge::MSG_ALLOC_BUFFER && hdr.payload_bytes == sizeof(bridge::AllocReq)) {
                bridge::AllocReq req{};
                if (!recv_exact_with_fds(cfd, &req, sizeof(req), fds, 16, nfds)) break;

                AHardwareBuffer_Desc desc{};
                desc.width = req.width;
                desc.height = req.height;
                desc.layers = 1;
                desc.format = req.format ? req.format : AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
                desc.usage = req.usage ? req.usage
                                       : (AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                                          AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                                          AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN);

                AHardwareBuffer* ahb = nullptr;
                int ar = AHardwareBuffer_allocate(&desc, &ahb);
                bridge::AllocResp resp{};
                if (ar == 0 && ahb) {
                    AHardwareBuffer_Desc actual{};
                    AHardwareBuffer_describe(ahb, &actual);
                    std::lock_guard<std::mutex> lk(g_disp.mu);
                    uint64_t bid = g_disp.next_buf_id++;
                    g_disp.buffers[bid] = {bid, ahb, actual.width, actual.height, actual.stride, actual.format};
                    resp = {bid, actual.stride, 0};
                    send(cfd, &resp, sizeof(resp), MSG_NOSIGNAL);
                    // Zero-copy DMA-BUF handle transfer to guest process!
                    AHardwareBuffer_sendHandleToUnixSocket(ahb, cfd);
                } else {
                    resp = {0, 0, ar ? ar : -1};
                    send(cfd, &resp, sizeof(resp), MSG_NOSIGNAL);
                }
            } else if (hdr.type == bridge::MSG_FREE_BUFFER && hdr.payload_bytes == sizeof(uint64_t)) {
                uint64_t bid = 0;
                if (!recv_exact_with_fds(cfd, &bid, sizeof(bid), fds, 16, nfds)) break;
                std::lock_guard<std::mutex> lk(g_disp.mu);
                auto it = g_disp.buffers.find(bid);
                if (it != g_disp.buffers.end()) {
                    if (it->second.ahb) AHardwareBuffer_release(it->second.ahb);
                    g_disp.buffers.erase(it);
                }
            } else if (hdr.type == bridge::MSG_PRESENT_FRAME && hdr.payload_bytes == sizeof(bridge::PresentReq)) {
                bridge::PresentReq preq{};
                int pfds[16];
                int npfds = 0;
                if (!recv_exact_with_fds(cfd, &preq, sizeof(preq), pfds, 16, npfds)) break;
                std::lock_guard<std::mutex> lk(g_disp.mu);
                present_layers_locked(preq, pfds, npfds, cfd);
            } else {
                // Skip unknown payload cleanly
                uint8_t sink[256];
                uint32_t rem = hdr.payload_bytes;
                while (rem > 0) {
                    uint32_t chunk = rem > sizeof(sink) ? sizeof(sink) : rem;
                    if (!recv_exact_with_fds(cfd, sink, chunk, fds, 16, nfds)) break;
                    rem -= chunk;
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(g_disp.mu);
            if (g_disp.client_fd == cfd) g_disp.client_fd = -1;
        }
        close(cfd);
        LOGI("Guest display client disconnected");
    }
    return nullptr;
}

// Live Zero-Copy AHardwareBuffer -> ASurfaceControl 120Hz verification loop.
// Lets the user immediately verify zero-copy DPU scaling & frame pacing on Redmi Note 15 Pro 4G!
static void* demo_zero_copy_loop(void* /*arg*/) {
    AHardwareBuffer* ring[3] = {nullptr, nullptr, nullptr};
    uint32_t w = 360;
    uint32_t h = 640;

    AHardwareBuffer_Desc desc{};
    desc.width = w;
    desc.height = h;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;

    uint64_t ids[3] = {};
    {
        std::lock_guard<std::mutex> lk(g_disp.mu);
        for (int i = 0; i < 3; ++i) {
            if (AHardwareBuffer_allocate(&desc, &ring[i]) == 0 && ring[i]) {
                AHardwareBuffer_Desc actual{};
                AHardwareBuffer_describe(ring[i], &actual);
                ids[i] = g_disp.next_buf_id++;
                g_disp.buffers[ids[i]] = {ids[i], ring[i], actual.width, actual.height, actual.stride, actual.format};
            }
        }
    }

    uint32_t frame = 0;
    while (g_disp.demo_mode.load(std::memory_order_acquire)) {
        if (!g_disp.visible.load(std::memory_order_acquire)) {
            usleep(16000);  // Zero-burn sleep when backgrounded!
            continue;
        }

        int idx = frame % 3;
        if (ring[idx]) {
            void* pixels = nullptr;
            if (AHardwareBuffer_lock(ring[idx], AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &pixels) == 0 && pixels) {
                AHardwareBuffer_Desc d{};
                AHardwareBuffer_describe(ring[idx], &d);
                auto* px = reinterpret_cast<uint32_t*>(pixels);
                float phase = static_cast<float>(frame) * 0.08f;
                int bar_y = static_cast<int>((std::sin(phase) * 0.5f + 0.5f) * static_cast<float>(h - 40));

                for (uint32_t y = 0; y < h; ++y) {
                    uint32_t row_col;
                    if (static_cast<int>(y) >= bar_y && static_cast<int>(y) < bar_y + 28) {
                        row_col = 0xFF38BDF8U;  // Smooth 120Hz cyan scan bar
                    } else {
                        uint8_t b = static_cast<uint8_t>(24 + (y * 40) / h);
                        uint8_t g = static_cast<uint8_t>(18 + ((y + frame * 2) % 64));
                        row_col = 0xFF000000U | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(g) << 8) | 0x16U;
                    }
                    uint32_t* row = px + y * d.stride;
                    for (uint32_t x = 0; x < w; ++x) row[x] = row_col;
                }
                AHardwareBuffer_unlock(ring[idx], nullptr);

                bridge::PresentReq req{};
                req.seq = 0;  // Demo mode: no socket ack
                req.layer_count = 1;
                req.layers[0].buffer_id = ids[idx];
                req.layers[0].src_right = static_cast<int32_t>(w);
                req.layers[0].src_bottom = static_cast<int32_t>(h);
                req.layers[0].dst_right = static_cast<int32_t>(g_disp.render_w);
                req.layers[0].dst_bottom = static_cast<int32_t>(g_disp.render_h);
                req.layers[0].alpha = 1.0f;
                req.layers[0].hdr_ratio = 1.0f;
                req.layers[0].flags = 2U;  // Opaque
                req.layers[0].fence_fd_index = -1;

                std::lock_guard<std::mutex> lk(g_disp.mu);
                present_layers_locked(req, nullptr, 0, -1);
            }
        }
        ++frame;
        // Pace to panel refresh rate (~8.3ms for 120Hz)
        uint64_t sleep_us = g_disp.vsync_period_ns.load(std::memory_order_relaxed) / 1000ULL;
        if (sleep_us < 4000 || sleep_us > 33333) sleep_us = 8333;
        usleep(static_cast<useconds_t>(sleep_us));
    }

    std::lock_guard<std::mutex> lk(g_disp.mu);
    for (int i = 0; i < 3; ++i) {
        if (ids[i]) {
            auto it = g_disp.buffers.find(ids[i]);
            if (it != g_disp.buffers.end()) {
                if (it->second.ahb) AHardwareBuffer_release(it->second.ahb);
                g_disp.buffers.erase(it);
            }
        }
    }
    return nullptr;
}

}  // namespace

bool display_bridge_start(const char* socket_path, uint32_t scale_percent, uint32_t refresh_hz) {
    std::lock_guard<std::mutex> lk(g_disp.mu);
    if (g_disp.server_started) return true;

    g_disp.scale_percent = (scale_percent >= 50 && scale_percent <= 100) ? scale_percent : 75;
    g_disp.panel_hz = (refresh_hz >= 60 && refresh_hz <= 144) ? refresh_hz : 120;
    g_disp.vsync_period_ns.store(1000000000ULL / g_disp.panel_hz, std::memory_order_relaxed);

    unlink(socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, socket_path, sizeof(addr.sun_path) - 1);
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 || listen(fd, 4) < 0) {
        LOGE("display_bridge bind/listen failed (%s): %s", socket_path, strerror(errno));
        close(fd);
        return false;
    }

    g_disp.listen_fd = fd;
    g_disp.running.store(true, std::memory_order_release);
    if (pthread_create(&g_disp.server_thread, nullptr, display_server_loop, nullptr) != 0) {
        close(fd);
        g_disp.listen_fd = -1;
        g_disp.running.store(false);
        return false;
    }
    g_disp.server_started = true;
    LOGI("Zero-copy Display Bridge listening at %s (scale=%u%%, hz=%u)", socket_path, g_disp.scale_percent, g_disp.panel_hz);
    return true;
}

void display_bridge_attach_surface(ANativeWindow* window, uint32_t panel_w, uint32_t panel_h) {
    std::lock_guard<std::mutex> lk(g_disp.mu);
    release_surface_controls_locked();
    if (!window) {
        g_disp.visible.store(false, std::memory_order_release);
        return;
    }

    g_disp.host_window = window;
    g_disp.panel_w = panel_w ? panel_w : static_cast<uint32_t>(ANativeWindow_getWidth(window));
    g_disp.panel_h = panel_h ? panel_h : static_cast<uint32_t>(ANativeWindow_getHeight(window));
    // Compute even render dimensions for hardware DPU scaling (Mali-G57 MC2 sweet spot!)
    g_disp.render_w = ((g_disp.panel_w * g_disp.scale_percent) / 100U) & ~1U;
    g_disp.render_h = ((g_disp.panel_h * g_disp.scale_percent) / 100U) & ~1U;
    if (g_disp.render_w < 360) g_disp.render_w = g_disp.panel_w;
    if (g_disp.render_h < 640) g_disp.render_h = g_disp.panel_h;

    g_disp.root_sc = ASurfaceControl_createFromWindow(window, "FiveOSRoot");
    if (g_disp.root_sc) {
        for (uint32_t i = 0; i < bridge::kMaxLayers; ++i) {
            char name[32];
            snprintf(name, sizeof(name), "FiveOSLayer_%u", i);
            g_disp.layer_sc[i] = ASurfaceControl_create(g_disp.root_sc, name);
            g_disp.layer_visible[i] = false;
        }
        g_disp.visible.store(true, std::memory_order_release);
        LOGI("Attached ASurfaceControl: panel=%ux%u render=%ux%u (%u%% DPU scaled @ %uHz)",
             g_disp.panel_w, g_disp.panel_h, g_disp.render_w, g_disp.render_h,
             g_disp.scale_percent, g_disp.panel_hz);
    }
}

void display_bridge_detach_surface() {
    std::lock_guard<std::mutex> lk(g_disp.mu);
    g_disp.visible.store(false, std::memory_order_release);
    release_surface_controls_locked();
}

void display_bridge_on_vsync(uint64_t vsync_ns, uint32_t refresh_hz) {
    g_disp.last_vsync_ns.store(vsync_ns, std::memory_order_relaxed);
    if (refresh_hz >= 30 && refresh_hz <= 240) {
        g_disp.panel_hz = refresh_hz;
        g_disp.vsync_period_ns.store(1000000000ULL / refresh_hz, std::memory_order_relaxed);
    }
    // Forward VSYNC tick to connected guest compositor ONLY while visible (0% burn when asleep!)
    if (!g_disp.visible.load(std::memory_order_acquire)) return;
    int cfd = g_disp.client_fd;
    if (cfd >= 0) {
        struct { bridge::MsgHeader h; uint64_t ts; uint32_t hz; uint32_t pad; } msg{
            {bridge::kProtoMagic, bridge::MSG_VSYNC_TICK, 16, 0}, vsync_ns, g_disp.panel_hz, 0
        };
        send(cfd, &msg, sizeof(msg), MSG_NOSIGNAL | MSG_DONTWAIT);
    }
}

void display_bridge_send_input(const bridge::InputEventMsg& ev) {
    int cfd = g_disp.client_fd;
    if (cfd < 0) return;
    struct { bridge::MsgHeader h; bridge::InputEventMsg ev; } msg{
        {bridge::kProtoMagic, bridge::MSG_INPUT_EVENT, sizeof(ev), 0}, ev
    };
    send(cfd, &msg, sizeof(msg), MSG_NOSIGNAL | MSG_DONTWAIT);
}

void display_bridge_set_demo(bool enable) {
    if (enable) {
        if (!g_disp.demo_mode.exchange(true)) {
            if (pthread_create(&g_disp.demo_thread, nullptr, demo_zero_copy_loop, nullptr) == 0) {
                g_disp.demo_started = true;
            }
        }
    } else {
        if (g_disp.demo_mode.exchange(false) && g_disp.demo_started) {
            pthread_join(g_disp.demo_thread, nullptr);
            g_disp.demo_started = false;
        }
    }
}

void display_bridge_get_stats(bridge::MtkSafeFrameStats& out) {
    out.frames_presented = g_disp.stats.frames_presented;
    out.current_fps_x10  = g_disp.stats.current_fps_x10;
    out.avg_present_us   = g_disp.stats.avg_present_us;
    out.active_layers    = g_disp.stats.active_layers;
    out.render_width     = g_disp.stats.render_width;
    out.render_height    = g_disp.stats.render_height;
    out.panel_hz         = g_disp.stats.panel_hz;
}

void display_bridge_stop() {
    display_bridge_set_demo(false);
    g_disp.running.store(false, std::memory_order_release);
    if (g_disp.server_started) {
        pthread_join(g_disp.server_thread, nullptr);
        g_disp.server_started = false;
    }
    std::lock_guard<std::mutex> lk(g_disp.mu);
    if (g_disp.client_fd >= 0) { close(g_disp.client_fd); g_disp.client_fd = -1; }
    if (g_disp.listen_fd >= 0) { close(g_disp.listen_fd); g_disp.listen_fd = -1; }
    release_surface_controls_locked();
    for (auto& kv : g_disp.buffers) {
        if (kv.second.ahb) AHardwareBuffer_release(kv.second.ahb);
    }
    g_disp.buffers.clear();
}

}  // namespace fiveos::host
