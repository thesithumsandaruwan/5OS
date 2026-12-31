#include "rt_arena.h"
#include "rt_vfs.h"

namespace fiveos {

namespace {

VirtualMountNs g_ns{};

// Normalize path (collapses '//', removes '/./', resolves '/..')
static bool normalize_path(const char* in, char* out, size_t cap) {
    if (!in || !out || cap < 2) return false;
    if (in[0] != '/') {
        // Relative path: keep as-is for kernel AT_FDCWD handling unless needed
        u64 n = rt_strlen(in);
        if (n + 1 > cap) return false;
        rt_memcpy(out, in, n + 1);
        return true;
    }

    size_t w = 0;
    out[w++] = '/';
    const char* p = in;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char* seg = p;
        while (*p && *p != '/') ++p;
        size_t slen = static_cast<size_t>(p - seg);
        if (slen == 1 && seg[0] == '.') continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            if (w > 1) {
                while (w > 1 && out[w - 1] == '/') --w;
                while (w > 1 && out[w - 1] != '/') --w;
                if (w > 1 && out[w - 1] == '/') --w;
            }
            continue;
        }
        if (w > 1) {
            if (w + 1 >= cap) return false;
            out[w++] = '/';
        }
        if (w + slen >= cap) return false;
        rt_memcpy(out + w, seg, slen);
        w += slen;
    }
    if (w > 1 && out[w - 1] == '/') --w;
    out[w] = '\0';
    return true;
}

static bool is_under(const char* path, const char* prefix, u32 prefix_len) {
    for (u32 i = 0; i < prefix_len; ++i) {
        if (path[i] != prefix[i]) return false;
    }
    return path[prefix_len] == '\0' || path[prefix_len] == '/' || (prefix_len == 1 && prefix[0] == '/');
}

static bool is_virtual_binder_path(const char* clean) {
    return rt_streq(clean, "/dev/binder") ||
           rt_streq(clean, "/dev/hwbinder") ||
           rt_streq(clean, "/dev/vndbinder") ||
           rt_streq(clean, "/dev/binderfs/binder");
}

static bool is_host_gpu_passthrough_path(const char* clean) {
    if (!g_cfg.passthrough_host_gpu) return false;
    // Tier 1 Treble sp-hal direct GPU driver passthrough:
    // Allows guest Bionic processes to talk directly to Mali-G57 (/dev/mali0),
    // Adreno (/dev/kgsl-3d0), PowerVR (/dev/pvr_sync), Xclipse, and DMA-HEAP!
    return rt_streq(clean, "/dev/mali0") ||
           rt_streq(clean, "/dev/kgsl-3d0") ||
           rt_streq(clean, "/dev/pvr_sync") ||
           rt_streq(clean, "/dev/ion") ||
           rt_starts_with(clean, "/dev/dma_heap") ||
           rt_starts_with(clean, "/dev/dri") ||
           rt_starts_with(clean, "/vendor/lib64/egl") ||
           rt_starts_with(clean, "/vendor/lib64/hw/vulkan.") ||
           rt_starts_with(clean, "/vendor/lib64/hw/gralloc.") ||
           rt_starts_with(clean, "/vendor/lib64/libGLES_mali.so") ||
           rt_starts_with(clean, "/vendor/lib64/libmali") ||
           rt_starts_with(clean, "/vendor/lib64/libgsl.so") ||
           rt_starts_with(clean, "/vendor/lib64/libadreno");
}

static bool is_host_kernel_pseudo_path(const char* clean) {
    return rt_streq(clean, "/dev/null") ||
           rt_streq(clean, "/dev/zero") ||
           rt_streq(clean, "/dev/urandom") ||
           rt_streq(clean, "/dev/random") ||
           rt_streq(clean, "/dev/ashmem") ||
           rt_starts_with(clean, "/proc/") ||
           rt_streq(clean, "/proc") ||
           rt_starts_with(clean, "/sys/") ||
           rt_streq(clean, "/sys");
}

static i64 do_execve(const char* guest_path, char** argv, char** envp) {
    char host_path[512];
    int te = vfs_translate_path(guest_path, host_path, sizeof(host_path));
    if (te < 0) return te;

    i64 fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(host_path), 02000000 /*O_CLOEXEC*/, 0);
    if (fd < 0) return fd;

    char hdr[128] = {};
    i64 n = sc(NR_pread64, static_cast<u64>(fd), reinterpret_cast<u64>(hdr), 127, 0);
    sc(NR_close, static_cast<u64>(fd));
    if (n < 4) return -8 /*-ENOEXEC*/;
    hdr[n] = '\0';

    // Always re-exec our own runtime launcher in apk_data_file (nativeLibraryDir),
    // which is 100% allowed execute_no_trans on Android 12-17 with targetSdk=36!
    if (g_cfg.rt_exe_path[0] == '\0') {
        i64 k = sc(NR_readlinkat, static_cast<u64>(-100LL), reinterpret_cast<u64>("/proc/self/exe"),
                   reinterpret_cast<u64>(g_cfg.rt_exe_path), sizeof(g_cfg.rt_exe_path) - 1);
        if (k <= 0) return -2;
        g_cfg.rt_exe_path[k] = '\0';
    }

    char root_arg[280];
    int ra = 0;
    root_arg[ra++] = '+';  // Inherited seccomp filter flag
    if (g_cfg.trace_syscalls) root_arg[ra++] = '!';
    rt_memcpy(root_arg + ra, g_cfg.root_dir, g_cfg.root_len + 1);

    int ac = 0;
    while (argv && argv[ac] && ac < 256) ++ac;

    const char* new_av[272];
    int k = 0;
    new_av[k++] = "fiveos_rt";
    new_av[k++] = root_arg;

    char interp[128] = {};
    if (hdr[0] == '#' && hdr[1] == '!') {
        // Handle #! shebang scripts cleanly inside guest rootfs
        int i = 2;
        while (hdr[i] == ' ') ++i;
        int start = i;
        while (hdr[i] && hdr[i] != '\n' && hdr[i] != ' ' && hdr[i] != '\r') ++i;
        bool has_arg = (hdr[i] == ' ');
        hdr[i] = '\0';
        rt_memcpy(interp, hdr + start, static_cast<u64>(i - start + 1));
        new_av[k++] = interp;
        new_av[k++] = interp;
        if (has_arg) {
            ++i;
            while (hdr[i] == ' ') ++i;
            int astart = i;
            while (hdr[i] && hdr[i] != '\n' && hdr[i] != '\r') ++i;
            hdr[i] = '\0';
            if (hdr[astart]) new_av[k++] = hdr + astart;
        }
        new_av[k++] = guest_path;
        for (int j = 1; j < ac; ++j) new_av[k++] = argv[j];
    } else {
        if (*reinterpret_cast<const u32*>(hdr) != 0x464c457fU) return -8 /*-ENOEXEC*/;
        new_av[k++] = guest_path;
        new_av[k++] = (ac > 0 && argv[0]) ? argv[0] : guest_path;
        for (int j = 1; j < ac; ++j) new_av[k++] = argv[j];
    }
    new_av[k] = nullptr;

    vfs_save_for_exec(static_cast<u32>(sc(NR_getpid)));
    return sc(NR_execve, reinterpret_cast<u64>(g_cfg.rt_exe_path),
              reinterpret_cast<u64>(new_av), reinterpret_cast<u64>(envp));
}

}  // namespace

void vfs_init(const char* root_dir, bool passthrough_host_gpu) {
    rt_memset(&g_ns, 0, sizeof(g_ns));
    u64 rlen = rt_strlen(root_dir);
    if (rlen >= sizeof(g_ns.pivot_root)) rlen = sizeof(g_ns.pivot_root) - 1;
    rt_memcpy(g_ns.pivot_root, root_dir, rlen + 1);
    g_ns.pivot_len = static_cast<u32>(rlen);
    g_cfg.passthrough_host_gpu = passthrough_host_gpu;
}

int vfs_add_mount(const char* guest_target, const char* source, u32 flags) {
    if (!guest_target || !source) return -22;
    char ct[256], cs[256];
    if (!normalize_path(guest_target, ct, sizeof(ct))) return -36;
    if (!normalize_path(source, cs, sizeof(cs))) return -36;

    u32 tl = static_cast<u32>(rt_strlen(ct));
    u32 sl = static_cast<u32>(rt_strlen(cs));
    if (g_ns.count >= kMaxVirtualMounts || g_ns.pool_used + tl + sl + 2 > kMountPoolBytes) {
        return -12 /*-ENOMEM*/;
    }

    VirtualMount& m = g_ns.mounts[g_ns.count++];
    m.target_off = g_ns.pool_used;
    m.target_len = tl;
    rt_memcpy(g_ns.pool + m.target_off, ct, tl + 1);
    m.source_off = m.target_off + tl + 1;
    m.source_len = sl;
    rt_memcpy(g_ns.pool + m.source_off, cs, sl + 1);
    m.flags = flags;
    g_ns.pool_used += tl + sl + 2;
    return 0;
}

int vfs_remove_mount(const char* guest_target) {
    char ct[256];
    if (!normalize_path(guest_target, ct, sizeof(ct))) return 0;
    for (int i = static_cast<int>(g_ns.count) - 1; i >= 0; --i) {
        if (rt_streq(g_ns.pool + g_ns.mounts[i].target_off, ct)) {
            for (u32 k = static_cast<u32>(i); k + 1 < g_ns.count; ++k) {
                g_ns.mounts[k] = g_ns.mounts[k + 1];
            }
            --g_ns.count;
            return 0;
        }
    }
    return 0;
}

int vfs_pivot_root(const char* new_root) {
    char cn[256], resolved[512];
    if (!normalize_path(new_root, cn, sizeof(cn))) return -22;
    if (rt_streq(cn, "/")) return 0;
    int e = vfs_translate_path(cn, resolved, sizeof(resolved));
    if (e < 0) return e;
    u64 rl = rt_strlen(resolved);
    if (rl >= sizeof(g_ns.pivot_root)) return -36;
    rt_memcpy(g_ns.pivot_root, resolved, rl + 1);
    g_ns.pivot_len = static_cast<u32>(rl);
    return 0;
}

int vfs_translate_path(const char* guest_path, char* host_out, size_t host_cap, bool* is_virtual_dev) {
    if (is_virtual_dev) *is_virtual_dev = false;
    if (!guest_path || !host_out || host_cap < 4) return -22;

    // Pass relative paths straight through (kernel resolves against CWD, already inside guest rootfs)
    if (guest_path[0] != '/') {
        u64 n = rt_strlen(guest_path);
        if (n + 1 > host_cap) return -36;
        rt_memcpy(host_out, guest_path, n + 1);
        return 0;
    }

    char clean[512];
    if (!normalize_path(guest_path, clean, sizeof(clean))) return -36;

    // Already rooted inside the host container path (prevents double-prefixing)
    if (g_cfg.root_len > 0 && is_under(clean, g_cfg.root_dir, g_cfg.root_len)) {
        u64 cl = rt_strlen(clean);
        if (cl + 1 > host_cap) return -36;
        rt_memcpy(host_out, clean, cl + 1);
        return 0;
    }

    if (is_virtual_binder_path(clean)) {
        if (is_virtual_dev) *is_virtual_dev = true;
        u64 cl = rt_strlen(clean);
        if (cl + 1 > host_cap) return -36;
        rt_memcpy(host_out, clean, cl + 1);
        return 0;
    }

    if (is_host_gpu_passthrough_path(clean) || is_host_kernel_pseudo_path(clean)) {
        u64 cl = rt_strlen(clean);
        if (cl + 1 > host_cap) return -36;
        rt_memcpy(host_out, clean, cl + 1);
        return 0;
    }

    // Check explicit virtual bind mounts (deepest match wins, newest breaks ties)
    int best_idx = -1;
    u32 best_len = 0;
    for (int i = static_cast<int>(g_ns.count) - 1; i >= 0; --i) {
        const VirtualMount& m = g_ns.mounts[i];
        if (m.target_len >= best_len && is_under(clean, g_ns.pool + m.target_off, m.target_len)) {
            best_len = m.target_len;
            best_idx = i;
        }
    }

    if (best_idx >= 0) {
        const VirtualMount& m = g_ns.mounts[best_idx];
        const char* src = g_ns.pool + m.source_off;
        const char* suffix = clean + m.target_len;
        if (m.flags & kMntFlagPassthrough) {
            u64 slen = rt_strlen(suffix);
            if (m.source_len + slen + 1 > host_cap) return -36;
            rt_memcpy(host_out, src, m.source_len);
            rt_memcpy(host_out + m.source_len, suffix, slen + 1);
            return 0;
        }
        // Mount target points to another path inside guest rootfs
        char mapped[512];
        u64 slen = rt_strlen(suffix);
        if (m.source_len + slen + 1 > sizeof(mapped)) return -36;
        rt_memcpy(mapped, src, m.source_len);
        rt_memcpy(mapped + m.source_len, suffix, slen + 1);
        u64 ml = rt_strlen(mapped);
        if (g_ns.pivot_len + ml + 1 > host_cap) return -36;
        rt_memcpy(host_out, g_ns.pivot_root, g_ns.pivot_len);
        rt_memcpy(host_out + g_ns.pivot_len, mapped, ml + 1);
        return 0;
    }

    u64 cl = rt_strlen(clean);
    if (g_ns.pivot_len + cl + 1 > host_cap) return -36;
    rt_memcpy(host_out, g_ns.pivot_root, g_ns.pivot_len);
    rt_memcpy(host_out + g_ns.pivot_len, clean, cl + 1);
    return 0;
}

size_t vfs_reverse_translate(const char* host_path, char* guest_out, size_t guest_cap) {
    if (!host_path || !guest_out || guest_cap < 2) return 0;
    if (g_ns.pivot_len > 0 && is_under(host_path, g_ns.pivot_root, g_ns.pivot_len)) {
        const char* rel = host_path + g_ns.pivot_len;
        if (*rel == '\0') {
            guest_out[0] = '/';
            guest_out[1] = '\0';
            return 1;
        }
        u64 rl = rt_strlen(rel);
        if (rl + 1 > guest_cap) rl = guest_cap - 1;
        rt_memcpy(guest_out, rel, rl);
        guest_out[rl] = '\0';
        return rl;
    }
    u64 hl = rt_strlen(host_path);
    if (hl + 1 > guest_cap) hl = guest_cap - 1;
    rt_memcpy(guest_out, host_path, hl);
    guest_out[hl] = '\0';
    return hl;
}

bool vfs_save_for_exec(u32 pid) {
    if (g_ns.count == 0) return true;
    char path[320];
    rt_memcpy(path, g_cfg.root_dir, g_cfg.root_len);
    const char* sfx = "/../run/ns_";
    u64 sl = rt_strlen(sfx);
    rt_memcpy(path + g_cfg.root_len, sfx, sl);
    u64 pos = g_cfg.root_len + sl;
    char tmp[16];
    int n = 0;
    u32 v = pid;
    do { tmp[n++] = static_cast<char>('0' + (v % 10)); v /= 10; } while (v);
    while (n > 0) path[pos++] = tmp[--n];
    path[pos] = '\0';

    i64 fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(path), 01101 | 02000000, 0600);
    if (fd < 0) return false;
    sc(NR_write, static_cast<u64>(fd), reinterpret_cast<u64>(&g_ns), sizeof(g_ns));
    sc(NR_close, static_cast<u64>(fd));
    return true;
}

void vfs_load_after_exec(u32 pid) {
    char path[320];
    rt_memcpy(path, g_cfg.root_dir, g_cfg.root_len);
    const char* sfx = "/../run/ns_";
    u64 sl = rt_strlen(sfx);
    rt_memcpy(path + g_cfg.root_len, sfx, sl);
    u64 pos = g_cfg.root_len + sl;
    char tmp[16];
    int n = 0;
    u32 v = pid;
    do { tmp[n++] = static_cast<char>('0' + (v % 10)); v /= 10; } while (v);
    while (n > 0) path[pos++] = tmp[--n];
    path[pos] = '\0';

    i64 fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(path), 02000000, 0);
    if (fd < 0) return;
    sc(NR_read, static_cast<u64>(fd), reinterpret_cast<u64>(&g_ns), sizeof(g_ns));
    sc(NR_close, static_cast<u64>(fd));
    sc(NR_unlinkat, static_cast<u64>(-100LL), reinterpret_cast<u64>(path), 0);
}

// Unified syscall dispatcher invoked by both the 2 ns fast-path Bionic stubs
// and the SIGSYS seccomp-bpf fallback net.
extern "C" i64 rt_dispatch_syscall(u64 x[9]) {
    u64 nr = x[8];

    switch (nr) {
        // --- Virtual Credentials (2 ns fast path!) ---
        case NR_getuid:  return g_creds.ruid;
        case NR_geteuid: return g_creds.euid;
        case NR_getgid:  return g_creds.rgid;
        case NR_getegid: return g_creds.egid;
        case NR_setuid:
            g_creds.ruid = g_creds.euid = g_creds.suid = static_cast<u32>(x[0]);
            return 0;
        case NR_setgid:
            g_creds.rgid = g_creds.egid = g_creds.sgid = static_cast<u32>(x[0]);
            return 0;
        case NR_setreuid:
            if (static_cast<u32>(x[0]) != ~0U) g_creds.ruid = static_cast<u32>(x[0]);
            if (static_cast<u32>(x[1]) != ~0U) g_creds.euid = g_creds.suid = static_cast<u32>(x[1]);
            return 0;
        case NR_setregid:
            if (static_cast<u32>(x[0]) != ~0U) g_creds.rgid = static_cast<u32>(x[0]);
            if (static_cast<u32>(x[1]) != ~0U) g_creds.egid = g_creds.sgid = static_cast<u32>(x[1]);
            return 0;
        case NR_setresuid:
            if (static_cast<u32>(x[0]) != ~0U) g_creds.ruid = static_cast<u32>(x[0]);
            if (static_cast<u32>(x[1]) != ~0U) g_creds.euid = static_cast<u32>(x[1]);
            if (static_cast<u32>(x[2]) != ~0U) g_creds.suid = static_cast<u32>(x[2]);
            return 0;
        case NR_setresgid:
            if (static_cast<u32>(x[0]) != ~0U) g_creds.rgid = static_cast<u32>(x[0]);
            if (static_cast<u32>(x[1]) != ~0U) g_creds.egid = static_cast<u32>(x[1]);
            if (static_cast<u32>(x[2]) != ~0U) g_creds.sgid = static_cast<u32>(x[2]);
            return 0;
        case NR_getresuid:
            if (x[0]) *reinterpret_cast<u32*>(x[0]) = g_creds.ruid;
            if (x[1]) *reinterpret_cast<u32*>(x[1]) = g_creds.euid;
            if (x[2]) *reinterpret_cast<u32*>(x[2]) = g_creds.suid;
            return 0;
        case NR_getresgid:
            if (x[0]) *reinterpret_cast<u32*>(x[0]) = g_creds.rgid;
            if (x[1]) *reinterpret_cast<u32*>(x[1]) = g_creds.egid;
            if (x[2]) *reinterpret_cast<u32*>(x[2]) = g_creds.sgid;
            return 0;
        case NR_setgroups:
        case NR_capset:
        case NR_fchown:
        case NR_fchownat:
            return 0;
        case NR_capget:
            return sc(NR_capget, x[0], x[1]);

        // --- Virtual SELinux & Seccomp Guard (prevents guest zygote from breaking our filter!) ---
        case NR_seccomp:
            return 0;
        case NR_prctl:
            // PR_SET_SECCOMP(22), PR_SET_KEEPCAPS(8), PR_CAPBSET_DROP(24), PR_CAP_AMBIENT(47)
            if (x[0] == 22 || x[0] == 8 || x[0] == 24 || x[0] == 47) return 0;
            return sc(NR_prctl, x[0], x[1], x[2], x[3], x[4]);
        case NR_getxattr:
        case NR_lgetxattr:
        case NR_fgetxattr: {
            const char* name = reinterpret_cast<const char*>(x[1]);
            if (name && rt_streq(name, "security.selinux")) {
                u64 len = rt_strlen(g_creds.selinux_ctx) + 1;
                if (x[3] == 0) return static_cast<i64>(len);
                if (x[3] < len) return -34 /*-ERANGE*/;
                rt_memcpy(reinterpret_cast<void*>(x[2]), g_creds.selinux_ctx, len);
                return static_cast<i64>(len);
            }
            return -61 /*-ENODATA*/;
        }
        case NR_setxattr:
        case NR_lsetxattr:
        case NR_fsetxattr:
            return 0;

        // --- Scheduler Hygiene (Helio G200 / HyperOS UI smoothness protection) ---
        case NR_setpriority: {
            i32 prio = static_cast<i32>(x[2]);
            // Prevent random background guest services from hogging -20 over SurfaceFlinger/UI
            if (prio < -14 && g_creds.euid >= 10000) prio = -4;
            return sc(NR_setpriority, x[0], x[1], static_cast<u64>(static_cast<i64>(prio)));
        }

        // --- Virtual Mounts & Namespaces ---
        case NR_unshare:
            return 0;  // Virtual mount namespace is already per-process
        case NR_mount:
            return vfs_add_mount(reinterpret_cast<const char*>(x[1]),
                                 reinterpret_cast<const char*>(x[0]), 0);
        case NR_umount2:
            return vfs_remove_mount(reinterpret_cast<const char*>(x[0]));
        case NR_pivot_root:
        case NR_chroot:
            return vfs_pivot_root(reinterpret_cast<const char*>(x[0]));

        // --- Virtual Binder IPC ---
        case NR_close:
            if (binder_close_virtual(static_cast<int>(x[0]))) return 0;
            return sc(NR_close, x[0]);
        case NR_ioctl: {
            bool handled = false;
            i64 r = binder_handle_ioctl(static_cast<int>(x[0]), x[1], x[2], handled);
            if (handled) return r;
            return sc(NR_ioctl, x[0], x[1], x[2]);
        }
        case NR_mmap: {
            bool handled = false;
            i64 r = binder_handle_mmap(x[0], x[1], x[2], x[3], static_cast<int>(x[4]), x[5], handled);
            if (handled) return r;
            return sc(NR_mmap, x[0], x[1], x[2], x[3], x[4], x[5]);
        }

        // --- Path-Translated Filesystem Calls ---
        case NR_openat: {
            char hp[512];
            bool vdev = false;
            int e = vfs_translate_path(reinterpret_cast<const char*>(x[1]), hp, sizeof(hp), &vdev);
            if (e < 0) return e;
            if (vdev) return binder_open_virtual(hp);
            return sc(NR_openat, x[0], reinterpret_cast<u64>(hp), x[2], x[3]);
        }
        case NR_faccessat:
        case NR_faccessat2:
        case NR_mkdirat:
        case NR_unlinkat:
        case NR_fchmodat:
        case NR_newfstatat:
        case NR_readlinkat:
        case NR_statx: {
            char hp[512];
            int e = vfs_translate_path(reinterpret_cast<const char*>(x[1]), hp, sizeof(hp));
            if (e < 0) return e;
            return sc(nr, x[0], reinterpret_cast<u64>(hp), x[2], x[3], x[4], x[5]);
        }
        case NR_chdir:
        case NR_statfs:
        case NR_truncate: {
            char hp[512];
            int e = vfs_translate_path(reinterpret_cast<const char*>(x[0]), hp, sizeof(hp));
            if (e < 0) return e;
            return sc(nr, reinterpret_cast<u64>(hp), x[1], x[2]);
        }
        case NR_getcwd: {
            char raw[512];
            i64 r = sc(NR_getcwd, reinterpret_cast<u64>(raw), sizeof(raw));
            if (r < 0) return r;
            size_t gl = vfs_reverse_translate(raw, reinterpret_cast<char*>(x[0]), static_cast<size_t>(x[1]));
            return static_cast<i64>(gl + 1);
        }
        case NR_renameat:
        case NR_renameat2:
        case NR_linkat: {
            char hp1[512], hp2[512];
            int e1 = vfs_translate_path(reinterpret_cast<const char*>(x[1]), hp1, sizeof(hp1));
            if (e1 < 0) return e1;
            int e2 = vfs_translate_path(reinterpret_cast<const char*>(x[3]), hp2, sizeof(hp2));
            if (e2 < 0) return e2;
            return sc(nr, x[0], reinterpret_cast<u64>(hp1), x[2], reinterpret_cast<u64>(hp2), x[4]);
        }
        case NR_symlinkat: {
            char hp[512];
            int e = vfs_translate_path(reinterpret_cast<const char*>(x[2]), hp, sizeof(hp));
            if (e < 0) return e;
            return sc(NR_symlinkat, x[0], x[1], reinterpret_cast<u64>(hp));
        }
        case NR_execve:
            return do_execve(reinterpret_cast<const char*>(x[0]),
                             reinterpret_cast<char**>(x[1]),
                             reinterpret_cast<char**>(x[2]));
        case NR_execveat:
            return do_execve(reinterpret_cast<const char*>(x[1]),
                             reinterpret_cast<char**>(x[2]),
                             reinterpret_cast<char**>(x[3]));

        default:
            return sc(nr, x[0], x[1], x[2], x[3], x[4], x[5]);
    }
}

}  // namespace fiveos
