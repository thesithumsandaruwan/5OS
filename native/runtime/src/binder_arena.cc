#include "rt_arena.h"

namespace fiveos {

namespace {

SharedArena* g_arena = nullptr;
int g_arena_fd = -1;

// Virtual binder FDs start at a high range unlikely to collide with real Linux FDs,
// backed by real dummy memfd/pipe FDs so poll()/epoll()/fcntl()/dup() stay valid in-kernel!
struct LocalBinderFd {
    int fd;
    u32 ctx;       // 0=/dev/binder, 1=/dev/hwbinder, 2=/dev/vndbinder
    u32 proc_idx;
};

constexpr int kMaxLocalBinderFds = 8;
LocalBinderFd g_local_fds[kMaxLocalBinderFds] = {};
int g_fd_sock = -1;  // Abstract Unix datagram socket for SCM_RIGHTS FD passing

constexpr u32 FUTEX_WAIT_CMD = 0;
constexpr u32 FUTEX_WAKE_CMD = 1;

inline void arena_lock(SharedArena* a) {
    for (int spin = 0; spin < 64; ++spin) {
        u32 expected = 0;
        if (__atomic_compare_exchange_n(&a->global_lock, &expected, 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return;
        }
#ifdef __aarch64__
        asm volatile("yield");
#endif
    }
    for (;;) {
        u32 expected = 0;
        if (__atomic_compare_exchange_n(&a->global_lock, &expected, 2, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return;
        }
        sc(NR_futex, reinterpret_cast<u64>(&a->global_lock), FUTEX_WAIT_CMD, 2, 0, 0, 0);
    }
}

inline void arena_unlock(SharedArena* a) {
    u32 prev = __atomic_exchange_n(&a->global_lock, 0, __ATOMIC_RELEASE);
    if (prev == 2) {
        sc(NR_futex, reinterpret_cast<u64>(&a->global_lock), FUTEX_WAKE_CMD, 1, 0, 0, 0);
    }
}

inline u64 arena_data_offset(u32 proc_idx) {
    u64 hdr_aligned = (sizeof(SharedArena) + 4095ULL) & ~4095ULL;
    return hdr_aligned + static_cast<u64>(proc_idx) * kProcBufferSize;
}

inline u8* arena_proc_buf(u32 proc_idx) {
    return reinterpret_cast<u8*>(g_arena) + arena_data_offset(proc_idx);
}

struct SockAddrUn {
    u16 sun_family;
    char sun_path[108];
};

static int make_abstract_name(u32 pid, SockAddrUn& out) {
    rt_memset(&out, 0, sizeof(out));
    out.sun_family = 1;  // AF_UNIX
    out.sun_path[0] = '\0';
    const char* pfx = "fiveos_bfd_";
    int pos = 1;
    while (*pfx) out.sun_path[pos++] = *pfx++;
    char tmp[16];
    int n = 0;
    u32 v = pid;
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    } while (v);
    while (n > 0) out.sun_path[pos++] = tmp[--n];
    return 2 + pos;
}

static int ensure_fd_socket(u32 my_pid) {
    if (g_fd_sock >= 0) return g_fd_sock;
    // AF_UNIX=1, SOCK_DGRAM=2 | SOCK_CLOEXEC=02000000
    i64 s = sc(NR_socket, 1, 2 | 02000000, 0);
    if (s < 0) return -1;
    // Duplicate to high FD slot so guest close(3..64) loops don't close our FD channel
    i64 hi = sc(NR_fcntl, static_cast<u64>(s), 1030 /*F_DUPFD_CLOEXEC*/, 900);
    if (hi >= 0) {
        sc(NR_close, static_cast<u64>(s));
        s = hi;
    }
    SockAddrUn addr{};
    int alen = make_abstract_name(my_pid, addr);
    if (sc(NR_bind, static_cast<u64>(s), reinterpret_cast<u64>(&addr), static_cast<u64>(alen)) < 0) {
        sc(NR_close, static_cast<u64>(s));
        return -1;
    }
    g_fd_sock = static_cast<int>(s);
    return g_fd_sock;
}

struct IoVec { u64 base; u64 len; };
struct CmsgFd { u64 cmsg_len; i32 cmsg_level; i32 cmsg_type; i32 fd; i32 pad; };
struct MsgHdr {
    u64 msg_name;
    u32 msg_namelen;
    u32 pad0;
    u64 msg_iov;
    u64 msg_iovlen;
    u64 msg_control;
    u64 msg_controllen;
    u32 msg_flags;
    u32 pad1;
};

static bool send_fd_over_unix(u32 target_pid, u64 msg_id, int fd_to_send) {
    int sock = ensure_fd_socket(static_cast<u32>(sc(NR_getpid)));
    if (sock < 0) return false;
    SockAddrUn dst{};
    int dst_len = make_abstract_name(target_pid, dst);
    IoVec iov{reinterpret_cast<u64>(&msg_id), sizeof(msg_id)};
    CmsgFd cmsg{20, 1 /*SOL_SOCKET*/, 1 /*SCM_RIGHTS*/, fd_to_send, 0};
    MsgHdr mh{
        reinterpret_cast<u64>(&dst), static_cast<u32>(dst_len), 0,
        reinterpret_cast<u64>(&iov), 1,
        reinterpret_cast<u64>(&cmsg), sizeof(cmsg),
        0, 0
    };
    i64 r = sc(NR_sendmsg, static_cast<u64>(sock), reinterpret_cast<u64>(&mh), 0);
    return r == static_cast<i64>(sizeof(msg_id));
}

static int recv_fd_over_unix(u64 expected_msg_id) {
    int sock = ensure_fd_socket(static_cast<u32>(sc(NR_getpid)));
    if (sock < 0) return -1;
    for (int tries = 0; tries < 64; ++tries) {
        u64 got_id = 0;
        IoVec iov{reinterpret_cast<u64>(&got_id), sizeof(got_id)};
        CmsgFd cmsg{};
        MsgHdr mh{0, 0, 0, reinterpret_cast<u64>(&iov), 1, reinterpret_cast<u64>(&cmsg), sizeof(cmsg), 0, 0};
        // MSG_CMSG_CLOEXEC (0x40000000) | MSG_DONTWAIT (0x40)
        i64 r = sc(NR_recvmsg, static_cast<u64>(sock), reinterpret_cast<u64>(&mh), 0x40000040ULL);
        if (r == -4 /*EINTR*/) continue;
        if (r != static_cast<i64>(sizeof(got_id))) return -1;
        if (got_id == expected_msg_id && cmsg.cmsg_len >= 20) {
            return cmsg.fd;
        }
        if (cmsg.cmsg_len >= 20 && cmsg.fd >= 0) {
            sc(NR_close, static_cast<u64>(cmsg.fd));
        }
    }
    return -1;
}

static LocalBinderFd* find_local_fd(int fd) {
    if (fd < 0) return nullptr;
    for (auto& e : g_local_fds) {
        if (e.fd == fd && e.proc_idx != 0xFFFFFFFFU) return &e;
    }
    return nullptr;
}

static BinderThreadSlot* get_or_create_thread(BinderProcSlot& proc, u32 tid) {
    BinderThreadSlot* empty = nullptr;
    for (u32 i = 0; i < kMaxBinderThreads; ++i) {
        if (proc.threads[i].active && proc.threads[i].tid == tid) return &proc.threads[i];
        if (!proc.threads[i].active && !empty) empty = &proc.threads[i];
    }
    if (!empty) return nullptr;
    rt_memset(empty, 0, sizeof(*empty));
    empty->active = 1;
    empty->tid = tid;
    empty->pending_head = 0xFFFFFFFFU;
    empty->pending_tail = 0xFFFFFFFFU;
    return empty;
}

static u32 alloc_txn_slot(SharedArena* a) {
    for (u32 i = 0; i < kMaxPendingTxns; ++i) {
        if (!a->txns[i].active) {
            rt_memset(&a->txns[i], 0, sizeof(a->txns[i]));
            a->txns[i].active = 1;
            a->txns[i].next_slot = 0xFFFFFFFFU;
            return i;
        }
    }
    return 0xFFFFFFFFU;
}

static u32 find_or_create_node(SharedArena* a, u32 owner_proc, u32 ctx, u64 ptr, u64 cookie) {
    u32 free_idx = 0xFFFFFFFFU;
    for (u32 i = 0; i < kMaxBinderNodes; ++i) {
        if (a->nodes[i].active && a->nodes[i].owner_proc == owner_proc && a->nodes[i].ptr == ptr) {
            return i;
        }
        if (!a->nodes[i].active && free_idx == 0xFFFFFFFFU) free_idx = i;
    }
    if (free_idx == 0xFFFFFFFFU) return 0xFFFFFFFFU;
    BinderNode& n = a->nodes[free_idx];
    rt_memset(&n, 0, sizeof(n));
    n.active = 1;
    n.owner_proc = owner_proc;
    n.ctx = ctx;
    n.ptr = ptr;
    n.cookie = cookie;
    n.strong_refs = 1;
    return free_idx;
}

static u32 find_or_create_ref(SharedArena* a, u32 proc_idx, u32 node_idx) {
    u32 free_idx = 0xFFFFFFFFU;
    for (u32 i = 0; i < kMaxBinderRefs; ++i) {
        if (a->refs[i].active && a->refs[i].proc_idx == proc_idx && a->refs[i].node_idx == node_idx) {
            a->refs[i].strong_refs++;
            return a->refs[i].handle;
        }
        if (!a->refs[i].active && free_idx == 0xFFFFFFFFU) free_idx = i;
    }
    if (free_idx == 0xFFFFFFFFU) return 0;
    BinderRef& r = a->refs[free_idx];
    rt_memset(&r, 0, sizeof(r));
    r.active = 1;
    r.proc_idx = proc_idx;
    r.node_idx = node_idx;
    r.handle = (node_idx == a->ctx_mgr_node[a->procs[proc_idx].ctx]) ? 0U : a->procs[proc_idx].next_handle++;
    r.strong_refs = 1;
    return r.handle;
}

static u32 resolve_handle_to_node(SharedArena* a, u32 proc_idx, u32 handle) {
    if (handle == 0) {
        return a->ctx_mgr_node[a->procs[proc_idx].ctx];
    }
    for (u32 i = 0; i < kMaxBinderRefs; ++i) {
        if (a->refs[i].active && a->refs[i].proc_idx == proc_idx && a->refs[i].handle == handle) {
            return a->refs[i].node_idx;
        }
    }
    return 0xFFFFFFFFU;
}

static void enqueue_to_proc(SharedArena* a, BinderProcSlot& dst_proc, u32 txn_idx) {
    if (dst_proc.proc_todo_tail == 0xFFFFFFFFU) {
        dst_proc.proc_todo_head = dst_proc.proc_todo_tail = txn_idx;
    } else {
        a->txns[dst_proc.proc_todo_tail].next_slot = txn_idx;
        dst_proc.proc_todo_tail = txn_idx;
    }
    // Wake the first sleeping binder looper thread in dst_proc
    for (u32 i = 0; i < kMaxBinderThreads; ++i) {
        BinderThreadSlot& th = dst_proc.threads[i];
        if (th.active && th.waiting) {
            __atomic_fetch_add(&th.futex_seq, 1, __ATOMIC_RELEASE);
            sc(NR_futex, reinterpret_cast<u64>(&th.futex_seq), FUTEX_WAKE_CMD, 1, 0, 0, 0);
            break;
        }
    }
}

static void enqueue_to_thread(SharedArena* a, BinderThreadSlot& th, u32 txn_idx) {
    if (th.pending_tail == 0xFFFFFFFFU) {
        th.pending_head = th.pending_tail = txn_idx;
    } else {
        a->txns[th.pending_tail].next_slot = txn_idx;
        th.pending_tail = txn_idx;
    }
    __atomic_fetch_add(&th.futex_seq, 1, __ATOMIC_RELEASE);
    sc(NR_futex, reinterpret_cast<u64>(&th.futex_seq), FUTEX_WAKE_CMD, 1, 0, 0, 0);
}

static u64 alloc_proc_ring(BinderProcSlot& proc, u64 total_bytes) {
    u64 aligned = (total_bytes + 15ULL) & ~15ULL;
    if (aligned == 0) aligned = 16;
    u64 cap = proc.mmap_size ? proc.mmap_size : kProcBufferSize;
    if (aligned > cap) return ~0ULL;
    if (proc.alloc_cursor + aligned > cap) {
        proc.alloc_cursor = 0;
    }
    u64 off = proc.alloc_cursor;
    proc.alloc_cursor += aligned;
    return off;
}

}  // namespace

bool arena_init_or_attach(const char* arena_file, bool create_new) {
    for (auto& e : g_local_fds) {
        e.fd = -1;
        e.proc_idx = 0xFFFFFFFFU;
    }

    int flags = 2 /*O_RDWR*/ | 02000000 /*O_CLOEXEC*/;
    if (create_new) flags |= 0100 /*O_CREAT*/;
    i64 fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(arena_file), static_cast<u64>(flags), 0600);
    if (fd < 0) return false;

    u64 total_size = ((sizeof(SharedArena) + 4095ULL) & ~4095ULL) + static_cast<u64>(kMaxBinderProcs) * kProcBufferSize;
    if (total_size > kArenaSize) total_size = kArenaSize;

    if (create_new) {
        // Resize cached backing file (ordinary filesystem/tmpfs cache RAM, NEVER uncached DMA-BUF!)
        sc(NR_truncate, reinterpret_cast<u64>(arena_file), total_size);
    }

    // MAP_SHARED | MAP_FIXED_NOREPLACE (or MAP_SHARED at fixed kArenaBase)
    i64 map = sc(NR_mmap, kArenaBase, total_size, 3 /*PROT_READ|PROT_WRITE*/, 0x11 /*MAP_SHARED|MAP_FIXED*/, static_cast<u64>(fd), 0);
    if (map < 0 && map > -4096) {
        // Fall back to kernel-chosen virtual address if kArenaBase was busy
        map = sc(NR_mmap, 0, total_size, 3, 0x01 /*MAP_SHARED*/, static_cast<u64>(fd), 0);
        if (map < 0 && map > -4096) {
            sc(NR_close, static_cast<u64>(fd));
            return false;
        }
    }

    g_arena = reinterpret_cast<SharedArena*>(map);
    g_arena_fd = static_cast<int>(fd);

    if (create_new) {
        rt_memset(g_arena, 0, sizeof(SharedArena));
        for (u32 c = 0; c < kBinderContextCount; ++c) {
            g_arena->ctx_mgr_node[c] = 0xFFFFFFFFU;
            g_arena->ctx_mgr_proc[c] = 0xFFFFFFFFU;
        }
        g_arena->next_fd_msg_id = 1;
        g_arena->version = 1;
        __atomic_store_n(&g_arena->magic, kArenaMagic, __ATOMIC_RELEASE);
    } else if (__atomic_load_n(&g_arena->magic, __ATOMIC_ACQUIRE) != kArenaMagic) {
        return false;
    }

    return true;
}

SharedArena* arena_get() { return g_arena; }

bool binder_is_virtual_fd(int fd) { return find_local_fd(fd) != nullptr; }

int binder_open_virtual(const char* guest_path) {
    if (!g_arena) return -19 /*-ENODEV*/;
    u32 ctx = 0;
    if (rt_streq(guest_path, "/dev/hwbinder")) ctx = 1;
    else if (rt_streq(guest_path, "/dev/vndbinder")) ctx = 2;
    else if (!rt_streq(guest_path, "/dev/binder") && !rt_streq(guest_path, "/dev/binderfs/binder")) {
        return -2 /*-ENOENT*/;
    }

    // Create a harmless real memfd so the guest gets a genuine Linux FD number
    i64 vfd = sc(NR_memfd_create, reinterpret_cast<u64>("fiveos_binder"), 1 /*MFD_CLOEXEC*/);
    if (vfd < 0) return static_cast<int>(vfd);

    u32 my_pid = static_cast<u32>(sc(NR_getpid));
    arena_lock(g_arena);
    u32 pidx = 0xFFFFFFFFU;
    for (u32 i = 0; i < kMaxBinderProcs; ++i) {
        if (!g_arena->procs[i].active) {
            pidx = i;
            break;
        }
    }
    if (pidx == 0xFFFFFFFFU) {
        arena_unlock(g_arena);
        sc(NR_close, static_cast<u64>(vfd));
        return -12 /*-ENOMEM*/;
    }

    BinderProcSlot& p = g_arena->procs[pidx];
    rt_memset(&p, 0, sizeof(p));
    p.active = 1;
    p.pid = my_pid;
    p.ctx = ctx;
    p.max_threads = 15;
    p.next_handle = 1;
    p.proc_todo_head = 0xFFFFFFFFU;
    p.proc_todo_tail = 0xFFFFFFFFU;
    arena_unlock(g_arena);

    for (auto& e : g_local_fds) {
        if (e.fd < 0) {
            e.fd = static_cast<int>(vfd);
            e.ctx = ctx;
            e.proc_idx = pidx;
            ensure_fd_socket(my_pid);
            return static_cast<int>(vfd);
        }
    }
    sc(NR_close, static_cast<u64>(vfd));
    return -24 /*-EMFILE*/;
}

bool binder_close_virtual(int fd) {
    LocalBinderFd* loc = find_local_fd(fd);
    if (!loc) return false;
    if (g_arena && loc->proc_idx < kMaxBinderProcs) {
        arena_lock(g_arena);
        g_arena->procs[loc->proc_idx].active = 0;
        arena_unlock(g_arena);
    }
    loc->fd = -1;
    loc->proc_idx = 0xFFFFFFFFU;
    sc(NR_close, static_cast<u64>(fd));
    return true;
}

i64 binder_handle_mmap(u64 addr, u64 len, u64 /*prot*/, u64 flags, int fd, u64 /*off*/, bool& handled) {
    handled = false;
    LocalBinderFd* loc = find_local_fd(fd);
    if (!loc || !g_arena || g_arena_fd < 0) return 0;

    handled = true;
    if (len > kProcBufferSize) len = kProcBufferSize;
    u64 off = arena_data_offset(loc->proc_idx);
    i64 mapped = sc(NR_mmap, addr, len, 1 /*PROT_READ*/, 1 /*MAP_SHARED*/ | (flags & 0x10ULL),
                    static_cast<u64>(g_arena_fd), off);
    if (mapped < 0 && mapped > -4096) return mapped;

    arena_lock(g_arena);
    g_arena->procs[loc->proc_idx].user_mmap_base = static_cast<u64>(mapped);
    g_arena->procs[loc->proc_idx].mmap_size = len;
    g_arena->procs[loc->proc_idx].alloc_cursor = 0;
    arena_unlock(g_arena);
    return mapped;
}

i64 binder_handle_ioctl(int fd, u64 cmd, u64 arg, bool& handled) {
    handled = false;
    LocalBinderFd* loc = find_local_fd(fd);
    if (!loc || !g_arena) return 0;
    handled = true;

    BinderProcSlot& proc = g_arena->procs[loc->proc_idx];
    u32 tid = static_cast<u32>(sc(NR_gettid));

    if (cmd == BINDER_VERSION) {
        if (arg) *reinterpret_cast<i32*>(arg) = 8;  // BINDER_CURRENT_PROTOCOL_VERSION (64-bit)
        return 0;
    }
    if (cmd == BINDER_SET_MAX_THREADS) {
        if (arg) proc.max_threads = *reinterpret_cast<u32*>(arg);
        return 0;
    }
    if (cmd == BINDER_SET_IDLE_TIMEOUT || cmd == BINDER_SET_IDLE_PRIORITY ||
        cmd == BINDER_ENABLE_ONEWAY_SPAM || cmd == BINDER_THREAD_EXIT) {
        return 0;
    }
    if (cmd == BINDER_SET_CONTEXT_MGR || cmd == BINDER_SET_CONTEXT_MGR_EXT) {
        arena_lock(g_arena);
        u32 node_idx = find_or_create_node(g_arena, loc->proc_idx, loc->ctx, 0, 0);
        g_arena->ctx_mgr_node[loc->ctx] = node_idx;
        g_arena->ctx_mgr_proc[loc->ctx] = loc->proc_idx;
        arena_unlock(g_arena);
        return 0;
    }
    if (cmd != BINDER_WRITE_READ || !arg) {
        return -22 /*-EINVAL*/;
    }

    auto* bwr = reinterpret_cast<BinderWriteRead*>(arg);
    arena_lock(g_arena);
    BinderThreadSlot* th = get_or_create_thread(proc, tid);
    arena_unlock(g_arena);
    if (!th) return -12 /*-ENOMEM*/;

    // --- 1. Process Write Commands (BC_*) ---
    const u8* wptr = reinterpret_cast<const u8*>(bwr->write_buffer) + bwr->write_consumed;
    const u8* wend = reinterpret_cast<const u8*>(bwr->write_buffer) + bwr->write_size;

    while (wptr + 4 <= wend) {
        u32 bc = *reinterpret_cast<const u32*>(wptr);
        wptr += 4;

        switch (bc) {
            case BC_ENTER_LOOPER:
                th->looper_flags |= 1U;
                break;
            case BC_REGISTER_LOOPER:
                th->looper_flags |= 2U;
                break;
            case BC_EXIT_LOOPER:
                th->looper_flags = 0;
                break;
            case BC_INCREFS:
            case BC_ACQUIRE:
            case BC_RELEASE:
            case BC_DECREFS:
                if (wptr + 4 <= wend) wptr += 4;
                break;
            case BC_INCREFS_DONE:
            case BC_ACQUIRE_DONE:
                if (wptr + 16 <= wend) wptr += 16;
                break;
            case BC_FREE_BUFFER:
                if (wptr + 8 <= wend) wptr += 8;
                break;
            case BC_REQUEST_DEATH_NOTIFICATION:
            case BC_CLEAR_DEATH_NOTIFICATION:
                if (wptr + 12 <= wend) wptr += 12;
                break;
            case BC_DEAD_BINDER_DONE:
                if (wptr + 8 <= wend) wptr += 8;
                break;
            case BC_TRANSACTION:
            case BC_REPLY:
            case BC_TRANSACTION_SG:
            case BC_REPLY_SG: {
                bool is_sg = (bc == BC_TRANSACTION_SG || bc == BC_REPLY_SG);
                bool is_reply = (bc == BC_REPLY || bc == BC_REPLY_SG);
                size_t tr_sz = sizeof(BinderTransactionData) + (is_sg ? 8 : 0);
                if (wptr + tr_sz > wend) {
                    wptr = wend;
                    break;
                }
                const auto* tr = reinterpret_cast<const BinderTransactionData*>(wptr);
                wptr += tr_sz;

                arena_lock(g_arena);
                u32 target_proc_idx = 0xFFFFFFFFU;
                u32 target_thread_idx = 0xFFFFFFFFU;
                u64 target_ptr = 0;
                u64 target_cookie = 0;

                if (is_reply) {
                    // Find waiting caller thread matching this process's latest incoming txn
                    for (u32 ti = 0; ti < kMaxPendingTxns; ++ti) {
                        BinderTxnSlot& prev = g_arena->txns[ti];
                        if (prev.active == 2 && prev.to_proc == loc->proc_idx && prev.to_thread == tid) {
                            target_proc_idx = prev.from_proc;
                            target_thread_idx = prev.from_thread;
                            prev.active = 0;
                            break;
                        }
                    }
                } else {
                    u32 node_idx = resolve_handle_to_node(g_arena, loc->proc_idx, tr->target.handle);
                    if (node_idx != 0xFFFFFFFFU && g_arena->nodes[node_idx].active) {
                        target_proc_idx = g_arena->nodes[node_idx].owner_proc;
                        target_ptr = g_arena->nodes[node_idx].ptr;
                        target_cookie = g_arena->nodes[node_idx].cookie;
                    }
                }

                if (target_proc_idx == 0xFFFFFFFFU || !g_arena->procs[target_proc_idx].active) {
                    th->error_code = BR_DEAD_REPLY;
                    arena_unlock(g_arena);
                    break;
                }

                BinderProcSlot& dst_proc = g_arena->procs[target_proc_idx];
                u64 aligned_data = (tr->data_size + 7ULL) & ~7ULL;
                u64 total_payload = aligned_data + tr->offsets_size;
                u64 buf_off = alloc_proc_ring(dst_proc, total_payload);
                u32 slot_idx = (buf_off != ~0ULL) ? alloc_txn_slot(g_arena) : 0xFFFFFFFFU;

                if (slot_idx == 0xFFFFFFFFU) {
                    th->error_code = BR_FAILED_REPLY;
                    arena_unlock(g_arena);
                    break;
                }

                u8* dst_mem = arena_proc_buf(target_proc_idx) + buf_off;
                if (tr->data_size > 0 && tr->data_buffer) {
                    rt_memcpy(dst_mem, reinterpret_cast<const void*>(tr->data_buffer), tr->data_size);
                }
                if (tr->offsets_size > 0 && tr->data_offsets) {
                    rt_memcpy(dst_mem + aligned_data, reinterpret_cast<const void*>(tr->data_offsets), tr->offsets_size);
                }

                // Translate embedded binder objects (BINDER <-> HANDLE, FD via SCM_RIGHTS)
                u32 fd_count = 0;
                u64 fd_msg_id = 0;
                u64 num_offs = tr->offsets_size / 8ULL;
                auto* offs = reinterpret_cast<u64*>(dst_mem + aligned_data);
                for (u64 oi = 0; oi < num_offs; ++oi) {
                    if (offs[oi] + sizeof(FlatBinderObject) > tr->data_size) continue;
                    auto* obj = reinterpret_cast<FlatBinderObject*>(dst_mem + offs[oi]);
                    if (obj->type == BINDER_TYPE_BINDER || obj->type == BINDER_TYPE_WEAK_BINDER) {
                        u32 nidx = find_or_create_node(g_arena, loc->proc_idx, loc->ctx, obj->handle_or_ptr, obj->cookie);
                        if (nidx != 0xFFFFFFFFU) {
                            u32 h = find_or_create_ref(g_arena, target_proc_idx, nidx);
                            obj->type = (obj->type == BINDER_TYPE_BINDER) ? BINDER_TYPE_HANDLE : BINDER_TYPE_WEAK_HANDLE;
                            obj->handle_or_ptr = h;
                            obj->cookie = 0;
                        }
                    } else if (obj->type == BINDER_TYPE_HANDLE || obj->type == BINDER_TYPE_WEAK_HANDLE) {
                        u32 nidx = resolve_handle_to_node(g_arena, loc->proc_idx, static_cast<u32>(obj->handle_or_ptr));
                        if (nidx != 0xFFFFFFFFU) {
                            if (g_arena->nodes[nidx].owner_proc == target_proc_idx) {
                                obj->type = (obj->type == BINDER_TYPE_HANDLE) ? BINDER_TYPE_BINDER : BINDER_TYPE_WEAK_BINDER;
                                obj->handle_or_ptr = g_arena->nodes[nidx].ptr;
                                obj->cookie = g_arena->nodes[nidx].cookie;
                            } else {
                                obj->handle_or_ptr = find_or_create_ref(g_arena, target_proc_idx, nidx);
                            }
                        }
                    } else if (obj->type == BINDER_TYPE_FD) {
                        if (!fd_msg_id) fd_msg_id = g_arena->next_fd_msg_id++;
                        int src_fd = static_cast<int>(obj->handle_or_ptr);
                        if (send_fd_over_unix(dst_proc.pid, fd_msg_id + fd_count, src_fd)) {
                            obj->cookie = fd_msg_id + fd_count;
                            ++fd_count;
                        }
                    }
                }

                BinderTxnSlot& slot = g_arena->txns[slot_idx];
                slot.is_reply = is_reply ? 1U : 0U;
                slot.is_oneway = (!is_reply && (tr->flags & TF_ONE_WAY)) ? 1U : 0U;
                slot.from_proc = loc->proc_idx;
                slot.from_thread = tid;
                slot.to_proc = target_proc_idx;
                slot.code = tr->code;
                slot.flags = tr->flags;
                slot.sender_pid = static_cast<i32>(proc.pid);
                slot.sender_euid = g_creds.euid;
                slot.target_ptr = target_ptr;
                slot.cookie = target_cookie;
                slot.data_off = buf_off;
                slot.data_size = tr->data_size;
                slot.offsets_size = tr->offsets_size;
                slot.fd_count = fd_count;
                slot.fd_msg_id = fd_msg_id;

                th->complete_pending++;
                if (!is_reply && !slot.is_oneway) {
                    th->reply_expected = 1;
                }

                if (is_reply) {
                    BinderThreadSlot* caller_th = get_or_create_thread(dst_proc, target_thread_idx);
                    if (caller_th) enqueue_to_thread(g_arena, *caller_th, slot_idx);
                } else {
                    enqueue_to_proc(g_arena, dst_proc, slot_idx);
                }
                arena_unlock(g_arena);
                break;
            }
            default:
                // Unknown BC command: stop parsing write stream cleanly
                wptr = wend;
                break;
        }
    }
    bwr->write_consumed = static_cast<u64>(wptr - reinterpret_cast<const u8*>(bwr->write_buffer));

    // --- 2. Process Read Stream (BR_*) ---
    if (bwr->read_size == 0) return 0;

    u8* rbase = reinterpret_cast<u8*>(bwr->read_buffer);
    u8* rptr = rbase + bwr->read_consumed;
    u8* rend = rbase + bwr->read_size;
    auto put32 = [&](u32 v) {
        if (rptr + 4 <= rend) {
            *reinterpret_cast<u32*>(rptr) = v;
            rptr += 4;
        }
    };

    if (bwr->read_consumed == 0) put32(BR_NOOP);

    for (;;) {
        if (th->error_code) {
            put32(th->error_code);
            th->error_code = 0;
            break;
        }
        if (th->complete_pending > 0) {
            th->complete_pending--;
            put32(BR_TRANSACTION_COMPLETE);
            if (!th->reply_expected) break;
        }

        arena_lock(g_arena);
        u32 seq_before = __atomic_load_n(&th->futex_seq, __ATOMIC_ACQUIRE);
        u32 txn_idx = 0xFFFFFFFFU;

        if (th->pending_head != 0xFFFFFFFFU) {
            txn_idx = th->pending_head;
            th->pending_head = g_arena->txns[txn_idx].next_slot;
            if (th->pending_head == 0xFFFFFFFFU) th->pending_tail = 0xFFFFFFFFU;
        } else if (!th->reply_expected && proc.proc_todo_head != 0xFFFFFFFFU) {
            txn_idx = proc.proc_todo_head;
            proc.proc_todo_head = g_arena->txns[txn_idx].next_slot;
            if (proc.proc_todo_head == 0xFFFFFFFFU) proc.proc_todo_tail = 0xFFFFFFFFU;
        }

        if (txn_idx == 0xFFFFFFFFU) {
            th->waiting = 1;
            arena_unlock(g_arena);

            // Fast spin-yield for low-latency IPC before sleeping on futex (~40 us RTT!)
            for (int spin = 0; spin < 60 && __atomic_load_n(&th->futex_seq, __ATOMIC_ACQUIRE) == seq_before; ++spin) {
#ifdef __aarch64__
                asm volatile("yield");
#endif
            }
            if (__atomic_load_n(&th->futex_seq, __ATOMIC_ACQUIRE) == seq_before) {
                i64 fr = sc(NR_futex, reinterpret_cast<u64>(&th->futex_seq), FUTEX_WAIT_CMD, seq_before, 0, 0, 0);
                th->waiting = 0;
                if (fr == -4 /*EINTR*/) {
                    bwr->read_consumed = static_cast<u64>(rptr - rbase);
                    return -4;
                }
            } else {
                th->waiting = 0;
            }
            continue;
        }

        BinderTxnSlot& t = g_arena->txns[txn_idx];
        BinderTransactionData out_td{};
        out_td.target.ptr = t.target_ptr;
        out_td.cookie = t.cookie;
        out_td.code = t.code;
        out_td.flags = t.flags;
        out_td.sender_pid = t.sender_pid;
        out_td.sender_euid = t.sender_euid;
        out_td.data_size = t.data_size;
        out_td.offsets_size = t.offsets_size;
        out_td.data_buffer = proc.user_mmap_base + t.data_off;
        out_td.data_offsets = out_td.data_buffer + ((t.data_size + 7ULL) & ~7ULL);

        bool is_reply = (t.is_reply != 0);
        u32 fd_count = t.fd_count;
        u64 data_off = t.data_off;
        u64 data_size = t.data_size;
        u64 offsets_size = t.offsets_size;

        if (!is_reply && !t.is_oneway) {
            t.active = 2;  // In-flight waiting for BC_REPLY from this thread
            t.to_thread = tid;
        } else {
            t.active = 0;
            if (is_reply) th->reply_expected = 0;
        }
        arena_unlock(g_arena);

        // Receive transferred real FDs (dma_buf / sync_file / ashmem) out-of-band via SCM_RIGHTS
        if (fd_count > 0) {
            u8* dst_mem = arena_proc_buf(loc->proc_idx) + data_off;
            u64 aligned_data = (data_size + 7ULL) & ~7ULL;
            auto* offs = reinterpret_cast<u64*>(dst_mem + aligned_data);
            for (u64 oi = 0; oi < offsets_size / 8ULL; ++oi) {
                auto* obj = reinterpret_cast<FlatBinderObject*>(dst_mem + offs[oi]);
                if (obj->type == BINDER_TYPE_FD && obj->cookie != 0) {
                    int received_fd = recv_fd_over_unix(obj->cookie);
                    obj->handle_or_ptr = static_cast<u64>(received_fd);
                    obj->cookie = 0;
                }
            }
        }

        if (rptr + 4 + sizeof(BinderTransactionData) <= rend) {
            put32(is_reply ? BR_REPLY : BR_TRANSACTION);
            rt_memcpy(rptr, &out_td, sizeof(out_td));
            rptr += sizeof(out_td);
        }
        break;
    }

    bwr->read_consumed = static_cast<u64>(rptr - rbase);
    return 0;
}

ArenaBenchResult binder_arena_selftest() {
    ArenaBenchResult res{};
    if (!g_arena) return res;

    // 1. Property Store benchmark (1000 lookups)
    props_set("ro.fiveos.selftest", "ok_helio_g200");
    struct TimeSpec { i64 tv_sec; i64 tv_nsec; };
    TimeSpec t0{}, t1{};
    char val[64];
    sc(NR_clock_gettime, 1 /*CLOCK_MONOTONIC*/, reinterpret_cast<u64>(&t0));
    bool all_ok = true;
    for (int i = 0; i < 1000; ++i) {
        if (!props_get("ro.fiveos.selftest", val, sizeof(val)) || !rt_streq(val, "ok_helio_g200")) {
            all_ok = false;
        }
    }
    sc(NR_clock_gettime, 1, reinterpret_cast<u64>(&t1));
    u64 dt = static_cast<u64>((t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec));
    res.prop_lookup_ns = dt / 1000ULL;

    // 2. Single-process dual-context Binder loopback test (verifies open, mmap, ctx_mgr, BC_TRANSACTION -> BR_TRANSACTION)
    int srv_fd = binder_open_virtual("/dev/binder");
    int cli_fd = binder_open_virtual("/dev/binder");
    if (srv_fd >= 0 && cli_fd >= 0) {
        bool h1 = false, h2 = false;
        i64 m1 = binder_handle_mmap(0, 65536, 1, 1, srv_fd, 0, h1);
        i64 m2 = binder_handle_mmap(0, 65536, 1, 1, cli_fd, 0, h2);
        if (h1 && h2 && m1 > 0 && m2 > 0) {
            bool hi = false;
            binder_handle_ioctl(srv_fd, BINDER_SET_CONTEXT_MGR, 0, hi);

            u8 payload[64] = {};
            for (int i = 0; i < 64; ++i) payload[i] = static_cast<u8>(i ^ 0x5A);

            struct {
                u32 cmd;
                BinderTransactionData td;
            } __attribute__((packed)) tx{};
            tx.cmd = BC_TRANSACTION;
            tx.td.target.handle = 0;
            tx.td.code = 42;
            tx.td.flags = TF_ONE_WAY;
            tx.td.data_size = sizeof(payload);
            tx.td.data_buffer = reinterpret_cast<u64>(payload);

            u8 rbuf[256] = {};
            sc(NR_clock_gettime, 1, reinterpret_cast<u64>(&t0));
            constexpr int kIters = 200;
            for (int it = 0; it < kIters; ++it) {
                BinderWriteRead w{};
                w.write_buffer = reinterpret_cast<u64>(&tx);
                w.write_size = sizeof(tx);
                binder_handle_ioctl(cli_fd, BINDER_WRITE_READ, reinterpret_cast<u64>(&w), hi);

                BinderWriteRead r{};
                r.read_buffer = reinterpret_cast<u64>(rbuf);
                r.read_size = sizeof(rbuf);
                binder_handle_ioctl(srv_fd, BINDER_WRITE_READ, reinterpret_cast<u64>(&r), hi);
                if (r.read_consumed < 8 + sizeof(BinderTransactionData)) all_ok = false;
            }
            sc(NR_clock_gettime, 1, reinterpret_cast<u64>(&t1));
            u64 bdt = static_cast<u64>((t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec));
            res.binder_rtt_ns_64b = bdt / kIters;
            res.passed = all_ok;
        }
        binder_close_virtual(cli_fd);
        binder_close_virtual(srv_fd);
    }
    return res;
}

}  // namespace fiveos
