#!/usr/bin/env bash
set -euo pipefail

NATIVE_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$NATIVE_DIR/.." && pwd)"
NDK_DIR="${ANDROID_NDK:-/opt/android-sdk/ndk/29.0.14206865}"
TOOLCHAIN="$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin"
CXX="$TOOLCHAIN/aarch64-linux-android31-clang++"
STRIP="$TOOLCHAIN/llvm-strip"

JNI_OUT="$PROJECT_DIR/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$JNI_OUT"

# 1. Build Engine A freestanding userspace kernel (libfiveos_rt.so)
"$NATIVE_DIR/runtime/build_rt.sh" "$NATIVE_DIR/runtime/build"
cp "$NATIVE_DIR/runtime/build/libfiveos_rt.so" "$JNI_OUT/libfiveos_rt.so"

# 2. Build Unified Guest Init & Virtual HAL daemon (libfiveos_hald.so, ARM64 PIE executable)
echo "[hald] Compiling ARM64 libfiveos_hald.so..."
"$CXX" -std=c++20 -O2 -fPIE -pie \
    -Wl,-z,max-page-size=16384 \
    -Wall -Wextra -Wno-unused-parameter \
    -I"$NATIVE_DIR/hald/include" \
    "$NATIVE_DIR/hald/src/hald_main.cc" \
    -o "$JNI_OUT/libfiveos_hald.so"
"$STRIP" --strip-debug "$JNI_OUT/libfiveos_hald.so"

# 3. Build JNI Host Bridge (libfiveos_bridge.so: Display AHB/ASurfaceControl + AAudio + ext4 + Probe + AF_VSOCK)
echo "[host_bridge] Compiling ARM64 libfiveos_bridge.so..."
"$CXX" -std=c++20 -O2 -shared -fPIC \
    -Wl,-z,max-page-size=16384 \
    -Wall -Wextra -Wno-unused-parameter \
    -I"$NATIVE_DIR/hald/include" \
    "$NATIVE_DIR/host_bridge/src/jni_entry.cc" \
    "$NATIVE_DIR/host_bridge/src/probe_native.cc" \
    "$NATIVE_DIR/host_bridge/src/display_bridge.cc" \
    "$NATIVE_DIR/host_bridge/src/audio_bridge.cc" \
    "$NATIVE_DIR/host_bridge/src/ext4_unpacker.cc" \
    "$NATIVE_DIR/host_bridge/src/vsock_gpu_host.cc" \
    -landroid -laaudio -lEGL -lGLESv3 -llog -ldl -lm \
    -o "$JNI_OUT/libfiveos_bridge.so"
"$STRIP" --strip-debug "$JNI_OUT/libfiveos_bridge.so"

echo "[native] Built all ARM64-v8a binaries into $JNI_OUT:"
ls -lh "$JNI_OUT"
