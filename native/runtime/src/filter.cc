#include "rt_vfs.h"

namespace fiveos {

namespace {

struct SockFilter {
    u16 code;
    u8 jt;
    u8 jf;
    u32 k;
};

struct SockFprog {
    u16 len;
    SockFilter* filter;
};

// BPF opcodes
constexpr u16 BPF_LD_W_ABS   = 0x20;
constexpr u16 BPF_JMP_JA     = 0x05;
constexpr u16 BPF_JMP_JEQ_K  = 0x15;
constexpr u16 BPF_JMP_JGE_K  = 0x35;
constexpr u16 BPF_RET_K      = 0x06;

constexpr u32 SECCOMP_RET_ALLOW = 0x7fff0000U;
constexpr u32 SECCOMP_RET_TRAP  = 0x00030000U;

constexpr u16 kInterceptedNrs[] = {
#define X(n) static_cast<u16>(n),
    FIVEOS_INTERCEPTED_SYSCALLS(X)
#undef X
};
constexpr int kNumIntercepted = static_cast<int>(sizeof(kInterceptedNrs) / sizeof(kInterceptedNrs[0]));

// Recursively emits an O(log N) binary search decision tree over contiguous
// ranges of intercepted syscall numbers. Returns placeholder k=1 for intercepted
// calls and SECCOMP_RET_ALLOW immediately for harmless calls (so Linux's
// kernel seccomp bitmap caches all unintercepted syscalls at zero cost!).
void emit_range_tree(SockFilter* f, int& n, const u32* bounds, int lo, int hi) {
    if (lo == hi) {
        f[n++] = {BPF_RET_K, 0, 0, (lo & 1) ? 1U : SECCOMP_RET_ALLOW};
        return;
    }
    int mid = (lo + hi) / 2;
    int branch_idx = n++;
    int left_start = n;
    emit_range_tree(f, n, bounds, lo, mid);
    int left_len = n - left_start;
    if (left_len > 255) {
        rt_die("seccomp: BPF tree branch exceeded 255 instructions");
    }
    // If nr >= bounds[mid], jump over left subtree to right subtree
    f[branch_idx] = {BPF_JMP_JGE_K, static_cast<u8>(left_len), 0, bounds[mid]};
    emit_range_tree(f, n, bounds, mid + 1, hi);
}

// Linux ARM64 siginfo_t & ucontext_t layout for SIGSYS (SA_SIGINFO)
struct SigInfo {
    i32 si_signo;
    i32 si_errno;
    i32 si_code;
    i32 pad0;
    u64 si_call_addr;
    i32 si_syscall;
    u32 si_arch;
};

struct UContextArm64 {
    u64 uc_flags;
    u64 uc_link;
    u64 ss_sp;
    i32 ss_flags;
    i32 pad0;
    u64 ss_size;
    u64 uc_sigmask;
    u8  pad_sigmask[120];
    u64 fault_address;
    u64 regs[31];  // x0..x30
    u64 sp;
    u64 pc;
    u64 pstate;
};

struct KernelSigAction {
    void* sa_handler;
    u64 sa_flags;
    void* sa_restorer;
    u64 sa_mask;
};

constexpr i32 SYS_SECCOMP = 1;
constexpr i32 SIGSYS_NR   = 31;
constexpr u64 SA_SIGINFO_F  = 0x00000004ULL;
constexpr u64 SA_RESTORER_F = 0x04000000ULL;
constexpr u64 SA_NODEFER_F  = 0x40000000ULL;
constexpr u64 SA_RESTART_F  = 0x10000000ULL;
constexpr u64 SA_ONSTACK_F  = 0x08000000ULL;

static void on_sigsys(int /*sig*/, SigInfo* info, UContextArm64* uc) {
    if (!info || info->si_code != SYS_SECCOMP || !uc) {
        return;
    }

    // If Android's own host app seccomp filter rejected a syscall issued from
    // inside our runtime text window, gracefully return -ENOSYS instead of crashing!
    if (uc->pc >= kRtTextBase && uc->pc < kRtTextEnd) {
        static u64 logged_bitmap[8] = {};
        u32 nr = static_cast<u32>(uc->regs[8]);
        if (nr < 512 && !((logged_bitmap[nr >> 6] >> (nr & 63)) & 1ULL)) {
            logged_bitmap[nr >> 6] |= (1ULL << (nr & 63));
            rt_log("[host-seccomp] Android refused runtime syscall %d\n", static_cast<u64>(nr));
        }
        uc->regs[0] = static_cast<u64>(-38LL);  // -ENOSYS
        return;
    }

    // Keep SIGSYS unblocked across guest rt_sigprocmask calls
    constexpr u64 kKeepMask = (1ULL << (SIGSYS_NR - 1));
    if (uc->regs[8] == NR_rt_sigprocmask) {
        u64 old_mask = uc->uc_sigmask;
        auto* set = reinterpret_cast<u64*>(uc->regs[1]);
        auto* oldset = reinterpret_cast<u64*>(uc->regs[2]);
        if (set) {
            u64 m = *set;
            u64 how = uc->regs[0];
            uc->uc_sigmask = (how == 0) ? (old_mask | m)
                           : (how == 1) ? (old_mask & ~m)
                                        : m;
            uc->uc_sigmask &= ~kKeepMask;
        }
        if (oldset) {
            *oldset = old_mask;
        }
        uc->regs[0] = 0;
        return;
    }

    uc->uc_sigmask &= ~kKeepMask;
    u64 arg_regs[9] = {
        uc->regs[0], uc->regs[1], uc->regs[2], uc->regs[3],
        uc->regs[4], uc->regs[5], uc->regs[6], uc->regs[7],
        uc->regs[8],
    };
    uc->regs[0] = static_cast<u64>(rt_dispatch_syscall(arg_regs));
}

}  // namespace

void install_sigsys_handler() {
    KernelSigAction sa{};
    sa.sa_handler = reinterpret_cast<void*>(on_sigsys);
    sa.sa_flags = SA_SIGINFO_F | SA_NODEFER_F | SA_ONSTACK_F | SA_RESTORER_F | SA_RESTART_F;
    sa.sa_restorer = reinterpret_cast<void*>(rt_sigreturn_trampoline);
    sa.sa_mask = 0;
    sc(NR_rt_sigaction, SIGSYS_NR, reinterpret_cast<u64>(&sa), 0, 8);

    // Explicitly unblock SIGSYS
    u64 unblock = 1ULL << (SIGSYS_NR - 1);
    sc(NR_rt_sigprocmask, 1 /*SIG_UNBLOCK*/, reinterpret_cast<u64>(&unblock), 0, 8);
}

int build_seccomp_bpf_program(void* out_buf, int max_insns) {
    auto* f = reinterpret_cast<SockFilter*>(out_buf);
    int n = 0;

    // 1. Load seccomp_data.nr (offset 0) FIRST so Linux can populate its O(1) syscall bitmap!
    f[n++] = {BPF_LD_W_ABS, 0, 0, 0};

    // 2. Collapse adjacent intercepted syscall numbers into [start, end+1) intervals
    u32 bounds[2 * kNumIntercepted + 2];
    int nb = 0;
    for (int i = 0; i < kNumIntercepted; ++i) {
        if (i == 0 || kInterceptedNrs[i] != kInterceptedNrs[i - 1] + 1) {
            bounds[nb++] = kInterceptedNrs[i];
        }
        if (i == kNumIntercepted - 1 || kInterceptedNrs[i + 1] != kInterceptedNrs[i] + 1) {
            bounds[nb++] = static_cast<u32>(kInterceptedNrs[i]) + 1U;
        }
    }

    emit_range_tree(f, n, bounds, 0, nb);
    int check_ip_idx = n;

    // Replace all placeholder RET 1 leaves with unconditional jump to the IP check tail
    for (int i = 1; i < check_ip_idx; ++i) {
        if (f[i].code == BPF_RET_K && f[i].k == 1U) {
            f[i] = {BPF_JMP_JA, 0, 0, static_cast<u32>(check_ip_idx - i - 1)};
        }
    }

    // 3. Tail: check seccomp_data.instruction_pointer (little-endian: lo at +8, hi at +12)
    // If PC is inside [kRtTextBase, kRtTextEnd), ALLOW directly; else TRAP to SIGSYS!
    u32 rt_hi = static_cast<u32>(kRtTextBase >> 32);
    u32 rt_len = static_cast<u32>(kRtTextEnd - kRtTextBase);

    if (n + 6 > max_insns) return -1;
    f[n++] = {BPF_LD_W_ABS, 0, 0, 12};                     // load IP upper 32 bits
    f[n++] = {BPF_JMP_JEQ_K, 0, 2, rt_hi};                 // if hi != rt_hi -> TRAP (+2)
    f[n++] = {BPF_LD_W_ABS, 0, 0, 8};                      // load IP lower 32 bits
    f[n++] = {BPF_JMP_JGE_K, 0, 1, rt_len};                // if lo < rt_len -> ALLOW (+1)
    f[n++] = {BPF_RET_K, 0, 0, SECCOMP_RET_TRAP};          // Guest syscall -> SIGSYS
    f[n++] = {BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW};         // Runtime syscall -> real kernel

    return n;
}

int install_seccomp_filter() {
    static SockFilter prog_insns[512];
    int n = build_seccomp_bpf_program(prog_insns, 512);
    if (n <= 0) return -1;

    SockFprog prog{static_cast<u16>(n), prog_insns};
    // PR_SET_NO_NEW_PRIVS = 38
    i64 r = sc(NR_prctl, 38, 1, 0, 0, 0);
    if (r < 0) return static_cast<int>(r);
    // PR_SET_SECCOMP = 22, SECCOMP_MODE_FILTER = 2
    return static_cast<int>(sc(NR_prctl, 22, 2, reinterpret_cast<u64>(&prog), 0, 0));
}

}  // namespace fiveos
