#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
NDK_DIR="${ANDROID_NDK:-/opt/android-sdk/ndk/29.0.14206865}"
TOOLCHAIN="$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin"
CLANG="$TOOLCHAIN/clang"
CLANGXX="$TOOLCHAIN/clang++"
LLD="$TOOLCHAIN/ld.lld"
STRIP="$TOOLCHAIN/llvm-strip"

OUT_DIR="${1:-$ROOT_DIR/build}"
OBJ_DIR="$OUT_DIR/obj"
mkdir -p "$OBJ_DIR"

CXXFLAGS=(
    -target aarch64-linux-gnu
    -std=c++20
    -O2
    -ffreestanding
    -fno-stack-protector
    -fno-exceptions
    -fno-rtti
    -fno-threadsafe-statics
    -fno-pic
    -fno-asynchronous-unwind-tables
    -mgeneral-regs-only
    -mno-outline-atomics
    -Wall -Wextra -Wno-unused-parameter
    -I"$ROOT_DIR/include"
)

echo "[runtime] Compiling ARM64 freestanding libfiveos_rt.so..."
"$CLANG" -target aarch64-linux-gnu -c "$ROOT_DIR/src/entry.S" -o "$OBJ_DIR/entry.o"

for src in main filter vfs binder_arena props_arena bionic_patcher; do
    "$CLANGXX" "${CXXFLAGS[@]}" -c "$ROOT_DIR/src/$src.cc" -o "$OBJ_DIR/$src.o"
done

"$LLD" -static \
    --image-base=0x2000000000 \
    -z separate-code \
    -z max-page-size=16384 \
    -o "$OUT_DIR/libfiveos_rt.so" \
    "$OBJ_DIR/entry.o" \
    "$OBJ_DIR/main.o" \
    "$OBJ_DIR/filter.o" \
    "$OBJ_DIR/vfs.o" \
    "$OBJ_DIR/binder_arena.o" \
    "$OBJ_DIR/props_arena.o" \
    "$OBJ_DIR/bionic_patcher.o"

# Verify symbol rt_entry_trampoline lies inside [kRtTextBase, kRtTextEnd)
"$TOOLCHAIN/llvm-nm" "$OUT_DIR/libfiveos_rt.so" | grep -E '(_start|rt_entry_trampoline|raw_syscall6|rt_jump)'
"$STRIP" --strip-debug "$OUT_DIR/libfiveos_rt.so"
ls -lh "$OUT_DIR/libfiveos_rt.so"
