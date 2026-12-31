#include "rt_arena.h"

namespace fiveos {

namespace {

inline void prop_lock(SharedArena* a) {
    u32 expected = 0;
    while (!__atomic_compare_exchange_n(&a->prop_lock, &expected, 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        expected = 0;
#ifdef __aarch64__
        asm volatile("yield");
#endif
    }
}

inline void prop_unlock(SharedArena* a) {
    __atomic_store_n(&a->prop_lock, 0, __ATOMIC_RELEASE);
}

inline u32 hash_str(const char* s) {
    u32 h = 2166136261U;
    while (*s) {
        h ^= static_cast<u8>(*s++);
        h *= 16777619U;
    }
    return h;
}

}  // namespace

bool props_set(const char* key, const char* value) {
    SharedArena* a = arena_get();
    if (!a || !key || !value) return false;
    u64 klen = rt_strlen(key);
    u64 vlen = rt_strlen(value);
    if (klen == 0 || klen >= sizeof(PropEntry::key) || vlen >= sizeof(PropEntry::value)) {
        return false;
    }

    prop_lock(a);
    u32 slot = hash_str(key) % kMaxProps;
    for (u32 probe = 0; probe < kMaxProps; ++probe) {
        u32 idx = (slot + probe) % kMaxProps;
        PropEntry& e = a->props[idx];
        if (!e.occupied) {
            rt_memcpy(e.key, key, klen + 1);
            rt_memcpy(e.value, value, vlen + 1);
            e.serial = ++a->prop_serial;
            e.occupied = 1;
            ++a->prop_count;
            prop_unlock(a);
            return true;
        }
        if (rt_streq(e.key, key)) {
            rt_memcpy(e.value, value, vlen + 1);
            e.serial = ++a->prop_serial;
            prop_unlock(a);
            return true;
        }
    }
    prop_unlock(a);
    return false;
}

bool props_get(const char* key, char* out, size_t out_cap) {
    SharedArena* a = arena_get();
    if (!a || !key || !out || out_cap == 0) return false;

    u32 slot = hash_str(key) % kMaxProps;
    for (u32 probe = 0; probe < kMaxProps; ++probe) {
        u32 idx = (slot + probe) % kMaxProps;
        const PropEntry& e = a->props[idx];
        if (!e.occupied) return false;
        if (rt_streq(e.key, key)) {
            u64 vlen = rt_strlen(e.value);
            if (vlen + 1 > out_cap) vlen = out_cap - 1;
            rt_memcpy(out, e.value, vlen);
            out[vlen] = '\0';
            return true;
        }
    }
    return false;
}

u32 props_load_build_prop_file(const char* host_path) {
    i64 fd = sc(NR_openat, static_cast<u64>(-100LL), reinterpret_cast<u64>(host_path), 0 /*O_RDONLY*/, 0);
    if (fd < 0) return 0;

    static char buf[4096];
    char line[256];
    u32 line_len = 0;
    u32 loaded = 0;

    auto flush_line = [&]() {
        if (line_len == 0) return;
        line[line_len] = '\0';
        // Strip leading spaces & comments
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0' || *p == '#') {
            line_len = 0;
            return;
        }
        char* eq = p;
        while (*eq && *eq != '=') ++eq;
        if (*eq == '=') {
            *eq = '\0';
            char* val = eq + 1;
            // Strip trailing CR
            u64 vl = rt_strlen(val);
            while (vl > 0 && (val[vl - 1] == '\r' || val[vl - 1] == ' ')) {
                val[--vl] = '\0';
            }
            if (props_set(p, val)) ++loaded;
        }
        line_len = 0;
    };

    for (;;) {
        i64 n = sc(NR_read, static_cast<u64>(fd), reinterpret_cast<u64>(buf), sizeof(buf));
        if (n <= 0) break;
        for (i64 i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\n') {
                flush_line();
            } else if (line_len + 1 < sizeof(line)) {
                line[line_len++] = c;
            }
        }
    }
    flush_line();
    sc(NR_close, static_cast<u64>(fd));
    return loaded;
}

u32 props_count() {
    SharedArena* a = arena_get();
    return a ? a->prop_count : 0;
}

}  // namespace fiveos
