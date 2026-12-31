// Low-Latency AAudio Host Bridge
// Routes guest audio PCM streams directly into Android's NDK AAudio low-latency
// output path (automatically supporting Redmi Note 15 Pro stereo Dolby speakers,
// USB-C audio, and Bluetooth headphones with zero root or BT HAL hacks!).

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <mutex>

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  "FiveOSAudio", __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "FiveOSAudio", __VA_ARGS__)

namespace fiveos::host {

namespace {

constexpr uint32_t kRingCapacitySamples = 48000 * 2;  // 1 sec stereo 48kHz ring
int16_t g_ring[kRingCapacitySamples] = {};
std::atomic<uint32_t> g_ring_r{0};
std::atomic<uint32_t> g_ring_w{0};
std::atomic<bool> g_audio_running{false};
AAudioStream* g_stream = nullptr;
int g_audio_listen_fd = -1;
pthread_t g_audio_thread{};
bool g_audio_thread_started = false;
std::mutex g_audio_mu;

static aaudio_data_callback_result_t on_audio_data(
    AAudioStream* /*stream*/, void* /*userData*/, void* audioData, int32_t numFrames) {
    auto* out = reinterpret_cast<int16_t*>(audioData);
    uint32_t needed = static_cast<uint32_t>(numFrames) * 2U;
    uint32_t r = g_ring_r.load(std::memory_order_relaxed);
    uint32_t w = g_ring_w.load(std::memory_order_acquire);
    uint32_t avail = w - r;

    uint32_t copy = avail < needed ? avail : needed;
    for (uint32_t i = 0; i < copy; ++i) {
        out[i] = g_ring[(r + i) % kRingCapacitySamples];
    }
    if (copy < needed) {
        memset(out + copy, 0, (needed - copy) * sizeof(int16_t));
    }
    g_ring_r.store(r + copy, std::memory_order_release);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void* audio_socket_loop(void* /*arg*/) {
    int16_t tmp[2048];
    while (g_audio_running.load(std::memory_order_acquire)) {
        pollfd pfd{g_audio_listen_fd, POLLIN, 0};
        if (poll(&pfd, 1, 200) <= 0) continue;

        int cfd = accept4(g_audio_listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) continue;
        ALOGI("Guest audio client connected");

        while (g_audio_running.load(std::memory_order_acquire)) {
            ssize_t n = recv(cfd, tmp, sizeof(tmp), 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;

            uint32_t samples = static_cast<uint32_t>(n) / sizeof(int16_t);
            uint32_t w = g_ring_w.load(std::memory_order_relaxed);
            uint32_t r = g_ring_r.load(std::memory_order_acquire);
            uint32_t free_space = kRingCapacitySamples - (w - r);
            if (samples > free_space) samples = free_space;
            for (uint32_t i = 0; i < samples; ++i) {
                g_ring[(w + i) % kRingCapacitySamples] = tmp[i];
            }
            g_ring_w.store(w + samples, std::memory_order_release);
        }
        close(cfd);
    }
    return nullptr;
}

}  // namespace

bool audio_bridge_start(const char* socket_path) {
    std::lock_guard<std::mutex> lk(g_audio_mu);
    if (g_audio_running.load()) return true;

    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
        ALOGE("AAudio_createStreamBuilder failed");
        return false;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, 48000);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setDataCallback(builder, on_audio_data, nullptr);

    aaudio_result_t res = AAudioStreamBuilder_openStream(builder, &g_stream);
    AAudioStreamBuilder_delete(builder);
    if (res != AAUDIO_OK || !g_stream) {
        ALOGE("AAudioStreamBuilder_openStream failed: %d", res);
        return false;
    }
    AAudioStream_requestStart(g_stream);

    unlink(socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, socket_path, sizeof(addr.sun_path) - 1);
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 || listen(fd, 2) < 0) {
        close(fd);
        return false;
    }
    g_audio_listen_fd = fd;
    g_audio_running.store(true, std::memory_order_release);
    if (pthread_create(&g_audio_thread, nullptr, audio_socket_loop, nullptr) == 0) {
        g_audio_thread_started = true;
    }
    ALOGI("AAudio low-latency bridge active at %s (48kHz stereo)", socket_path);
    return true;
}

void audio_bridge_stop() {
    std::lock_guard<std::mutex> lk(g_audio_mu);
    g_audio_running.store(false, std::memory_order_release);
    if (g_audio_thread_started) {
        pthread_join(g_audio_thread, nullptr);
        g_audio_thread_started = false;
    }
    if (g_audio_listen_fd >= 0) {
        close(g_audio_listen_fd);
        g_audio_listen_fd = -1;
    }
    if (g_stream) {
        AAudioStream_requestStop(g_stream);
        AAudioStream_close(g_stream);
        g_stream = nullptr;
    }
}

}  // namespace fiveos::host
