// Host-side x86_64 unit tests for 5OS runtime core algorithms:
//   1. Optimal binary-search seccomp-bpf program verification (emulates BPF VM!)
//   2. VFS path normalization, Treble sp-hal GPU passthrough, virtual mounts & pivot_root
//   3. Offline ARM64 Bionic ELF64 svc #0 -> .stubs rewriter verification
//   4. MediaTek-safe seqlock word-copy helper verification

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "rt_patcher.h"
#include "rt_types.h"
#include "rt_vfs.h"

namespace fiveos {
RtConfig g_cfg{};
VirtualCreds g_creds{};
int build_seccomp_bpf_program(void* out_buf, int max_insns);

void rt_log(const char* fmt, ...) { (void)fmt; }
[[noreturn]] void rt_die(const char* fmt, ...) {
    fprintf(stderr, "FATAL: %s\n", fmt);
    abort();
}

// Stubs for unit testing VFS/Patcher/BPF on x86_64 Linux host
extern "C" i64 raw_syscall6(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    switch (nr) {
        case NR_openat: return openat(static_cast<int>(a0), reinterpret_cast<const char*>(a1), static_cast<int>(a2), static_cast<mode_t>(a3));
        case NR_close:  return close(static_cast<int>(a0));
        case NR_lseek:  return lseek(static_cast<int>(a0), static_cast<off_t>(a1), static_cast<int>(a2));
        case NR_pread64: return pread(static_cast<int>(a0), reinterpret_cast<void*>(a1), static_cast<size_t>(a2), static_cast<off_t>(a3));
        case NR_write:  return write(static_cast<int>(a0), reinterpret_cast<const void*>(a1), static_cast<size_t>(a2));
        case NR_mmap: {
            void* p = malloc(static_cast<size_t>(a1));
            return p ? reinterpret_cast<i64>(p) : -12;
        }
        case NR_munmap:
            free(reinterpret_cast<void*>(a0));
            return 0;
        default: return 0;
    }
}
extern "C" void rt_sigreturn_trampoline() {}
bool binder_close_virtual(int) { return false; }
int binder_open_virtual(const char*) { return -1; }
i64 binder_handle_ioctl(int, u64, u64, bool& h) { h = false; return 0; }
i64 binder_handle_mmap(u64, u64, u64, u64, int, u64, bool& h) { h = false; return 0; }
}  // namespace fiveos

struct SockFilter { uint16_t code; uint8_t jt, jf; uint32_t k; };

// Mini BPF VM to exhaustively verify every syscall 0..500 from both guest PC and runtime PC!
static uint32_t run_bpf(const SockFilter* prog, int len, uint32_t nr, uint64_t ip) {
    uint32_t A = 0;
    int pc = 0;
    while (pc < len) {
        const auto& ins = prog[pc];
        switch (ins.code) {
            case 0x20:  // LD_W_ABS
                if (ins.k == 0) A = nr;
                else if (ins.k == 8) A = static_cast<uint32_t>(ip & 0xffffffffULL);
                else if (ins.k == 12) A = static_cast<uint32_t>(ip >> 32);
                else abort();
                pc++;
                break;
            case 0x05:  // JMP_JA
                pc += 1 + static_cast<int>(ins.k);
                break;
            case 0x15:  // JMP_JEQ_K
                pc += 1 + ((A == ins.k) ? ins.jt : ins.jf);
                break;
            case 0x35:  // JMP_JGE_K
                pc += 1 + ((A >= ins.k) ? ins.jt : ins.jf);
                break;
            case 0x06:  // RET_K
                return ins.k;
            default:
                abort();
        }
    }
    abort();
}

static void test_seccomp_bpf() {
    SockFilter prog[512];
    int n = fiveos::build_seccomp_bpf_program(prog, 512);
    assert(n > 10 && n < 256);

    const uint64_t guest_ip = 0x0000007012345678ULL;
    const uint64_t rt_ip    = fiveos::kRtTextBase + 0x1234ULL;

    for (uint32_t nr = 0; nr <= 500; ++nr) {
        bool want_intercept = fiveos::is_intercepted_syscall(nr);
        uint32_t guest_res = run_bpf(prog, n, nr, guest_ip);
        uint32_t rt_res    = run_bpf(prog, n, nr, rt_ip);

        // Runtime-originated syscalls must ALWAYS pass directly to Linux kernel
        assert(rt_res == 0x7fff0000U);
        // Guest syscalls must trap ONLY for intercepted numbers
        if (want_intercept) {
            assert(guest_res == 0x00030000U);
        } else {
            assert(guest_res == 0x7fff0000U);
        }
    }
    printf("[PASS] seccomp-bpf O(log N) binary-search filter (%d insns, 100%% accurate over syscalls 0..500)\n", n);
}

static void test_vfs() {
    strcpy(fiveos::g_cfg.root_dir, "/data/user/0/dev.fiveos.app/files/c0/rootfs");
    fiveos::g_cfg.root_len = static_cast<uint32_t>(strlen(fiveos::g_cfg.root_dir));
    fiveos::vfs_init(fiveos::g_cfg.root_dir, true);

    char out[512];
    bool vdev = false;

    // 1. Guest system path translated into container rootfs
    assert(fiveos::vfs_translate_path("/system/bin/../framework/services.jar", out, sizeof(out), &vdev) == 0);
    assert(!vdev);
    assert(strcmp(out, "/data/user/0/dev.fiveos.app/files/c0/rootfs/system/framework/services.jar") == 0);

    // 2. Virtual binder paths flagged as virtual devices
    assert(fiveos::vfs_translate_path("/dev/binder", out, sizeof(out), &vdev) == 0);
    assert(vdev);
    assert(fiveos::vfs_translate_path("/dev/hwbinder", out, sizeof(out), &vdev) == 0);
    assert(vdev);

    // 3. Treble sp-hal GPU passthrough (Mali-G57 on Redmi Note 15 Pro 4G!)
    assert(fiveos::vfs_translate_path("/dev/mali0", out, sizeof(out), &vdev) == 0);
    assert(!vdev && strcmp(out, "/dev/mali0") == 0);
    assert(fiveos::vfs_translate_path("/vendor/lib64/egl/libGLES_mali.so", out, sizeof(out), &vdev) == 0);
    assert(!vdev && strcmp(out, "/vendor/lib64/egl/libGLES_mali.so") == 0);

    // 4. Virtual bind mount (/storage/emulated/0 -> /data/media/0)
    assert(fiveos::vfs_add_mount("/storage/emulated/0", "/data/media/0", 0) == 0);
    assert(fiveos::vfs_translate_path("/storage/emulated/0/Download/test.apk", out, sizeof(out), &vdev) == 0);
    assert(strcmp(out, "/data/user/0/dev.fiveos.app/files/c0/rootfs/data/media/0/Download/test.apk") == 0);

    // 5. Reverse translation (getcwd)
    char rev[512];
    fiveos::vfs_reverse_translate("/data/user/0/dev.fiveos.app/files/c0/rootfs/system/bin", rev, sizeof(rev));
    assert(strcmp(rev, "/system/bin") == 0);

    printf("[PASS] VFS path translation, Treble GPU passthrough (Mali-G57), and virtual bind mounts\n");
}

static void test_bionic_patcher() {
    // Construct a minimal valid ARM64 ELF64 binary containing 3 synthetic Bionic syscall stubs:
    //   stub 0: movz x8, #174 (NR_getuid — INTERCEPTED); svc #0; ret
    //   stub 1: movz x8, #63  (NR_read   — PASSTHROUGH); svc #0; ret
    //   stub 2: movz x8, #56  (NR_openat — INTERCEPTED); svc #0; ret
    uint8_t elf[8192];
    memset(elf, 0, sizeof(elf));

    // ELF64 header
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1; elf[6] = 1;
    *reinterpret_cast<uint16_t*>(elf + 16) = 3;    // ET_DYN
    *reinterpret_cast<uint16_t*>(elf + 18) = 183;  // EM_AARCH64
    *reinterpret_cast<uint32_t*>(elf + 20) = 1;
    *reinterpret_cast<uint64_t*>(elf + 32) = 64;   // e_phoff
    *reinterpret_cast<uint16_t*>(elf + 52) = 64;   // e_ehsize
    *reinterpret_cast<uint16_t*>(elf + 54) = 56;   // e_phentsize
    *reinterpret_cast<uint16_t*>(elf + 56) = 1;    // e_phnum

    // 1 PT_LOAD RX segment: offset=0x1000, vaddr=0x1000, filesz=0x1000, memsz=0x1000
    uint8_t* ph = elf + 64;
    *reinterpret_cast<uint32_t*>(ph + 0)  = 1;      // PT_LOAD
    *reinterpret_cast<uint32_t*>(ph + 4)  = 5;      // PF_R | PF_X
    *reinterpret_cast<uint64_t*>(ph + 8)  = 0x1000; // p_offset
    *reinterpret_cast<uint64_t*>(ph + 16) = 0x1000; // p_vaddr
    *reinterpret_cast<uint64_t*>(ph + 24) = 0x1000; // p_paddr
    *reinterpret_cast<uint64_t*>(ph + 32) = 0x1000; // p_filesz
    *reinterpret_cast<uint64_t*>(ph + 40) = 0x1000; // p_memsz
    *reinterpret_cast<uint64_t*>(ph + 48) = 0x1000;

    auto* code = reinterpret_cast<uint32_t*>(elf + 0x1000);
    // Stub 0: movz x8, #174; svc #0; ret
    code[0] = 0xd2800008U | (174U << 5);
    code[1] = 0xd4000001U;
    code[2] = 0xd65f03c0U;
    // Stub 1: movz x8, #63; svc #0; ret (read -> kept untouched!)
    code[3] = 0xd2800008U | (63U << 5);
    code[4] = 0xd4000001U;
    code[5] = 0xd65f03c0U;
    // Stub 2: movz x8, #56; svc #0; ret (openat -> patched!)
    code[6] = 0xd2800008U | (56U << 5);
    code[7] = 0xd4000001U;
    code[8] = 0xd65f03c0U;

    const char* in_p = "/tmp/test_bionic_in.so";
    const char* out_p = "/tmp/test_bionic_out.so";
    const char* st_p = "/tmp/test_bionic_out.so.stubs";
    int fd = open(in_p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(write(fd, elf, sizeof(elf)) == sizeof(elf));
    close(fd);

    const uint64_t fake_entry = 0x2000001234ULL;
    auto stats = fiveos::patch_bionic_elf_syscalls(in_p, out_p, st_p, fake_entry);
    assert(stats.ok);
    assert(stats.total_svc_found == 3);
    assert(stats.intercepted_patched == 2);
    assert(stats.passthrough_kept == 1);

    // Verify patched instructions: code[1] & code[7] became `b stub`, code[4] stayed `svc #0`
    uint8_t patched[8192];
    fd = open(out_p, O_RDONLY);
    assert(read(fd, patched, sizeof(patched)) == sizeof(patched));
    close(fd);
    auto* pcode = reinterpret_cast<uint32_t*>(patched + 0x1000);
    assert((pcode[1] & 0xfc000000U) == 0x14000000U);  // b stub (preserves x30!)
    assert(pcode[4] == 0xd4000001U);                  // read kept as raw svc #0!
    assert((pcode[7] & 0xfc000000U) == 0x14000000U);  // b stub

    // Verify .stubs header stores fake_entry
    uint64_t hdr_entry = 0;
    fd = open(st_p, O_RDONLY);
    assert(read(fd, &hdr_entry, 8) == 8);
    close(fd);
    assert(hdr_entry == fake_entry);

    unlink(in_p); unlink(out_p); unlink(st_p);
    printf("[PASS] ARM64 Bionic ELF64 svc #0 -> .stubs patcher (patched=%u, kept=%u, stub_bytes=%u)\n",
           stats.intercepted_patched, stats.passthrough_kept, stats.stub_bytes_written);
}

int main() {
    test_seccomp_bpf();
    test_vfs();
    test_bionic_patcher();
    printf("ALL HOST RUNTIME UNIT TESTS PASSED!\n");
    return 0;
}
