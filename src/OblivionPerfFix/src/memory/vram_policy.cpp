// VramPolicyAuto ([Fixes] VramPolicyAuto=0): single coherent per-tick DXGI VRAM budget snapshot.
//
// Previously, LoadingShadowPoolKeep, DfAtlasStartPeak, GpuSceneKeepFloorMB, TransientHeapKeepMB,
// GpuPoolKeepMB, and UploadPagePreGrow each independently compared against the same spare headroom
// (allowing up to ~2.0-2.5 GiB of simultaneous claims against one 2.1 GiB cushion on 8 GB GPUs),
// while LumenBufferKeep had no VRAM check at all.
//
// Mode 0 (default): off, preserves exact legacy per-feature checks.
// Mode 1: enforces the single priority-ordered snapshot (sum of claims <= spare - reserve).
// Mode 2: shadow mode — computes and logs differences without changing any feature grants.
#include "common.h"
#include "vram_policy.h"

#include <atomic>

namespace opf {
namespace {

constexpr uint64_t kShadowPoolClaimMB = 512;
constexpr uint64_t kDfAtlasClaimMB = 256;
constexpr uint64_t kLumenBufferClaimMB = 64;
constexpr uint64_t kUploadPageClaimMB = 512;

uint32_t g_lastLoggedMask = 0xFFFFFFFFu;
uint32_t g_lastShadowMask = 0xFFFFFFFFu;

bool TryGrant(bool wanted, bool wasGranted, uint64_t claimMB, uint64_t hysteresisMB, uint64_t* remainingMB, uint64_t* grantedMB) noexcept
{
    if (!wanted || claimMB == 0) return false;
    const uint64_t need = wasGranted ? claimMB : (claimMB + hysteresisMB);
    if (*remainingMB < need) return false;
    *remainingMB -= claimMB;
    *grantedMB += claimMB;
    return true;
}

}  // namespace

VramPolicy ComputeVramPolicy(const VramPolicyInput& in, const VramPolicy& prev) noexcept
{
    VramPolicy out{};
    out.usedMB = in.usedMB;
    out.budgetMB = in.budgetMB;
    out.reserveMB = in.reserveMB;
    out.spareMB = (in.hasSample && in.budgetMB > in.usedMB) ? (in.budgetMB - in.usedMB) : 0;
    out.valid = in.dedicated && in.hasSample && in.budgetMB > 0;
    if (!out.valid || in.memReliefShared || in.memReliefUpload) return out;
    if (out.spareMB <= in.reserveMB) return out;

    uint64_t rem = out.spareMB - in.reserveMB;
    uint64_t granted = 0;

    out.loadingShadowPool = TryGrant(in.wantLoadingShadowPool, prev.loadingShadowPool,
                                     kShadowPoolClaimMB, in.hysteresisMB, &rem, &granted);
    out.transientHeap = TryGrant(in.transientHeapMB > 0, prev.transientHeap,
                                 static_cast<uint64_t>(in.transientHeapMB), in.hysteresisMB, &rem, &granted);
    out.dfAtlasStartPeak = TryGrant(in.wantDfAtlasStartPeak, prev.dfAtlasStartPeak,
                                    kDfAtlasClaimMB, in.hysteresisMB, &rem, &granted);
    out.gpuPoolKeep = TryGrant(in.gpuPoolKeepMB > 0, prev.gpuPoolKeep,
                               static_cast<uint64_t>(in.gpuPoolKeepMB), in.hysteresisMB, &rem, &granted);
    out.gpuSceneFloor = TryGrant(in.gpuSceneFloorMB > 0, prev.gpuSceneFloor,
                                 static_cast<uint64_t>(in.gpuSceneFloorMB), in.hysteresisMB, &rem, &granted);
    out.lumenBufferKeep = TryGrant(in.wantLumenBufferKeep, prev.lumenBufferKeep,
                                   kLumenBufferClaimMB, in.hysteresisMB, &rem, &granted);
    out.uploadPagePreGrow = TryGrant(in.wantUploadPagePreGrow, prev.uploadPagePreGrow,
                                     kUploadPageClaimMB, in.hysteresisMB, &rem, &granted);

    out.remainingMB = rem;
    out.grantedMB = granted;
    return out;
}

void LogVramPolicyIfChanged(int mode, const VramPolicy& cur, uint32_t legacyMask)
{
    const uint32_t m = cur.Mask();
    if (mode == 1 && m != g_lastLoggedMask) {
        g_lastLoggedMask = m;
        Log("[vrampolicy] enforce: spare=%llu MiB, reserve=%llu MiB, granted=%llu MiB, left=%llu MiB, "
            "grants[sh=%d th=%d df=%d gp=%d gs=%d lb=%d up=%d] (mask=0x%X)",
            static_cast<unsigned long long>(cur.spareMB), static_cast<unsigned long long>(cur.reserveMB),
            static_cast<unsigned long long>(cur.grantedMB), static_cast<unsigned long long>(cur.remainingMB),
            int(cur.loadingShadowPool), int(cur.transientHeap), int(cur.dfAtlasStartPeak), int(cur.gpuPoolKeep),
            int(cur.gpuSceneFloor), int(cur.lumenBufferKeep), int(cur.uploadPagePreGrow), m);
    } else if (mode == 2 && (m != g_lastLoggedMask || legacyMask != g_lastShadowMask)) {
        g_lastLoggedMask = m;
        g_lastShadowMask = legacyMask;
        Log("[vrampolicy] shadow: spare=%llu MiB, granted=%llu MiB, left=%llu MiB, "
            "policy=0x%X vs legacy=0x%X [sh=%d th=%d df=%d gp=%d gs=%d lb=%d up=%d]",
            static_cast<unsigned long long>(cur.spareMB), static_cast<unsigned long long>(cur.grantedMB),
            static_cast<unsigned long long>(cur.remainingMB), m, legacyMask,
            int(cur.loadingShadowPool), int(cur.transientHeap), int(cur.dfAtlasStartPeak), int(cur.gpuPoolKeep),
            int(cur.gpuSceneFloor), int(cur.lumenBufferKeep), int(cur.uploadPagePreGrow));
    }
}

}  // namespace opf
