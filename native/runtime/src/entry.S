// ARM64 assembly entrypoints for libfiveos_rt.so (freestanding static executable).
// Compiled with -mgeneral-regs-only in C++ so rt_entry_trampoline never needs
// to spill/reload 512 bytes of NEON/FP state on the 2 ns fast path!

.text

// Kernel ELF entry: sp points directly to [argc, argv..., NULL, envp..., NULL, auxv...]
.global _start
.type _start, %function
_start:
    mov x0, sp
    // Ensure 16-byte stack alignment before calling C++ rt_main(u64* sp)
    and sp, x0, #~15
    bl rt_main
    // rt_main never returns; trap safely if it ever did
    mov x8, #94        // NR_exit_group
    mov x0, #127
    svc #0
    b .

// i64 raw_syscall6(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5)
// Executes svc #0 from within [kRtTextBase, kRtTextEnd) so our seccomp-bpf
// filter allows runtime-originated syscalls straight through to Linux.
.global raw_syscall6
.type raw_syscall6, %function
raw_syscall6:
    mov x8, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x3, x4
    mov x4, x5
    mov x5, x6
    svc #0
    ret

// Fast-path entry jumped to from patched Bionic libc.so.stubs / linker64.stubs.
// Contract on entry:
//   x0..x5 = syscall arguments
//   x8     = ARM64 syscall number
//   x30    = return address right after the patched instruction in Bionic
// Preserves all callee-saved registers (x19..x29) and caller-saved scratch registers
// that Bionic syscall stubs might expect intact (x9..x18).
.global rt_entry_trampoline
.type rt_entry_trampoline, %function
rt_entry_trampoline:
    sub sp, sp, #192
    stp x29, x30, [sp, #0]
    mov x29, sp
    // Save caller-saved scratch registers (x6, x7, x9..x18) + args block
    stp x6,  x7,  [sp, #16]
    stp x9,  x10, [sp, #32]
    stp x11, x12, [sp, #48]
    stp x13, x14, [sp, #64]
    stp x15, x16, [sp, #80]
    stp x17, x18, [sp, #96]
    // Build regs[9] array at [sp + 112]: [x0, x1, x2, x3, x4, x5, x6, x7, x8]
    stp x0,  x1,  [sp, #112]
    stp x2,  x3,  [sp, #128]
    stp x4,  x5,  [sp, #144]
    stp x6,  x7,  [sp, #160]
    str x8,       [sp, #176]

    add x0, sp, #112
    bl rt_dispatch_syscall

    // Result is in x0; restore caller-expected registers
    ldp x1,  x2,  [sp, #120]
    ldp x3,  x4,  [sp, #136]
    ldr x5,       [sp, #152]
    ldp x6,  x7,  [sp, #16]
    ldr x8,       [sp, #176]
    ldp x9,  x10, [sp, #32]
    ldp x11, x12, [sp, #48]
    ldp x13, x14, [sp, #64]
    ldp x15, x16, [sp, #80]
    ldp x17, x18, [sp, #96]
    ldp x29, x30, [sp, #0]
    add sp, sp, #192
    ret

// void rt_jump(u64 new_sp, u64 entry_pc)
// Transfers execution directly to guest linker64 / ELF entry with clean registers.
.global rt_jump
.type rt_jump, %function
rt_jump:
    mov sp, x0
    mov x16, x1
    mov x0,  #0
    mov x1,  #0
    mov x2,  #0
    mov x3,  #0
    mov x4,  #0
    mov x5,  #0
    mov x6,  #0
    mov x7,  #0
    mov x8,  #0
    mov x9,  #0
    mov x10, #0
    mov x11, #0
    mov x12, #0
    mov x13, #0
    mov x14, #0
    mov x15, #0
    mov x17, #0
    mov x18, #0
    mov x29, #0
    mov x30, #0
    br x16

// Signal restorer for rt_sigaction(SIGSYS, ...)
.global rt_sigreturn_trampoline
.type rt_sigreturn_trampoline, %function
rt_sigreturn_trampoline:
    mov x8, #139       // NR_rt_sigreturn
    svc #0
    b .
