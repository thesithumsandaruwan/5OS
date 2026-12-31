#pragma once

#include "rt_types.h"

namespace fiveos {

struct PatchStats {
    u32 total_svc_found = 0;
    u32 intercepted_patched = 0;
    u32 passthrough_kept = 0;
    u32 stub_bytes_written = 0;
    bool ok = false;
    char error[160] = {};
};

// Scans an ARM64 ELF64 shared library (Bionic libc.so or linker64),
// identifies `movz x8, #NR; svc #0` patterns for intercepted syscalls,
// patches `svc #0` in-place to a direct branch (`b stub`) into a companion
// `<elf_path>.stubs` executable page that jumps straight into `rt_entry_trampoline`
// at ~2 ns latency (zero SIGSYS / ptrace overhead).
//
// `rt_entry_addr` is written into the first 8 bytes of the `.stubs` header so
// `elf_loader` verifies binary compatibility with the active runtime build.
PatchStats patch_bionic_elf_syscalls(
    const char* input_elf_path,
    const char* output_elf_path,
    const char* output_stubs_path,
    u64 rt_entry_addr);

// Helper: check if syscall number is in FIVEOS_INTERCEPTED_SYSCALLS
bool is_intercepted_syscall(u32 nr);

}  // namespace fiveos
