#pragma once

#include <stdint.h>

namespace fiveos::bridge {

constexpr uint32_t kProtoMagic = 0x4F534252U;  // "OSBR"
constexpr uint32_t kMaxLayers  = 16;

enum MsgType : uint32_t {
    MSG_HELLO          = 1,
    MSG_ALLOC_BUFFER   = 2,  // Guest -> Host: request AHardwareBuffer (returns handle via AHardwareBuffer_sendHandleToUnixSocket)
    MSG_FREE_BUFFER    = 3,  // Guest -> Host: release buffer id
    MSG_PRESENT_FRAME  = 4,  // Guest -> Host: submit up to kMaxLayers + optional acquire fence FDs
    MSG_VSYNC_TICK     = 5,  // Host -> Guest: Choreographer VSYNC timestamp (ns) + refresh Hz
    MSG_FRAME_DONE     = 6,  // Host -> Guest: ASurfaceTransaction onComplete callback (seq)
    MSG_INPUT_EVENT    = 7,  // Host -> Guest: Touch / Key / Mouse / Hinge event
    MSG_CONFIG_DISPLAY = 8,  // Host -> Guest: Active render W/H/DPI/Hz (supports Mali-G57 adaptive scaling!)
};

struct LayerDesc {
    uint64_t buffer_id;      // 0 if solid-color layer (flags & 1)
    int32_t  src_left;
    int32_t  src_top;
    int32_t  src_right;
    int32_t  src_bottom;
    int32_t  dst_left;
    int32_t  dst_top;
    int32_t  dst_right;
    int32_t  dst_bottom;
    float    alpha;
    float    hdr_ratio;      // >= 1.0f for Android 14+ extended range brightness
    uint32_t color_argb;     // Used if flags & 1
    uint32_t transform;      // HAL_TRANSFORM_*
    uint32_t flags;          // bit 0 = solid color, bit 1 = opaque
    int32_t  fence_fd_index; // -1 if no acquire fence
};

struct AllocReq {
    uint32_t width;
    uint32_t height;
    uint32_t format;   // AHardwareBuffer_Format (1 = R8G8B8A8_UNORM, 2 = R8G8B8X8_UNORM)
    uint64_t usage;    // AHARDWAREBUFFER_USAGE_*
};

struct AllocResp {
    uint64_t buffer_id;
    uint32_t stride;
    int32_t  status;
};

struct PresentReq {
    uint64_t seq;
    uint32_t layer_count;
    uint32_t reserved;
    LayerDesc layers[kMaxLayers];
};

struct DisplayConfigMsg {
    uint32_t render_width;
    uint32_t render_height;
    uint32_t panel_width;
    uint32_t panel_height;
    uint32_t dpi;
    uint32_t refresh_hz;
    uint32_t gpu_tier;  // 1=Treble sp-hal, 2=PanVK/Turnip, 3=SHM Worker
};

struct InputEventMsg {
    uint32_t kind;     // 0=touch, 1=key, 2=hinge
    uint32_t action;   // AMOTION_EVENT_ACTION_* or AKEY_EVENT_ACTION_*
    int32_t  pointer_id;
    float    x;        // Normalized [0..1] across active display
    float    y;
    int32_t  keycode;
    int64_t  event_time_ns;
};

struct MsgHeader {
    uint32_t magic;
    uint32_t type;
    uint32_t payload_bytes;
    uint32_t reserved;
};

// MediaTek-safe seqlock metadata block (no ARM64 ldxr/swp/ldadd on uncached memory!)
struct MtkSafeFrameStats {
    volatile uint32_t seq;
    volatile uint32_t frames_presented;
    volatile uint32_t current_fps_x10;
    volatile uint32_t avg_present_us;
    volatile uint32_t active_layers;
    volatile uint32_t render_width;
    volatile uint32_t render_height;
    volatile uint32_t panel_hz;
};

}  // namespace fiveos::bridge
