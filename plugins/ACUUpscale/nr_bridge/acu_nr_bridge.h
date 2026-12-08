#pragma once
/* acu_nr_bridge.dll: the DLSS-NR network of DLSSNR-RDNA3 (linux tree, RDNA3, Vulkan) run on a game's D3D12 queue.
   Built with MinGW g++ (tools/nr/build_nr_bridge.py), loaded by ACUUpscale (MSVC) with LoadLibrary: only C types and
   COM pointers cross this boundary. All functions are called from one thread (the game's render thread). */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ID3D12CommandQueue;
struct ID3D12Resource;

#ifdef ACU_NR_BUILD
#define ACU_NR_API __declspec(dllexport)
#else
#define ACU_NR_API
#endif

enum
{
    ACU_NR_BUILDING = 0, /* the worker thread is creating the Vulkan device and compiling the network */
    ACU_NR_READY = 1,    /* acu_nr_run records the network */
    ACU_NR_FAILED = -1   /* acu_nr_status says why; acu_nr_run never runs */
};

typedef struct AcuNr AcuNr;

typedef struct AcuNrConfig
{
    uint32_t size;          /* sizeof(AcuNrConfig) */
    const wchar_t* root;    /* folder that holds dlssnr-amd/ (dlssnr.bin, shaders/, shaders/temporal/) */
    const wchar_t* logPath; /* appended to; null: no log */
    uint32_t width, height; /* render size; the three textures are this size */
    /* The caller's render-size textures, R8G8B8A8_UNORM / R32_FLOAT / R16G16_FLOAT, any resource flags, in state
       COMMON between uses on the queue, alive until acu_nr_destroy. The bridge AddRefs them and Releases them in
       destroy. No NT handles cross the ABI. */
    struct ID3D12Resource* colour; /* DXGI_FORMAT_R8G8B8A8_UNORM: rewritten in place (copied back after the network) */
    struct ID3D12Resource* depth;  /* DXGI_FORMAT_R32_FLOAT device depth: read */
    struct ID3D12Resource* motion; /* DXGI_FORMAT_R16G16_FLOAT, render pixels from current to previous position: read */
    int32_t reuseEvery; /* 0 or 1: a network job starts as soon as the previous one finishes; N >= 2: at most
       every Nth frame. Frames between apply the newest finished edit, moved by motion. */
    uint32_t networkWidth, networkHeight; /* 0, 0: the bridge picks (see pick_network_size) */
    int32_t network; /* 0 the original (ht) network, 1 the small one (dlssnr-amd/dlssnr-small.bin; missing: original) */
    /* Global priority of the bridge's Vulkan queues. 0: the bridge's default (high), -1: the driver's default, 1 low,
       2 medium, 3 high, 4 realtime. With the game's frame rate capped the driver's default left the network 40-50x
       slower; high keeps it fast there but takes GPU time from a game that already saturates the GPU. The
       NRVK_QUEUE_PRIORITY environment variable overrides it. Absent (older callers' smaller struct): 0. */
    int32_t queuePriority;
    /* The GPU that runs the network, by adapter LUID (DXGI_ADAPTER_DESC1::AdapterLuid, its two fields). Both zero:
       the game's GPU, as before. Another GPU: the bridge copies the network's input and result through host memory
       on every job. Absent (older callers' smaller struct): zero. */
    uint32_t networkLuidLow;
    int32_t networkLuidHigh;
} AcuNrConfig;

typedef struct AcuNrFrame
{
    uint32_t size;               /* sizeof(AcuNrFrame) */
    float motionScaleX;          /* motion texel units -> normalized uv: 1/width for render pixels */
    float motionScaleY;          /* 1/height for render pixels */
    int32_t depthInverted;       /* reversed Z: nearest is the largest value */
    int32_t reset;               /* camera cut: no history this frame */
    float intensity;             /* 0..2, 1 = the network's own strength */
    float jitterX;
    float jitterY; /* render pixels this frame's scene was jittered by: content moved +x right, +y down */
    float reject; /* history rejection tolerance: 0 off, 1 default, larger keeps more of the edit where content changed */
    float temporal; /* edit accumulator history weight: 0 off (previous behaviour), up to 0.9 */
} AcuNrFrame;

/* Returns at once; null only when the arguments are unusable. The device, the textures' import and the network are
   built on a worker thread: poll acu_nr_state. `queue` and the three textures are AddRef'd and held; the bridge
   creates its own shared fence on the queue's device and signals / waits it on that queue only. */
ACU_NR_API AcuNr* acu_nr_create(struct ID3D12CommandQueue* queue, const AcuNrConfig* config);
ACU_NR_API int acu_nr_state(AcuNr* nr);
/* One line for the menu: building (seconds so far), ready (average GPU ms of the network, reuse), or the error. The
   pointer stays valid until the next call into the bridge with this AcuNr. */
ACU_NR_API const char* acu_nr_status(AcuNr* nr);
/* While READY: queue->Signal(ready); the network is submitted on the bridge's Vulkan queue waiting for `ready` and
   signalling `done`; queue->Wait(done). Work the caller executes on `queue` before this call is what the network
   reads; work after it sees the network's result in the colour texture. Returns 1 when the network was submitted,
   0 when nothing was put on the queue (not ready, failed, or this call failed and the state is now FAILED). */
ACU_NR_API int acu_nr_run(AcuNr* nr, const AcuNrFrame* frame);
/* Never blocks on a build in progress (the worker frees everything when it finishes); otherwise waits for the
   bridge's GPU work and frees it. Null is ignored. */
ACU_NR_API void acu_nr_destroy(AcuNr* nr);

typedef AcuNr* (*AcuNrCreateFn)(struct ID3D12CommandQueue*, const AcuNrConfig*);
typedef int (*AcuNrStateFn)(AcuNr*);
typedef const char* (*AcuNrStatusFn)(AcuNr*);
typedef int (*AcuNrRunFn)(AcuNr*, const AcuNrFrame*);
typedef void (*AcuNrDestroyFn)(AcuNr*);

#ifdef __cplusplus
}
#endif
