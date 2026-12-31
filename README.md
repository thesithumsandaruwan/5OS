# 5OS (Zero-Root Multi-Engine OS Runtime for Android 12–17)

Runs alternative Android OEM OSes (**ColorOS, Pixel OS, HyperOS, Samsung One UI, OriginOS, Nothing OS, LineageOS**) as well as **Linux ARM64** and **Windows 11 ARM64** inside a single unified Android app — **without root access, without an unlocked bootloader, and without Samsung device lock-in**.

## Specifically Tuned for Xiaomi Redmi Note 15 Pro 4G (`charoite`) & Universal ARM64 Devices

| Hardware Aspect | Redmi Note 15 Pro 4G (`charoite`) | Built-In Optimization |
| --- | --- | --- |
| **SoC** | MediaTek Helio G200-Ultra (`MT6789`, 2× A76 + 6× A55) | Resets Xiaomi HyperOS startup CPU affinity (`sched_setaffinity`) to unlock all 8 cores; cached-RAM-only Binder Arena (zero ARM64 atomic RMWs on uncached MediaTek DMA-BUF memory). |
| **GPU** | ARM Mali-G57 MC2 (Job Manager, 2 shader cores) | Tier 1 Treble `sp-hal` direct host Mali driver passthrough + **75% Hardware DPU Scaling** (renders at ~810×1794 and lets the display hardware scale cleanly to 1080×2392@120Hz for free!) + optional Gaussian blur reduction. |
| **Kernel & Host OS** | Linux 6.12 GKI (4 KB pages), HyperOS 3/4 (Android 16/17) | Works with `targetSdk = 36` and strict W^X SELinux via `useLegacyPackaging = true` (`apk_data_file` launcher + `mmap(PROT_EXEC)` ELF64 loader); also supports 16 KB page hosts. |

## Unified 3-Engine Architecture

1. **Engine A (`libfiveos_rt.so` + `libfiveos_hald.so` + `libfiveos_bridge.so`) — Paravirtualized Userspace Android Runtime**
   - Freestanding 71 KB ARM64 static ELF64 loader + in-process syscall dispatcher.
   - Offline ARM64 Bionic `libc.so` / `linker64` `svc #0` → `.stubs` fast-path rewriter (~2 ns syscalls) + 112-instruction O(log N) binary-search `seccomp-bpf` (`SECCOMP_RET_TRAP`) safety net.
   - Lock-free shared-memory `/dev/binder`, `/dev/hwbinder`, `/dev/vndbinder` Arena (`memfd` + `futex` + `SCM_RIGHTS` FD passing) and isolated `/dev/__properties__` store.
   - Zero-copy `AHardwareBuffer` + `ASurfaceControl` 120 Hz / HDR compositor + low-latency `AAudio` + pure-userspace Android sparse/ext4 image extractor.
2. **Engine B (`AvfHypervisorEngine.kt` + `vsock_gpu_host.cc`) — Unprivileged AVF / pKVM**
   - Uses Android 14–17 `VirtualMachineManager` + `VirtualMachineCustomImageConfig` via one-time non-root ADB/Shizuku `pm grant`, plus an `AF_VSOCK` GPU host bridge (port 5580) for devices lacking `crosvm` `gfxstream` overlays.
3. **Engine C1 (`HengeFallbackEngine.kt`) — QEMU + Henge 1:1 ARM64 JIT**
   - Universal non-KVM fallback for Linux/Windows ARM64 on MediaTek/Snapdragon devices whose firmware disables EL2 KVM.

## Building from Source

```bash
# 1. Build all three ARM64-v8a native binaries (requires Android NDK 29+)
./native/build_all_native.sh

# 2. Run host C++ runtime unit tests (seccomp-bpf VM, VFS, ARM64 Bionic patcher)
clang++ -std=c++20 -O2 -Wall -Inative/runtime/include \
    native/runtime/tests/test_runtime_host.cc \
    native/runtime/src/filter.cc \
    native/runtime/src/vfs.cc \
    native/runtime/src/bionic_patcher.cc \
    -o /tmp/test_runtime_host && /tmp/test_runtime_host

# 3. Assemble the unified Android APK
./gradlew assembleDebug
```
