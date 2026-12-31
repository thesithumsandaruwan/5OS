#pragma once

#include "rt_types.h"

namespace fiveos {

constexpr u32 kMaxVirtualMounts = 256;
constexpr u32 kMountPoolBytes   = 32768;

struct VirtualMount {
    u32 target_off;
    u32 target_len;
    u32 source_off;
    u32 source_len;
    u32 flags;  // bit 0 = passthrough to real host filesystem
};

struct VirtualMountNs {
    u32 count;
    u32 pool_used;
    char pivot_root[256];
    u32 pivot_len;
    VirtualMount mounts[kMaxVirtualMounts];
    char pool[kMountPoolBytes];
};

constexpr u32 kMntFlagPassthrough = 1U;

// Initialize virtual mount namespace (sets up Treble sp-hal GPU passthrough if enabled)
void vfs_init(const char* root_dir, bool passthrough_host_gpu);

// Translate a guest path to a real host filesystem path.
// Returns 0 on success, negative errno on failure. Sets is_virtual_dev=true for
// synthetic /dev/binder, /dev/hwbinder, /dev/vndbinder, /dev/__properties__, etc.
int vfs_translate_path(const char* guest_path, char* host_out, size_t host_cap, bool* is_virtual_dev = nullptr);

// Reverse-translate a real host path back into guest root coordinates (for getcwd / readlink)
size_t vfs_reverse_translate(const char* host_path, char* guest_out, size_t guest_cap);

// Mount / unmount / pivot_root operations in userspace
int vfs_add_mount(const char* guest_target, const char* source, u32 flags = 0);
int vfs_remove_mount(const char* guest_target);
int vfs_pivot_root(const char* new_root);

// Persist/restore virtual mount table across execve
bool vfs_save_for_exec(u32 pid);
void vfs_load_after_exec(u32 pid);

// Seccomp filter installation
int install_seccomp_filter();
void install_sigsys_handler();

}  // namespace fiveos
