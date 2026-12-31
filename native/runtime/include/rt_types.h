#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fiveos {

using u8  = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;

// Deterministic fixed image base for our static freestanding runtime binary
// (loaded directly by the Linux kernel; zero host linker64 / libc collision).
constexpr u64 kRtTextBase  = 0x0000002000000000ULL;
constexpr u64 kRtTextEnd   = 0x0000002000200000ULL;  // 2 MiB window checked by seccomp-bpf
constexpr u64 kArenaBase   = 0x0000002100000000ULL;
constexpr u64 kArenaSize   = 160ULL << 20;           // 160 MiB cached RAM Arena (safe on 8 GB phones)

// ARM64 Linux syscall numbers (asm-generic/unistd.h)
enum SyscallNr : u32 {
    NR_setxattr          = 5,
    NR_lsetxattr         = 6,
    NR_fsetxattr         = 7,
    NR_getxattr          = 8,
    NR_lgetxattr         = 9,
    NR_fgetxattr         = 10,
    NR_getcwd            = 17,
    NR_fcntl             = 25,
    NR_ioctl             = 29,
    NR_mkdirat           = 34,
    NR_unlinkat          = 35,
    NR_symlinkat         = 36,
    NR_linkat            = 37,
    NR_renameat          = 38,
    NR_umount2           = 39,
    NR_mount             = 40,
    NR_pivot_root        = 41,
    NR_statfs            = 43,
    NR_fstatfs           = 44,
    NR_truncate          = 45,
    NR_faccessat         = 48,
    NR_chdir             = 49,
    NR_chroot            = 51,
    NR_fchmodat          = 53,
    NR_fchownat          = 54,
    NR_fchown            = 55,
    NR_openat            = 56,
    NR_close             = 57,
    NR_pipe2             = 59,
    NR_lseek             = 62,
    NR_read              = 63,
    NR_write             = 64,
    NR_pread64           = 67,
    NR_pwrite64          = 68,
    NR_readlinkat        = 78,
    NR_newfstatat        = 79,
    NR_fstat             = 80,
    NR_capget            = 90,
    NR_capset            = 91,
    NR_exit_group        = 94,
    NR_unshare           = 97,
    NR_futex             = 98,
    NR_clock_gettime     = 113,
    NR_sched_setaffinity = 122,
    NR_sched_yield       = 124,
    NR_tgkill            = 131,
    NR_rt_sigaction      = 134,
    NR_rt_sigprocmask    = 135,
    NR_rt_sigreturn      = 139,
    NR_setpriority       = 140,
    NR_setregid          = 143,
    NR_setgid            = 144,
    NR_setreuid          = 145,
    NR_setuid            = 146,
    NR_setresuid         = 147,
    NR_getresuid         = 148,
    NR_setresgid         = 149,
    NR_getresgid         = 150,
    NR_setgroups         = 159,
    NR_uname             = 160,
    NR_prctl             = 167,
    NR_getpid            = 172,
    NR_getuid            = 174,
    NR_geteuid           = 175,
    NR_getgid            = 176,
    NR_getegid           = 177,
    NR_gettid            = 178,
    NR_socket            = 198,
    NR_bind              = 200,
    NR_connect           = 203,
    NR_getsockname       = 204,
    NR_getpeername       = 205,
    NR_sendto            = 206,
    NR_setsockopt        = 208,
    NR_getsockopt        = 209,
    NR_sendmsg           = 211,
    NR_recvmsg           = 212,
    NR_munmap            = 215,
    NR_execve            = 221,
    NR_mmap              = 222,
    NR_mprotect          = 226,
    NR_renameat2         = 276,
    NR_seccomp           = 277,
    NR_memfd_create      = 279,
    NR_execveat          = 281,
    NR_statx             = 291,
    NR_openat2           = 437,
    NR_faccessat2        = 439,
};

// Strictly sorted ascending list of intercepted ARM64 syscalls.
// Unintercepted hot syscalls (read, write, futex, epoll_wait, clock_gettime,
// sched_yield, brk, mprotect) bypass BPF entirely via kernel bitmap caching.
#define FIVEOS_INTERCEPTED_SYSCALLS(X) \
    X(5)   /* setxattr */             \
    X(6)   /* lsetxattr */            \
    X(7)   /* fsetxattr */            \
    X(8)   /* getxattr */             \
    X(9)   /* lgetxattr */            \
    X(10)  /* fgetxattr */            \
    X(17)  /* getcwd */               \
    X(29)  /* ioctl */                \
    X(34)  /* mkdirat */              \
    X(35)  /* unlinkat */             \
    X(36)  /* symlinkat */            \
    X(37)  /* linkat */               \
    X(38)  /* renameat */             \
    X(39)  /* umount2 */              \
    X(40)  /* mount */                \
    X(41)  /* pivot_root */           \
    X(43)  /* statfs */               \
    X(45)  /* truncate */             \
    X(48)  /* faccessat */            \
    X(49)  /* chdir */                \
    X(51)  /* chroot */               \
    X(53)  /* fchmodat */             \
    X(54)  /* fchownat */             \
    X(55)  /* fchown */               \
    X(56)  /* openat */               \
    X(57)  /* close */                \
    X(78)  /* readlinkat */           \
    X(79)  /* newfstatat */           \
    X(80)  /* fstat */                \
    X(90)  /* capget */               \
    X(91)  /* capset */               \
    X(97)  /* unshare */              \
    X(140) /* setpriority */          \
    X(143) /* setregid */             \
    X(144) /* setgid */               \
    X(145) /* setreuid */             \
    X(146) /* setuid */               \
    X(147) /* setresuid */            \
    X(148) /* getresuid */            \
    X(149) /* setresgid */            \
    X(150) /* getresgid */            \
    X(159) /* setgroups */            \
    X(167) /* prctl */                \
    X(174) /* getuid */               \
    X(175) /* geteuid */              \
    X(176) /* getgid */               \
    X(177) /* getegid */              \
    X(200) /* bind */                 \
    X(203) /* connect */              \
    X(204) /* getsockname */          \
    X(205) /* getpeername */          \
    X(206) /* sendto */               \
    X(211) /* sendmsg */              \
    X(221) /* execve */               \
    X(222) /* mmap */                 \
    X(276) /* renameat2 */            \
    X(277) /* seccomp */              \
    X(281) /* execveat */             \
    X(291) /* statx */                \
    X(437) /* openat2 */              \
    X(439) /* faccessat2 */

// MediaTek Helio/Dimensity safe uncached-memory word copy (avoids ARM64 atomic
// RMW instructions like ldxr/swp/ldadd on uncached DMA-BUF pages which trigger SError).
inline void mtk_safe_word_copy(volatile void* dst, const volatile void* src, size_t bytes) {
    auto* d = reinterpret_cast<volatile u32*>(dst);
    const auto* s = reinterpret_cast<const volatile u32*>(src);
    size_t words = bytes / 4;
    for (size_t i = 0; i < words; ++i) {
        d[i] = s[i];
    }
}

// Freestanding minimal string helpers (no dependency on host libc)
inline u64 rt_strlen(const char* s) {
    const char* p = s;
    while (*p) { ++p; }
    return static_cast<u64>(p - s);
}

inline bool rt_streq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == *b;
}

inline bool rt_starts_with(const char* s, const char* prefix) {
    while (*prefix) {
        if (*s++ != *prefix++) return false;
    }
    return true;
}

inline void* rt_memcpy(void* dst, const void* src, u64 n) {
    auto* d = reinterpret_cast<u8*>(dst);
    const auto* s = reinterpret_cast<const u8*>(src);
    while (n--) *d++ = *s++;
    return dst;
}

inline void* rt_memset(void* dst, int c, u64 n) {
    auto* d = reinterpret_cast<u8*>(dst);
    while (n--) *d++ = static_cast<u8>(c);
    return dst;
}

struct VirtualCreds {
    u32 ruid = 0;
    u32 euid = 0;
    u32 suid = 0;
    u32 rgid = 0;
    u32 egid = 0;
    u32 sgid = 0;
    char selinux_ctx[128] = "u:r:init:s0";
};

struct RtConfig {
    char root_dir[256] = {};
    u32 root_len = 0;
    char arena_path[320] = {};
    char rt_exe_path[320] = {};
    char prog_name[256] = {};
    bool trace_syscalls = false;
    bool inherited_filter = false;
    bool passthrough_host_gpu = true;  // Tier 1 Treble sp-hal direct GPU passthrough
    bool is_mediatek = false;
    u64 host_page_size = 4096;
};

extern RtConfig g_cfg;
extern VirtualCreds g_creds;

extern "C" {
i64 raw_syscall6(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5);
void rt_entry_trampoline();
void rt_jump(u64 sp, u64 pc);
void rt_sigreturn_trampoline();
i64 rt_dispatch_syscall(u64 regs[9]);
}

inline i64 sc(u64 nr, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0) {
    return raw_syscall6(nr, a0, a1, a2, a3, a4, a5);
}

void rt_log(const char* fmt, ...);
[[noreturn]] void rt_die(const char* fmt, ...);

}  // namespace fiveos
