#pragma once

#include "rt_types.h"

namespace fiveos {

// Three independent Android binder contexts inside the isolated container Arena:
// 0 = /dev/binder, 1 = /dev/hwbinder, 2 = /dev/vndbinder
constexpr u32 kBinderContextCount = 3;
constexpr u32 kMaxBinderProcs     = 256;
constexpr u32 kMaxBinderThreads   = 64;
constexpr u32 kMaxBinderNodes     = 4096;
constexpr u32 kMaxBinderRefs      = 8192;
constexpr u32 kMaxPendingTxns     = 2048;
constexpr u64 kProcBufferSize     = 512ULL * 1024ULL;  // 512 KiB mmap ring per process
constexpr u32 kMaxProps           = 2048;

// Linux Android Binder ioctl codes (64-bit ABI)
constexpr u64 BINDER_WRITE_READ            = 0xc0306201ULL;
constexpr u64 BINDER_SET_IDLE_TIMEOUT      = 0x40086203ULL;
constexpr u64 BINDER_SET_MAX_THREADS       = 0x40046205ULL;
constexpr u64 BINDER_SET_IDLE_PRIORITY     = 0x40046206ULL;
constexpr u64 BINDER_SET_CONTEXT_MGR       = 0x40046207ULL;
constexpr u64 BINDER_THREAD_EXIT           = 0x40046208ULL;
constexpr u64 BINDER_VERSION               = 0xc0046209ULL;
constexpr u64 BINDER_GET_NODE_DEBUG_INFO   = 0xc018620bULL;
constexpr u64 BINDER_SET_CONTEXT_MGR_EXT   = 0x4018620dULL;
constexpr u64 BINDER_ENABLE_ONEWAY_SPAM    = 0x40046210ULL;

// Binder command codes (BC_*)
constexpr u32 BC_TRANSACTION               = 0x40406300U;
constexpr u32 BC_REPLY                     = 0x40406301U;
constexpr u32 BC_FREE_BUFFER               = 0x40086303U;
constexpr u32 BC_INCREFS                   = 0x40046304U;
constexpr u32 BC_ACQUIRE                   = 0x40046305U;
constexpr u32 BC_RELEASE                   = 0x40046306U;
constexpr u32 BC_DECREFS                   = 0x40046307U;
constexpr u32 BC_INCREFS_DONE              = 0x40106308U;
constexpr u32 BC_ACQUIRE_DONE              = 0x40106309U;
constexpr u32 BC_REGISTER_LOOPER           = 0x0000630bU;
constexpr u32 BC_ENTER_LOOPER              = 0x0000630cU;
constexpr u32 BC_EXIT_LOOPER               = 0x0000630dU;
constexpr u32 BC_REQUEST_DEATH_NOTIFICATION = 0x400c630eU;
constexpr u32 BC_CLEAR_DEATH_NOTIFICATION  = 0x400c630fU;
constexpr u32 BC_DEAD_BINDER_DONE          = 0x40086310U;
constexpr u32 BC_TRANSACTION_SG            = 0x40486311U;
constexpr u32 BC_REPLY_SG                  = 0x40486312U;

// Binder return codes (BR_*)
constexpr u32 BR_ERROR                     = 0x80047200U;
constexpr u32 BR_OK                        = 0x00007201U;
constexpr u32 BR_TRANSACTION               = 0x80407202U;
constexpr u32 BR_REPLY                     = 0x80407203U;
constexpr u32 BR_DEAD_REPLY                = 0x00007205U;
constexpr u32 BR_TRANSACTION_COMPLETE      = 0x00007206U;
constexpr u32 BR_INCREFS                   = 0x80107207U;
constexpr u32 BR_ACQUIRE                   = 0x80107208U;
constexpr u32 BR_RELEASE                   = 0x80107209U;
constexpr u32 BR_DECREFS                   = 0x8010720aU;
constexpr u32 BR_NOOP                      = 0x0000720cU;
constexpr u32 BR_SPAWN_LOOPER              = 0x0000720dU;
constexpr u32 BR_DEAD_BINDER               = 0x8008720fU;
constexpr u32 BR_CLEAR_DEATH_NOTIFICATION_DONE = 0x80087210U;
constexpr u32 BR_FAILED_REPLY              = 0x00007211U;
constexpr u32 BR_TRANSACTION_SEC_CTX       = 0x80487202U;

// Binder flat object types
constexpr u32 BINDER_TYPE_BINDER           = 0x73622a85U;  // 'sb*\x85'
constexpr u32 BINDER_TYPE_WEAK_BINDER      = 0x77622a85U;
constexpr u32 BINDER_TYPE_HANDLE           = 0x73682a85U;  // 'sh*\x85'
constexpr u32 BINDER_TYPE_WEAK_HANDLE      = 0x77682a85U;
constexpr u32 BINDER_TYPE_FD               = 0x66642a85U;  // 'fd*\x85'
constexpr u32 BINDER_TYPE_FDA              = 0x66646185U;
constexpr u32 BINDER_TYPE_PTR              = 0x70742a85U;

constexpr u32 TF_ONE_WAY                   = 0x01U;

struct BinderWriteRead {
    u64 write_size;
    u64 write_consumed;
    u64 write_buffer;
    u64 read_size;
    u64 read_consumed;
    u64 read_buffer;
};

struct BinderTransactionData {
    union {
        u32 handle;
        u64 ptr;
    } target;
    u64 cookie;
    u32 code;
    u32 flags;
    i32 sender_pid;
    u32 sender_euid;
    u64 data_size;
    u64 offsets_size;
    u64 data_buffer;
    u64 data_offsets;
};

struct FlatBinderObject {
    u32 type;
    u32 flags;
    u64 handle_or_ptr;
    u64 cookie;
};

struct BinderNode {
    u32 active;
    u32 owner_proc;
    u32 ctx;
    u32 flags;
    u64 ptr;
    u64 cookie;
    i32 strong_refs;
    i32 weak_refs;
};

struct BinderRef {
    u32 active;
    u32 proc_idx;
    u32 handle;
    u32 node_idx;
    i32 strong_refs;
    i32 weak_refs;
    u64 death_cookie;
    u32 death_requested;
};

struct BinderTxnSlot {
    u32 active;
    u32 is_reply;
    u32 is_oneway;
    u32 from_proc;
    u32 from_thread;
    u32 to_proc;
    u32 to_thread;
    u32 code;
    u32 flags;
    i32 sender_pid;
    u32 sender_euid;
    u64 target_ptr;
    u64 cookie;
    u64 data_off;
    u64 data_size;
    u64 offsets_size;
    u32 fd_count;
    u64 fd_msg_id;
    u32 next_slot;
};

struct BinderThreadSlot {
    u32 active;
    u32 tid;
    u32 looper_flags;
    u32 waiting;
    u32 futex_seq;
    u32 pending_head;
    u32 pending_tail;
    u32 reply_expected;
    u32 complete_pending;
    u32 error_code;
};

struct BinderProcSlot {
    u32 active;
    u32 pid;
    u32 ctx;
    u32 max_threads;
    u32 started_threads;
    u32 next_handle;
    u64 user_mmap_base;
    u64 mmap_size;
    u64 alloc_cursor;  // Simple bump+wrap ring offset inside process's 512 KiB buffer
    u32 proc_todo_head;
    u32 proc_todo_tail;
    BinderThreadSlot threads[kMaxBinderThreads];
};

struct PropEntry {
    u32 occupied;
    u32 serial;
    char key[96];
    char value[128];
};

struct SharedArena {
    u32 magic;       // 0x4F4E454F ("ONEO")
    u32 version;     // 1
    u32 global_lock; // Futex-backed spin+sleep mutex (cached RAM only!)
    u32 init_pid;
    u64 next_fd_msg_id;
    u32 ctx_mgr_node[kBinderContextCount];
    u32 ctx_mgr_proc[kBinderContextCount];
    u32 prop_lock;
    u32 prop_count;
    u32 prop_serial;
    BinderProcSlot procs[kMaxBinderProcs];
    BinderNode nodes[kMaxBinderNodes];
    BinderRef refs[kMaxBinderRefs];
    BinderTxnSlot txns[kMaxPendingTxns];
    PropEntry props[kMaxProps];
    // Per-process 512 KiB transaction buffers immediately follow this header in the Arena file.
};

constexpr u32 kArenaMagic = 0x4F4E454FU;

// Arena lifecycle & Binder syscall hooks
bool arena_init_or_attach(const char* arena_file, bool create_new);
SharedArena* arena_get();
bool binder_is_virtual_fd(int fd);
int binder_open_virtual(const char* guest_path);
bool binder_close_virtual(int fd);
i64 binder_handle_mmap(u64 addr, u64 len, u64 prot, u64 flags, int fd, u64 off, bool& handled);
i64 binder_handle_ioctl(int fd, u64 cmd, u64 arg, bool& handled);

// Isolated container property service
bool props_set(const char* key, const char* value);
bool props_get(const char* key, char* out, size_t out_cap);
u32 props_load_build_prop_file(const char* host_path);
u32 props_count();

// Self-test benchmark (measures direct vs binder RTT inside cached Arena)
struct ArenaBenchResult {
    u64 binder_rtt_ns_64b;
    u64 prop_lookup_ns;
    bool passed;
};
ArenaBenchResult binder_arena_selftest();

}  // namespace fiveos
