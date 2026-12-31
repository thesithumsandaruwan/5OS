// Deep Native Hardware, GPU, Kernel, Seccomp, and Virtualization Capability Probe
// Specifically detects MediaTek Helio G200 (MT6789) + Mali-G57 MC2 Job Manager quirks,
// Qualcomm Adreno, ARM Mali/Immortalis CSF, Samsung Exynos Xclipse, and Pixel PowerVR!

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <sstream>
#include <string>

#ifndef AF_VSOCK
#define AF_VSOCK 40
#endif

namespace fiveos::host {

namespace {

static std::string get_sysprop(const char* name) {
    char val[PROP_VALUE_MAX] = {};
    if (__system_property_get(name, val) > 0) return std::string(val);
    return "";
}

static bool can_access_file(const char* path, int mode) {
    return access(path, mode) == 0;
}

static std::string escape_json(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') {}
        else out += c;
    }
    return out;
}

struct GlesProbeOut {
    std::string vendor;
    std::string renderer;
    std::string version;
};

static void* probe_gles_worker(void* arg) {
    auto* out = reinterpret_cast<GlesProbeOut*>(arg);
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, nullptr, nullptr)) return nullptr;

    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_NONE
    };
    EGLConfig cfg{};
    EGLint ncfg = 0;
    if (eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) && ncfg > 0) {
        const EGLint pb_attr[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
        EGLContext ctx  = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
        if (surf != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, surf, surf, ctx)) {
            if (const char* s = reinterpret_cast<const char*>(glGetString(GL_VENDOR)))   out->vendor = s;
            if (const char* s = reinterpret_cast<const char*>(glGetString(GL_RENDERER))) out->renderer = s;
            if (const char* s = reinterpret_cast<const char*>(glGetString(GL_VERSION)))  out->version = s;
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
    }
    eglReleaseThread();
    return nullptr;
}

static void probe_gles_strings(std::string& vendor, std::string& renderer, std::string& version) {
    GlesProbeOut out{};
    pthread_t th{};
    if (pthread_create(&th, nullptr, probe_gles_worker, &out) == 0) {
        pthread_join(th, nullptr);
        vendor = std::move(out.vendor);
        renderer = std::move(out.renderer);
        version = std::move(out.version);
    }
}

}  // namespace

std::string run_native_hardware_probe_json() {
    utsname uts{};
    uname(&uts);

    long page_size = sysconf(_SC_PAGESIZE);
    long cpu_count = sysconf(_SC_NPROCESSORS_CONF);
    unsigned long hwcap = getauxval(AT_HWCAP);
    bool has_lse = (hwcap & (1UL << 8)) != 0;   // HWCAP_ATOMICS (ARMv8.1+)
    bool has_pac = (hwcap & (1UL << 30)) != 0;  // HWCAP_PACA (ARMv8.3+)

    // Test HyperOS / Android CPU affinity unlock (can we schedule on all cores?)
    cpu_set_t mask;
    CPU_ZERO(&mask);
    for (int i = 0; i < cpu_count && i < CPU_SETSIZE; ++i) CPU_SET(i, &mask);
    bool affinity_unlocked = (sched_setaffinity(0, sizeof(mask), &mask) == 0);

    // Test memfd_create (required for cached RAM Binder Arena)
    int mfd = static_cast<int>(syscall(SYS_memfd_create, "fiveos_probe", 1 /*MFD_CLOEXEC*/));
    bool has_memfd = (mfd >= 0);
    if (mfd >= 0) close(mfd);

    // Test AHardwareBuffer zero-copy allocation
    AHardwareBuffer_Desc d{};
    d.width = 64;
    d.height = 64;
    d.layers = 1;
    d.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    d.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    AHardwareBuffer* ahb = nullptr;
    bool has_ahb = (AHardwareBuffer_allocate(&d, &ahb) == 0 && ahb != nullptr);
    if (ahb) AHardwareBuffer_release(ahb);

    // Test AF_VSOCK availability (Engine B GPU forwarding channel)
    int vs = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
    bool has_vsock = (vs >= 0);
    if (vs >= 0) close(vs);

    // GPU driver & kernel device node probe
    std::string gpu_vendor, gpu_renderer, gpu_version;
    probe_gles_strings(gpu_vendor, gpu_renderer, gpu_version);

    bool dev_mali  = can_access_file("/dev/mali0", R_OK | W_OK);
    bool dev_kgsl  = can_access_file("/dev/kgsl-3d0", R_OK | W_OK);
    bool sphal_mali = can_access_file("/vendor/lib64/egl/libGLES_mali.so", R_OK) ||
                      can_access_file("/vendor/lib64/hw/vulkan.mali.so", R_OK);
    bool sphal_adreno = can_access_file("/vendor/lib64/egl/libGLESv2_adreno.so", R_OK) ||
                        can_access_file("/vendor/lib64/hw/vulkan.adreno.so", R_OK);

    // Classify Mali Job Manager (e.g. Mali-G57 MC2 on Redmi Note 15 Pro 4G!) vs CSF
    bool is_mali = (gpu_renderer.find("Mali") != std::string::npos || gpu_renderer.find("Immortalis") != std::string::npos);
    bool is_mali_jm = (gpu_renderer.find("G57") != std::string::npos ||
                       gpu_renderer.find("G68") != std::string::npos ||
                       gpu_renderer.find("G76") != std::string::npos ||
                       gpu_renderer.find("G77") != std::string::npos ||
                       gpu_renderer.find("G78") != std::string::npos ||
                       gpu_renderer.find("G52") != std::string::npos);

    std::string soc_model    = get_sysprop("ro.soc.model");
    std::string hardware     = get_sysprop("ro.hardware");
    std::string platform     = get_sysprop("ro.board.platform");
    std::string avf_vm       = get_sysprop("ro.boot.hypervisor.vm.supported");
    std::string avf_pvm      = get_sysprop("ro.boot.hypervisor.protected_vm.supported");
    std::string hyperos_ver  = get_sysprop("ro.mi.os.version.name");
    std::string sdk_str      = get_sysprop("ro.build.version.sdk");

    bool is_mediatek = (platform.find("mt") == 0 || hardware.find("mt") == 0 ||
                        soc_model.find("MT") == 0 || soc_model.find("Helio") != std::string::npos);

    // Recommend optimal GPU Tier automatically:
    // Tier 1 (Treble sp-hal direct vendor driver) is strongly preferred on Mali-G57 MC2 / Helio G200!
    int recommended_gpu_tier = 3;
    if (sphal_mali || sphal_adreno || dev_mali || dev_kgsl) {
        recommended_gpu_tier = 1;
    }

    // Recommend render scale % (75% DPU-scaled on 2-core Mali-G57 MC2 for locked 120Hz fluidity!)
    int recommended_scale = (gpu_renderer.find("G57") != std::string::npos ||
                             gpu_renderer.find("G52") != std::string::npos) ? 75 : 100;

    std::ostringstream js;
    js << "{"
       << "\"kernelRelease\":\"" << escape_json(uts.release) << "\","
       << "\"arch\":\"" << escape_json(uts.machine) << "\","
       << "\"pageSize\":" << page_size << ","
       << "\"cpuCount\":" << cpu_count << ","
       << "\"hasLse\":" << (has_lse ? "true" : "false") << ","
       << "\"hasPac\":" << (has_pac ? "true" : "false") << ","
       << "\"affinityUnlocked\":" << (affinity_unlocked ? "true" : "false") << ","
       << "\"hasMemfd\":" << (has_memfd ? "true" : "false") << ","
       << "\"hasAHardwareBuffer\":" << (has_ahb ? "true" : "false") << ","
       << "\"hasVsock\":" << (has_vsock ? "true" : "false") << ","
       << "\"gpuVendor\":\"" << escape_json(gpu_vendor) << "\","
       << "\"gpuRenderer\":\"" << escape_json(gpu_renderer) << "\","
       << "\"gpuVersion\":\"" << escape_json(gpu_version) << "\","
       << "\"isMali\":" << (is_mali ? "true" : "false") << ","
       << "\"isMaliJobManager\":" << (is_mali_jm ? "true" : "false") << ","
       << "\"isMediaTek\":" << (is_mediatek ? "true" : "false") << ","
       << "\"devMaliAccessible\":" << (dev_mali ? "true" : "false") << ","
       << "\"devKgslAccessible\":" << (dev_kgsl ? "true" : "false") << ","
       << "\"sphalDirectReady\":" << ((sphal_mali || sphal_adreno) ? "true" : "false") << ","
       << "\"recommendedGpuTier\":" << recommended_gpu_tier << ","
       << "\"recommendedRenderScale\":" << recommended_scale << ","
       << "\"socModel\":\"" << escape_json(soc_model) << "\","
       << "\"boardPlatform\":\"" << escape_json(platform) << "\","
       << "\"hyperOsVersion\":\"" << escape_json(hyperos_ver) << "\","
       << "\"sdkInt\":\"" << escape_json(sdk_str) << "\","
       << "\"avfVmSupported\":" << (avf_vm == "1" || avf_vm == "true" ? "true" : "false") << ","
       << "\"avfProtectedVmSupported\":" << (avf_pvm == "1" || avf_pvm == "true" ? "true" : "false")
       << "}";
    return js.str();
}

}  // namespace fiveos::host
