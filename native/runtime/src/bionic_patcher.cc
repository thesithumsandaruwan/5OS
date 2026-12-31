#include "rt_patcher.h"

namespace fiveos {

bool is_intercepted_syscall(u32 nr) {
    switch (nr) {
#define X(n) case n: return true;
        FIVEOS_INTERCEPTED_SYSCALLS(X)
#undef X
        default: return false;
    }
}

namespace {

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

constexpr u32 kInsnSvc0 = 0xd4000001U;  // svc #0

// Matches ARM64 `movz x8, #imm16` (opcode: 0xd2800008 | (imm16 << 5))
inline bool decode_movz_x8(u32 insn, u32& out_nr) {
    if ((insn & 0xffe0001fU) == 0xd2800008U) {
        out_nr = (insn >> 5) & 0xffffU;
        return true;
    }
    // Also match 32-bit `movz w8, #imm16` (0x52800008 | (imm16 << 5))
    if ((insn & 0xffe0001fU) == 0x52800008U) {
        out_nr = (insn >> 5) & 0xffffU;
        return true;
    }
    return false;
}

// Encodes ARM64 `bl #offset` (26-bit signed imm * 4, ±128 MiB reach)
inline bool encode_bl(i64 byte_offset, u32& out_insn) {
    if ((byte_offset & 3) != 0) return false;
    i64 imm26 = byte_offset >> 2;
    if (imm26 < -(1LL << 25) || imm26 >= (1LL << 25)) return false;
    out_insn = 0x94000000U | (static_cast<u32>(imm26) & 0x03ffffffU);
    return true;
}

static bool write_all(int fd, const void* buf, u64 len) {
    const auto* p = reinterpret_cast<const u8*>(buf);
    u64 done = 0;
    while (done < len) {
        i64 r = sc(NR_write, static_cast<u64>(fd), reinterpret_cast<u64>(p + done), len - done);
        if (r <= 0) return false;
        done += static_cast<u64>(r);
    }
    return true;
}

}  // namespace

PatchStats patch_bionic_elf_syscalls(
    const char* input_elf_path,
    const char* output_elf_path,
    const char* output_stubs_path,
    u64 rt_entry_addr) {
    PatchStats st{};

    i64 in_fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(input_elf_path), 0 /*O_RDONLY*/, 0);
    if (in_fd < 0) {
        rt_memcpy(st.error, "failed to open input ELF", 25);
        return st;
    }

    i64 fsize = sc(NR_lseek, static_cast<u64>(in_fd), 0, 2 /*SEEK_END*/);
    if (fsize <= static_cast<i64>(sizeof(Elf64Ehdr)) || fsize > (64LL << 20)) {
        sc(NR_close, static_cast<u64>(in_fd));
        rt_memcpy(st.error, "invalid ELF file size", 22);
        return st;
    }

    i64 buf_addr = sc(NR_mmap, 0, static_cast<u64>(fsize), 3 /*RW*/, 0x22 /*MAP_PRIVATE|MAP_ANON*/, static_cast<u64>(-1LL), 0);
    if (buf_addr < 0 && buf_addr > -4096) {
        sc(NR_close, static_cast<u64>(in_fd));
        rt_memcpy(st.error, "mmap failed", 12);
        return st;
    }

    auto* elf = reinterpret_cast<u8*>(buf_addr);
    u64 read_done = 0;
    while (read_done < static_cast<u64>(fsize)) {
        i64 r = sc(NR_pread64, static_cast<u64>(in_fd), reinterpret_cast<u64>(elf + read_done),
                   static_cast<u64>(fsize) - read_done, read_done);
        if (r <= 0) break;
        read_done += static_cast<u64>(r);
    }
    sc(NR_close, static_cast<u64>(in_fd));

    const auto* eh = reinterpret_cast<const Elf64Ehdr*>(elf);
    if (*reinterpret_cast<const u32*>(eh->e_ident) != 0x464c457fU || eh->e_machine != 183 /*EM_AARCH64*/) {
        sc(NR_munmap, static_cast<u64>(buf_addr), static_cast<u64>(fsize));
        rt_memcpy(st.error, "not an ARM64 ELF64 binary", 26);
        return st;
    }

    // Compute total virtual address span [lo, hi) so we know the exact offset
    // where elf_loader maps `<elf>.stubs` right after the ELF image!
    u64 lo = ~0ULL;
    u64 hi = 0;
    const auto* phs = reinterpret_cast<const Elf64Phdr*>(elf + eh->e_phoff);
    for (u16 i = 0; i < eh->e_phnum; ++i) {
        if (phs[i].p_type == 1 /*PT_LOAD*/) {
            if (phs[i].p_vaddr < lo) lo = phs[i].p_vaddr;
            if (phs[i].p_vaddr + phs[i].p_memsz > hi) hi = phs[i].p_vaddr + phs[i].p_memsz;
        }
    }
    lo &= ~4095ULL;
    hi = (hi + 4095ULL) & ~4095ULL;

    // Companion `.stubs` page layout:
    //   [0..7]   : u64 rt_entry_addr (runtime verification header)
    //   [8..15]  : shared fast trampoline:
    //                ldr x16, [pc, #-8]   ; loads rt_entry_addr from offset 0!
    //                br  x16              ; jumps straight to rt_entry_trampoline (x30 holds return PC!)
    // Because EVERY patched `svc #0` uses `bl <stubs_base + 8>`, ALL patched syscalls
    // share ONE 16-byte trampoline (only 16 bytes of i-cache!) with zero bloat!
    u8 stubs_page[4096];
    rt_memset(stubs_page, 0, sizeof(stubs_page));
    *reinterpret_cast<u64*>(stubs_page + 0) = rt_entry_addr;
    // ldr x16, #-8  -> 0x58ffffd0 (PC-relative literal load at -8 bytes -> offset 0)
    *reinterpret_cast<u32*>(stubs_page + 8)  = 0x58ffffd0U;
    // br x16        -> 0xd61f0200
    *reinterpret_cast<u32*>(stubs_page + 12) = 0xd61f0200U;

    const u64 trampoline_va = hi + 8ULL;

    // Scan every executable PT_LOAD segment for Bionic syscall wrappers:
    //   movz x8, #NR  (within 1..4 instructions before svc #0)
    //   svc #0
    for (u16 i = 0; i < eh->e_phnum; ++i) {
        if (phs[i].p_type != 1 /*PT_LOAD*/ || (phs[i].p_flags & 1 /*PF_X*/) == 0) continue;
        u64 seg_off = phs[i].p_offset;
        u64 seg_end = seg_off + phs[i].p_filesz;
        if (seg_end > static_cast<u64>(fsize)) continue;

        for (u64 off = seg_off; off + 4 <= seg_end; off += 4) {
            u32 insn = *reinterpret_cast<const u32*>(elf + off);
            if (insn != kInsnSvc0) continue;
            st.total_svc_found++;

            // Look back up to 4 instructions for `movz x8, #NR`
            u32 nr = 0;
            bool found_nr = false;
            for (u64 back = 4; back <= 16 && off >= seg_off + back; back += 4) {
                u32 prev = *reinterpret_cast<const u32*>(elf + off - back);
                if (decode_movz_x8(prev, nr)) {
                    found_nr = true;
                    break;
                }
            }

            if (found_nr && is_intercepted_syscall(nr)) {
                u64 insn_va = phs[i].p_vaddr + (off - seg_off);
                i64 delta = static_cast<i64>(trampoline_va) - static_cast<i64>(insn_va);
                u32 bl_insn = 0;
                if (encode_bl(delta, bl_insn)) {
                    // Only safe when x30 is preserved by caller or Bionic leaf stub!
                    // Note: Standard Bionic syscall wrappers are leaf functions whose
                    // return address is in x30; so we ONLY rewrite `svc #0` if the wrapper
                    // doesn't clobber x30? Wait: `bl` overwrites x30!
                    // Instead, check if we have a dedicated tail-return stub vs bl:
                    // Look at the instruction AFTER `svc #0`: in Bionic syscall stubs,
                    // `svc #0` is followed by `cmn x0, #4095; b.hi __set_errno; ret`,
                    // which REQUIRES original x30 intact for `ret`!
                    //
                    // GENIUS FIX: Emit a per-site 12-byte stub in `.stubs` that uses `b stub`
                    // (which NEVER touches x30!), loads the return address `insn_va + 4` into
                    // x17, saves x30, calls rt_entry_trampoline, restores x30, and branches back
                    // to `insn_va + 4`! That preserves x30 100% intact for leaf Bionic stubs!
                    u64 stub_off = 16ULL + static_cast<u64>(st.intercepted_patched) * 16ULL;
                    if (stub_off + 16ULL <= sizeof(stubs_page)) {
                        // Branch from `svc #0` -> per-site stub using `b` (does NOT touch x30!)
                        i64 b_delta = static_cast<i64>(hi + stub_off) - static_cast<i64>(insn_va);
                        i64 b_imm26 = b_delta >> 2;
                        if (b_imm26 >= -(1LL << 25) && b_imm26 < (1LL << 25)) {
                            u32 b_insn = 0x14000000U | (static_cast<u32>(b_imm26) & 0x03ffffffU);
                            *reinterpret_cast<u32*>(elf + off) = b_insn;

                            // Per-site 16-byte stub at `hi + stub_off`:
                            //   +0:  stp x16, x30, [sp, #-16]!   ; 0xa9bf7bf0 (save original leaf x30!)
                            //   +4:  bl  <trampoline at offset 8> ; jumps to rt_entry_trampoline!
                            //   +8:  ldp x16, x30, [sp], #16     ; 0xa8c17bf0 (restore original leaf x30!)
                            //   +12: b   <insn_va + 4>           ; return right after patched svc #0!
                            auto* sp = reinterpret_cast<u32*>(stubs_page + stub_off);
                            sp[0] = 0xa9bf7bf0U;
                            i64 to_tramp = 8LL - static_cast<i64>(stub_off + 4ULL);
                            encode_bl(to_tramp, sp[1]);
                            sp[2] = 0xa8c17bf0U;
                            i64 back_delta = static_cast<i64>(insn_va + 4ULL) - static_cast<i64>(hi + stub_off + 12ULL);
                            sp[3] = 0x14000000U | (static_cast<u32>(back_delta >> 2) & 0x03ffffffU);

                            st.intercepted_patched++;
                            continue;
                        }
                    }
                }
            }
            st.passthrough_kept++;
        }
    }

    // Write patched ELF + companion `.stubs` page
    i64 out_fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(output_elf_path),
                    01101 /*O_WRONLY|O_CREAT|O_TRUNC*/, 0644);
    if (out_fd < 0 || !write_all(static_cast<int>(out_fd), elf, static_cast<u64>(fsize))) {
        if (out_fd >= 0) sc(NR_close, static_cast<u64>(out_fd));
        sc(NR_munmap, static_cast<u64>(buf_addr), static_cast<u64>(fsize));
        rt_memcpy(st.error, "failed to write patched ELF", 28);
        return st;
    }
    sc(NR_close, static_cast<u64>(out_fd));

    u32 stubs_size = 16U + st.intercepted_patched * 16U;
    u32 stubs_aligned = (stubs_size + 4095U) & ~4095U;
    if (stubs_aligned > sizeof(stubs_page)) stubs_aligned = sizeof(stubs_page);

    i64 sfd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(output_stubs_path),
                 01101, 0644);
    if (sfd < 0 || !write_all(static_cast<int>(sfd), stubs_page, stubs_aligned)) {
        if (sfd >= 0) sc(NR_close, static_cast<u64>(sfd));
        sc(NR_munmap, static_cast<u64>(buf_addr), static_cast<u64>(fsize));
        rt_memcpy(st.error, "failed to write .stubs page", 28);
        return st;
    }
    sc(NR_close, static_cast<u64>(sfd));
    sc(NR_munmap, static_cast<u64>(buf_addr), static_cast<u64>(fsize));

    st.stub_bytes_written = stubs_aligned;
    st.ok = true;
    return st;
}

}  // namespace fiveos
