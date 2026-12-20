#pragma once

#include <cstdint>

namespace opf {

// Inputs for one coherent per-tick VRAM retention budget evaluation.
// Prevents multiple retention features from independently claiming the same spare 2 GiB cushion.
struct VramPolicyInput {
    bool dedicated = false;          // true only for discrete VRAM (GpuMemoryKind::Dedicated)
    bool hasSample = false;          // true when DXGI budget sample is valid and budget > 0
    uint64_t usedMB = 0;             // current DXGI process usage (MiB)
    uint64_t budgetMB = 0;           // current DXGI process budget (MiB)
    uint64_t reserveMB = 1024;       // untouchable OS/driver safety margin (MiB)
    uint64_t hysteresisMB = 512;     // extra margin required to re-enable a dropped feature (MiB)
    bool memReliefShared = false;    // MemoryRelief shared flag
    bool memReliefUpload = false;    // MemoryRelief upload flag

    // Requested feature budgets (0 = feature disabled in INI; >0 = enabled).
    bool wantLoadingShadowPool = false;
    int transientHeapMB = 0;
    bool wantDfAtlasStartPeak = false;
    int gpuPoolKeepMB = 0;
    int gpuSceneFloorMB = 0;
    bool wantLumenBufferKeep = false;
    bool wantUploadPagePreGrow = false;
};

// Previous tick's granted flags (used for hysteresis so features do not flap around thresholds).
struct VramPolicy {
    bool valid = false;
    uint64_t usedMB = 0;
    uint64_t budgetMB = 0;
    uint64_t spareMB = 0;
    uint64_t reserveMB = 1024;
    uint64_t remainingMB = 0;
    uint64_t grantedMB = 0;

    bool loadingShadowPool = false;
    bool transientHeap = false;
    bool dfAtlasStartPeak = false;
    bool gpuPoolKeep = false;
    bool gpuSceneFloor = false;
    bool lumenBufferKeep = false;
    bool uploadPagePreGrow = false;

    uint32_t Mask() const noexcept
    {
        return (loadingShadowPool ? 1u : 0u) |
               (transientHeap ? 2u : 0u) |
               (dfAtlasStartPeak ? 4u : 0u) |
               (gpuPoolKeep ? 8u : 0u) |
               (gpuSceneFloor ? 16u : 0u) |
               (lumenBufferKeep ? 32u : 0u) |
               (uploadPagePreGrow ? 64u : 0u);
    }
};

// Pure deterministic grant computation in strict ROI priority order:
//   LoadingShadowPoolKeep (512 MiB) -> TransientHeapKeepMB (cfg) -> DfAtlasStartPeak (256 MiB)
//   -> GpuPoolKeepMB (cfg) -> GpuSceneKeepFloorMB (cfg) -> LumenBufferKeep (64 MiB)
//   -> UploadPagePreGrow (512 MiB).
// Sum of granted claims is guaranteed <= max(0, spareMB - reserveMB).
VramPolicy ComputeVramPolicy(const VramPolicyInput& in, const VramPolicy& prev) noexcept;

// Logs changes (mode 1) or differences vs legacy per-feature gates (mode 2).
void LogVramPolicyIfChanged(int mode, const VramPolicy& cur, uint32_t legacyMask);

}  // namespace opf
