#!/usr/bin/env bash
set -euo pipefail

NATIVE_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$NATIVE_DIR/.." && pwd)"
NDK_DIR="${ANDROID_NDK:-/opt/android-sdk/ndk/29.0.14206865}"
TOOLCHAIN="$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin"
CXX="$TOOLCHAIN/aarch64-linux-android31-clang++"
READELF="$TOOLCHAIN/llvm-readelf"
STRIP="$TOOLCHAIN/llvm-strip"

JNI_OUT="$PROJECT_DIR/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$JNI_OUT"

# 1. Build Engine A freestanding userspace kernel (libfiveos_rt.so)
"$NATIVE_DIR/runtime/build_rt.sh" "$NATIVE_DIR/runtime/build"
cp "$NATIVE_DIR/runtime/build/libfiveos_rt.so" "$JNI_OUT/libfiveos_rt.so"

# 2. Build Unified Guest Init & Virtual HAL daemon (libfiveos_hald.so, static libc++ so zero external C++ runtime needed!)
echo "[hald] Compiling ARM64 libfiveos_hald.so..."
"$CXX" -std=c++20 -O2 -fPIE -pie \
    -static-libstdc++ \
    -Wl,-z,max-page-size=16384 \
    -Wall -Wextra -Wno-unused-parameter \
    -I"$NATIVE_DIR/hald/include" \
    "$NATIVE_DIR/hald/src/hald_main.cc" \
    -o "$JNI_OUT/libfiveos_hald.so"
"$STRIP" --strip-debug "$JNI_OUT/libfiveos_hald.so"

# 3. Build JNI Host Bridge (libfiveos_bridge.so, static libc++ so dlopen never fails for libc++_shared.so!)
echo "[host_bridge] Compiling ARM64 libfiveos_bridge.so..."
"$CXX" -std=c++20 -O2 -shared -fPIC \
    -static-libstdc++ \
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

# Hard guard: fail build immediately if any binary unexpectedly links libc++_shared.so!
for so in libfiveos_rt.so libfiveos_hald.so libfiveos_bridge.so; do
    if "$READELF" -d "$JNI_OUT/$so" 2>/dev/null | grep -q 'libc++_shared\.so'; then
        echo "ERROR: $so unexpectedly depends on libc++_shared.so!" >&2
        exit 1
    fi
done

echo "[native] Built and verified self-contained ARM64-v8a binaries into $JNI_OUT:"
ls -lh "$JNI_OUT"
