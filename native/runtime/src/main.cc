#include <stdarg.h>

#include "rt_arena.h"
#include "rt_patcher.h"
#include "rt_types.h"
#include "rt_vfs.h"

namespace fiveos {

RtConfig g_cfg{};
VirtualCreds g_creds{};

namespace {

int format_str(char* out, int cap, const char* fmt, va_list ap) {
    int n = 0;
    auto put = [&](char c) {
        if (n + 1 < cap) out[n++] = c;
    };
    for (; *fmt; ++fmt) {
        if (*fmt != '%') {
            put(*fmt);
            continue;
        }
        ++fmt;
        if (*fmt == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "(null)";
            while (*s) put(*s++);
        } else if (*fmt == 'd' || *fmt == 'u' || *fmt == 'x') {
            u64 v = va_arg(ap, u64);
            u64 base = (*fmt == 'x') ? 16 : 10;
            if (*fmt == 'd' && static_cast<i64>(v) < 0) {
                put('-');
                v = static_cast<u64>(-static_cast<i64>(v));
            }
            char tmp[24];
            int k = 0;
            do {
                tmp[k++] = "0123456789abcdef"[v % base];
                v /= base;
            } while (v);
            while (k > 0) put(tmp[--k]);
        } else {
            put(*fmt);
        }
    }
    out[n] = '\0';
    return n;
}

struct Elf64Ehdr {
    u8  e_ident[16];
    u16 e_type;
    u16 e_machine;
    u32 e_version;
    u64 e_entry;
    u64 e_phoff;
    u64 e_shoff;
    u32 e_flags;
    u16 e_ehsize;
    u16 e_phentsize;
    u16 e_phnum;
    u16 e_shentsize;
    u16 e_shnum;
    u16 e_shstrndx;
};

struct Elf64Phdr {
    u32 p_type;
    u32 p_flags;
    u64 p_offset;
    u64 p_vaddr;
    u64 p_paddr;
    u64 p_filesz;
    u64 p_memsz;
    u64 p_align;
};

struct LoadedElf {
    u64 entry = 0;
    u64 phdr = 0;
    u64 base = 0;
    u16 phnum = 0;
    char interp[200] = {};
};

// Loads an ARM64 ELF64 binary into this process's virtual address space via
// mmap(PROT_READ|PROT_EXEC, MAP_PRIVATE|MAP_FIXED) — passing Android 12-17 W^X SELinux!
// Handles both 4 KB (Redmi Note 15 Pro 4G / MT6789) and 16 KB kernel page hosts safely.
int load_guest_elf(const char* guest_path, LoadedElf& out, bool check_stubs) {
    char host_path[512];
    int te = vfs_translate_path(guest_path, host_path, sizeof(host_path));
    if (te < 0) return te;

    i64 fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(host_path), 02000000 /*O_CLOEXEC*/, 0);
    if (fd < 0) return static_cast<int>(fd);

    Elf64Ehdr eh{};
    if (sc(NR_pread64, static_cast<u64>(fd), reinterpret_cast<u64>(&eh), sizeof(eh), 0) != sizeof(eh) ||
        *reinterpret_cast<const u32*>(eh.e_ident) != 0x464c457fU ||
        eh.e_machine != 183 /*EM_AARCH64*/ ||
        eh.e_phnum == 0 || eh.e_phnum > 32) {
        sc(NR_close, static_cast<u64>(fd));
        return -8 /*-ENOEXEC*/;
    }

    Elf64Phdr ph[32];
    u64 ph_bytes = static_cast<u64>(eh.e_phnum) * sizeof(Elf64Phdr);
    if (sc(NR_pread64, static_cast<u64>(fd), reinterpret_cast<u64>(ph), ph_bytes, eh.e_phoff) != static_cast<i64>(ph_bytes)) {
        sc(NR_close, static_cast<u64>(fd));
        return -5;
    }

    const u64 pgsz = g_cfg.host_page_size;
    u64 lo = ~0ULL, hi = 0;
    out.interp[0] = '\0';
    out.phdr = 0;
    for (u16 i = 0; i < eh.e_phnum; ++i) {
        if (ph[i].p_type == 1 /*PT_LOAD*/) {
            if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr;
            if (ph[i].p_vaddr + ph[i].p_memsz > hi) hi = ph[i].p_vaddr + ph[i].p_memsz;
        } else if (ph[i].p_type == 3 /*PT_INTERP*/ && ph[i].p_filesz < sizeof(out.interp)) {
            sc(NR_pread64, static_cast<u64>(fd), reinterpret_cast<u64>(out.interp), ph[i].p_filesz, ph[i].p_offset);
            out.interp[ph[i].p_filesz] = '\0';
        }
    }

    lo &= ~(pgsz - 1ULL);
    hi = (hi + pgsz - 1ULL) & ~(pgsz - 1ULL);

    // Optional companion `.stubs` page (for 2 ns Bionic/linker64 fast-path syscalls)
    i64 stubs_fd = -1;
    u64 stubs_len = 0;
    if (check_stubs) {
        char spath[540];
        u64 hl = rt_strlen(host_path);
        if (hl + 7 < sizeof(spath)) {
            rt_memcpy(spath, host_path, hl);
            rt_memcpy(spath + hl, ".stubs", 7);
            stubs_fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(spath), 02000000, 0);
            if (stubs_fd >= 0) {
                i64 sz = sc(NR_lseek, static_cast<u64>(stubs_fd), 0, 2 /*SEEK_END*/);
                if (sz > 0) stubs_len = (static_cast<u64>(sz) + pgsz - 1ULL) & ~(pgsz - 1ULL);
            }
        }
    }

    // Reserve full contiguous address range
    u64 hint = (eh.e_type == 2 /*ET_EXEC*/) ? lo : 0;
    u64 rflags = 0x22 /*MAP_PRIVATE|MAP_ANONYMOUS*/ | ((eh.e_type == 2) ? 0x10ULL : 0ULL);
    i64 base_map = sc(NR_mmap, hint, (hi - lo) + stubs_len, 0 /*PROT_NONE*/, rflags, static_cast<u64>(-1LL), 0);
    if (base_map < 0 && base_map > -4096) {
        if (stubs_fd >= 0) sc(NR_close, static_cast<u64>(stubs_fd));
        sc(NR_close, static_cast<u64>(fd));
        return static_cast<int>(base_map);
    }

    out.base = static_cast<u64>(base_map) - lo;

    for (u16 i = 0; i < eh.e_phnum; ++i) {
        if (ph[i].p_type != 1 /*PT_LOAD*/) continue;
        u64 prot = ((ph[i].p_flags & 4) ? 1ULL : 0ULL) |
                   ((ph[i].p_flags & 2) ? 2ULL : 0ULL) |
                   ((ph[i].p_flags & 1) ? 4ULL : 0ULL);
        u64 seg_start = out.base + (ph[i].p_vaddr & ~(pgsz - 1ULL));
        u64 file_end  = out.base + ph[i].p_vaddr + ph[i].p_filesz;
        u64 mem_end   = out.base + ph[i].p_vaddr + ph[i].p_memsz;
        u64 file_pg_end = (file_end + pgsz - 1ULL) & ~(pgsz - 1ULL);

        bool aligned_ok = ((ph[i].p_vaddr & (pgsz - 1ULL)) == (ph[i].p_offset & (pgsz - 1ULL)));
        if (ph[i].p_filesz > 0 && aligned_ok) {
            i64 r = sc(NR_mmap, seg_start, file_end - seg_start, prot, 0x12 /*MAP_PRIVATE|MAP_FIXED*/,
                       static_cast<u64>(fd), ph[i].p_offset & ~(pgsz - 1ULL));
            if (r < 0 && r > -4096) {
                sc(NR_close, static_cast<u64>(fd));
                return static_cast<int>(r);
            }
        } else if (ph[i].p_filesz > 0) {
            // 16 KB host kernel loading a 4 KB-aligned guest ELF segment: anonymous RW copy + mprotect!
            u64 span = file_pg_end - seg_start;
            sc(NR_mmap, seg_start, span, 3 /*RW*/, 0x32 /*MAP_PRIVATE|MAP_ANON|MAP_FIXED*/, static_cast<u64>(-1LL), 0);
            sc(NR_pread64, static_cast<u64>(fd), out.base + ph[i].p_vaddr, ph[i].p_filesz, ph[i].p_offset);
            sc(NR_mprotect, seg_start, span, prot);
        } else {
            file_pg_end = seg_start;
        }

        if (mem_end > file_end) {
            if ((prot & 2ULL) && file_end < file_pg_end) {
                rt_memset(reinterpret_cast<void*>(file_end), 0, file_pg_end - file_end);
            }
            u64 zend = (mem_end + pgsz - 1ULL) & ~(pgsz - 1ULL);
            if (zend > file_pg_end) {
                sc(NR_mmap, file_pg_end, zend - file_pg_end, prot, 0x32, static_cast<u64>(-1LL), 0);
            }
        }

        if (eh.e_phoff >= ph[i].p_offset && eh.e_phoff < ph[i].p_offset + ph[i].p_filesz) {
            out.phdr = out.base + ph[i].p_vaddr + (eh.e_phoff - ph[i].p_offset);
        }
    }

    if (stubs_fd >= 0 && stubs_len > 0) {
        u64 stubs_va = static_cast<u64>(base_map) + (hi - lo);
        i64 r = sc(NR_mmap, stubs_va, stubs_len, 5 /*PROT_READ|PROT_EXEC*/, 0x12, static_cast<u64>(stubs_fd), 0);
        sc(NR_close, static_cast<u64>(stubs_fd));
        if (r >= 0) {
            u64 expected = reinterpret_cast<u64>(&rt_entry_trampoline);
            if (*reinterpret_cast<const u64*>(stubs_va) != expected) {
                rt_log("fiveos_rt: .stubs entry mismatch (re-patch needed); using SIGSYS fallback\n");
                sc(NR_munmap, stubs_va, stubs_len);
            }
        }
    }

    out.entry = out.base + eh.e_entry;
    out.phnum = eh.e_phnum;
    sc(NR_close, static_cast<u64>(fd));
    return 0;
}

}  // namespace

void rt_log(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = format_str(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    sc(NR_write, 2 /*stderr*/, reinterpret_cast<u64>(buf), static_cast<u64>(n));
}

[[noreturn]] void rt_die(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = format_str(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    buf[n++] = '\n';
    sc(NR_write, 2, reinterpret_cast<u64>(buf), static_cast<u64>(n));
    for (;;) sc(NR_exit_group, 127);
}

// Entry point called from entry.S `_start`
extern "C" void rt_main(u64* sp) {
    int argc = static_cast<int>(sp[0]);
    char** argv = reinterpret_cast<char**>(sp + 1);
    char** envp = argv + argc + 1;
    int envc = 0;
    while (envp[envc]) ++envc;
    u64* auxv = reinterpret_cast<u64*>(envp + envc + 1);

    // Read host page size & hardware caps from kernel auxv
    u64 hwcap = 0;
    int auxc = 0;
    while (auxv[auxc * 2] != 0) {
        u64 k = auxv[auxc * 2];
        u64 v = auxv[auxc * 2 + 1];
        if (k == 6 /*AT_PAGESZ*/ && v >= 4096) g_cfg.host_page_size = v;
        if (k == 16 /*AT_HWCAP*/) hwcap = v;
        ++auxc;
    }
    ++auxc;  // include AT_NULL terminator

    // CRITICAL FOR XIAOMI HYPEROS / HELIO G200 (2x A76 + 6x A55):
    // HyperOS restricts freshly launched app processes to a subset of cores;
    // reset CPU affinity to all cores so all 8 cores schedule guest processes freely!
    u64 all_cores_mask = ~0ULL;
    sc(NR_sched_setaffinity, 0, sizeof(all_cores_mask), reinterpret_cast<u64>(&all_cores_mask));

    // Utility Mode 1: Print rt_entry_trampoline fixed address for offline Bionic patcher
    if (argc == 2 && rt_streq(argv[1], "--rt-entry")) {
        rt_log("0x%x\n", reinterpret_cast<u64>(&rt_entry_trampoline));
        sc(NR_exit_group, 0);
    }

    // Utility Mode 2: Offline ARM64 Bionic svc #0 -> .stubs patcher
    if (argc == 5 && rt_streq(argv[1], "--patch-bionic")) {
        PatchStats ps = patch_bionic_elf_syscalls(
            argv[2], argv[3], argv[4], reinterpret_cast<u64>(&rt_entry_trampoline));
        if (!ps.ok) {
            rt_log("PATCH_ERR: %s\n", ps.error);
            sc(NR_exit_group, 1);
        }
        rt_log("PATCH_OK total_svc=%u patched=%u passthrough=%u stub_bytes=%u rt_entry=0x%x\n",
               static_cast<u64>(ps.total_svc_found),
               static_cast<u64>(ps.intercepted_patched),
               static_cast<u64>(ps.passthrough_kept),
               static_cast<u64>(ps.stub_bytes_written),
               reinterpret_cast<u64>(&rt_entry_trampoline));
        sc(NR_exit_group, 0);
    }

    // Utility Mode 3: On-Device Live Self-Test & Latency Benchmark
    if (argc == 3 && rt_streq(argv[1], "--selftest")) {
        const char* arena_file = argv[2];
        bool ok = arena_init_or_attach(arena_file, true);
        if (!ok) {
            rt_log("SELFTEST_FAIL arena_init\n");
            sc(NR_exit_group, 2);
        }
        ArenaBenchResult br = binder_arena_selftest();

        // Measure seccomp-bpf + SIGSYS latency live on this phone's kernel!
        install_sigsys_handler();
        int sf = install_seccomp_filter();

        struct TimeSpec { i64 tv_sec; i64 tv_nsec; };
        TimeSpec t0{}, t1{};
        sc(NR_clock_gettime, 1, reinterpret_cast<u64>(&t0));
        for (int i = 0; i < 2000; ++i) {
            u64 regs[9] = {0, 0, 0, 0, 0, 0, 0, 0, NR_getuid};
            rt_dispatch_syscall(regs);
        }
        sc(NR_clock_gettime, 1, reinterpret_cast<u64>(&t1));
        u64 fast_ns = static_cast<u64>((t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec)) / 2000ULL;

        rt_log("SELFTEST_OK page_size=%u seccomp=%d binder_rtt_ns=%u prop_ns=%u fast_uid_ns=%u rt_entry=0x%x\n",
               g_cfg.host_page_size,
               static_cast<i64>(sf),
               br.binder_rtt_ns_64b,
               br.prop_lookup_ns,
               fast_ns,
               reinterpret_cast<u64>(&rt_entry_trampoline));
        sc(NR_exit_group, br.passed && sf == 0 ? 0 : 1);
    }

    // Standard Container Execution Mode:
    //   fiveos_rt [+]ROOT_DIR GUEST_PROG ARGV0 [ARGS...]
    if (argc < 4) {
        rt_die("usage: fiveos_rt [+][!]ROOT_DIR GUEST_PROG ARGV0 [ARGS...]");
    }

    const char* root_spec = argv[1];
    if (*root_spec == '+') { g_cfg.inherited_filter = true; ++root_spec; }
    if (*root_spec == '!') { g_cfg.trace_syscalls = true; ++root_spec; }
    if (*root_spec != '/') rt_die("fiveos_rt: ROOT_DIR must be absolute");

    u64 rlen = rt_strlen(root_spec);
    if (rlen >= sizeof(g_cfg.root_dir)) rt_die("fiveos_rt: ROOT_DIR too long");
    rt_memcpy(g_cfg.root_dir, root_spec, rlen + 1);
    g_cfg.root_len = static_cast<u32>(rlen);

    // Arena file lives beside rootfs: `<root>/../run/arena.shm`
    const char* asfx = "/../run/arena.shm";
    rt_memcpy(g_cfg.arena_path, g_cfg.root_dir, g_cfg.root_len);
    rt_memcpy(g_cfg.arena_path + g_cfg.root_len, asfx, rt_strlen(asfx) + 1);

    vfs_init(g_cfg.root_dir, true /*Tier 1 Treble sp-hal GPU passthrough*/);
    vfs_load_after_exec(static_cast<u32>(sc(NR_getpid)));

    // Attach (or create if PID is first init process) the shared Binder/Props Arena
    bool is_first = !g_cfg.inherited_filter;
    if (!arena_init_or_attach(g_cfg.arena_path, is_first)) {
        if (is_first) {
            rt_die("fiveos_rt: failed to initialize shared Arena at %s", g_cfg.arena_path);
        }
    }

    // Disable ARMv8.3 PAC user keys if advertised (prevents fork key mismatch on some OEM kernels)
    if (hwcap & (1ULL << 30)) {
        sc(NR_prctl, 60 /*PR_PAC_SET_ENABLED_KEYS*/, 0xf, 0, 0, 0);
    }

    install_sigsys_handler();

    LoadedElf main_elf{}, interp_elf{};
    int le = load_guest_elf(argv[2], main_elf, false);
    if (le < 0) rt_die("fiveos_rt: failed to load %s (err=%d)", argv[2], static_cast<i64>(-le));
    if (main_elf.interp[0]) {
        int ie = load_guest_elf(main_elf.interp, interp_elf, true);
        if (ie < 0) rt_die("fiveos_rt: failed to load interp %s (err=%d)", main_elf.interp, static_cast<i64>(-ie));
    }

    // Build guest initial stack: [guest_argc, guest_argv..., NULL, envp..., NULL, patched_auxv...]
    int guest_argc = argc - 3;
    u64 slots = 1 + static_cast<u64>(guest_argc) + 1 + static_cast<u64>(envc) + 1 + static_cast<u64>(auxc) * 2;
    auto* gstack = reinterpret_cast<u64*>(
        (reinterpret_cast<u64>(__builtin_alloca(slots * 8 + 32)) + 15ULL) & ~15ULL);
    u64* w = gstack;
    *w++ = static_cast<u64>(guest_argc);
    for (int i = 0; i < guest_argc; ++i) *w++ = reinterpret_cast<u64>(argv[3 + i]);
    *w++ = 0;
    for (int i = 0; i < envc; ++i) *w++ = reinterpret_cast<u64>(envp[i]);
    *w++ = 0;
    for (int i = 0; i < auxc; ++i) {
        u64 k = auxv[i * 2];
        u64 v = auxv[i * 2 + 1];
        if (k == 3 /*AT_PHDR*/)   v = main_elf.phdr;
        else if (k == 5 /*AT_PHNUM*/) v = main_elf.phnum;
        else if (k == 7 /*AT_BASE*/)  v = interp_elf.entry ? interp_elf.base : 0;
        else if (k == 9 /*AT_ENTRY*/) v = main_elf.entry;
        else if (k == 31 /*AT_EXECFN*/) v = reinterpret_cast<u64>(argv[2]);
        else if (k >= 11 && k <= 14) v = 0;  // Spoof AT_UID/EUID/GID/EGID = 0 (virtual root inside container)
        else if (k == 23 /*AT_SECURE*/) v = 0;
        *w++ = k;
        *w++ = v;
    }

    if (!g_cfg.inherited_filter) {
        sc(NR_chdir, reinterpret_cast<u64>(g_cfg.root_dir));
        int sf = install_seccomp_filter();
        if (sf < 0) rt_die("fiveos_rt: seccomp install failed (err=%d)", static_cast<i64>(-sf));
    }

    u64 target_pc = interp_elf.entry ? interp_elf.entry : main_elf.entry;
    rt_jump(reinterpret_cast<u64>(gstack), target_pc);
}

}  // namespace fiveos
