#include "bridge_protocol.h"

#include <android/native_window_jni.h>
#include <jni.h>

#include <string>

namespace fiveos::host {
std::string run_native_hardware_probe_json();
bool display_bridge_start(const char* socket_path, uint32_t scale_percent, uint32_t refresh_hz);
void display_bridge_attach_surface(ANativeWindow* window, uint32_t panel_w, uint32_t panel_h);
void display_bridge_detach_surface();
void display_bridge_on_vsync(uint64_t vsync_ns, uint32_t refresh_hz);
void display_bridge_send_input(const bridge::InputEventMsg& ev);
void display_bridge_set_demo(bool enable);
void display_bridge_get_stats(bridge::MtkSafeFrameStats& out);
void display_bridge_stop();
bool audio_bridge_start(const char* socket_path);
void audio_bridge_stop();
bool unpack_android_system_image(const char* image_path, const char* dst_rootfs_dir, std::string& summary_out);
bool vsock_gpu_host_start(uint32_t port);
void vsock_gpu_host_stop();
}  // namespace fiveos::host

extern "C" {

JNIEXPORT jstring JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeProbeHardware(JNIEnv* env, jobject /*thiz*/) {
    std::string json = fiveos::host::run_native_hardware_probe_json();
    return env->NewStringUTF(json.c_str());
}

JNIEXPORT jboolean JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeStartDisplayBridge(
    JNIEnv* env, jobject /*thiz*/, jstring socketPath, jint scalePercent, jint refreshHz) {
    const char* sp = env->GetStringUTFChars(socketPath, nullptr);
    bool ok = fiveos::host::display_bridge_start(sp, static_cast<uint32_t>(scalePercent), static_cast<uint32_t>(refreshHz));
    env->ReleaseStringUTFChars(socketPath, sp);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeAttachSurface(
    JNIEnv* env, jobject /*thiz*/, jobject surface, jint panelW, jint panelH) {
    ANativeWindow* win = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    fiveos::host::display_bridge_attach_surface(win, static_cast<uint32_t>(panelW), static_cast<uint32_t>(panelH));
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeDetachSurface(JNIEnv* /*env*/, jobject /*thiz*/) {
    fiveos::host::display_bridge_detach_surface();
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeOnVsync(JNIEnv* /*env*/, jobject /*thiz*/, jlong vsyncNs, jint hz) {
    fiveos::host::display_bridge_on_vsync(static_cast<uint64_t>(vsyncNs), static_cast<uint32_t>(hz));
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeSendTouch(
    JNIEnv* /*env*/, jobject /*thiz*/, jint action, jint pointerId, jfloat nx, jfloat ny, jlong timeNs) {
    fiveos::bridge::InputEventMsg ev{};
    ev.kind = 0;
    ev.action = static_cast<uint32_t>(action);
    ev.pointer_id = pointerId;
    ev.x = nx;
    ev.y = ny;
    ev.event_time_ns = timeNs;
    fiveos::host::display_bridge_send_input(ev);
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeSetDemoMode(JNIEnv* /*env*/, jobject /*thiz*/, jboolean enable) {
    fiveos::host::display_bridge_set_demo(enable == JNI_TRUE);
}

JNIEXPORT jintArray JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeGetDisplayStats(JNIEnv* env, jobject /*thiz*/) {
    fiveos::bridge::MtkSafeFrameStats st{};
    fiveos::host::display_bridge_get_stats(st);
    jint vals[7] = {
        static_cast<jint>(st.frames_presented),
        static_cast<jint>(st.current_fps_x10),
        static_cast<jint>(st.avg_present_us),
        static_cast<jint>(st.active_layers),
        static_cast<jint>(st.render_width),
        static_cast<jint>(st.render_height),
        static_cast<jint>(st.panel_hz),
    };
    jintArray arr = env->NewIntArray(7);
    env->SetIntArrayRegion(arr, 0, 7, vals);
    return arr;
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeStopDisplayBridge(JNIEnv* /*env*/, jobject /*thiz*/) {
    fiveos::host::display_bridge_stop();
}

JNIEXPORT jboolean JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeStartAudioBridge(JNIEnv* env, jobject /*thiz*/, jstring socketPath) {
    const char* sp = env->GetStringUTFChars(socketPath, nullptr);
    bool ok = fiveos::host::audio_bridge_start(sp);
    env->ReleaseStringUTFChars(socketPath, sp);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeStopAudioBridge(JNIEnv* /*env*/, jobject /*thiz*/) {
    fiveos::host::audio_bridge_stop();
}

JNIEXPORT jstring JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeUnpackSystemImage(
    JNIEnv* env, jobject /*thiz*/, jstring imagePath, jstring dstRootfsDir) {
    const char* ip = env->GetStringUTFChars(imagePath, nullptr);
    const char* dr = env->GetStringUTFChars(dstRootfsDir, nullptr);
    std::string summary;
    bool ok = fiveos::host::unpack_android_system_image(ip, dr, summary);
    env->ReleaseStringUTFChars(imagePath, ip);
    env->ReleaseStringUTFChars(dstRootfsDir, dr);
    std::string prefix = ok ? "OK:" : "ERR:";
    return env->NewStringUTF((prefix + summary).c_str());
}

JNIEXPORT jboolean JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeStartVsockGpuHost(JNIEnv* /*env*/, jobject /*thiz*/, jint port) {
    return fiveos::host::vsock_gpu_host_start(static_cast<uint32_t>(port)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_dev_fiveos_app_core_NativeBridge_nativeStopVsockGpuHost(JNIEnv* /*env*/, jobject /*thiz*/) {
    fiveos::host::vsock_gpu_host_stop();
}

}  // extern "C"
