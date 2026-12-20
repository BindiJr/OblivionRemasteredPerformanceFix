#pragma once
// Self-test for VramPolicyAuto (memory/vram_policy.h / .cpp): verifies single coherent budget
// allocation across 6/8/12/16 GB tiers, no double-counting, hysteresis, and fail-closed rules.
#include "../src/memory/vram_policy.h"

namespace vrampolicy {

inline void Run()
{
    opf::VramPolicyInput base{};
    base.dedicated = true;
    base.hasSample = true;
    base.reserveMB = 1024;
    base.hysteresisMB = 512;
    base.wantLoadingShadowPool = true;
    base.transientHeapMB = 512;
    base.wantDfAtlasStartPeak = true;
    base.gpuPoolKeepMB = 512;
    base.gpuSceneFloorMB = 64;
    base.wantLumenBufferKeep = true;
    base.wantUploadPagePreGrow = true;

    const opf::VramPolicy empty{};

    // Fail-closed: non-dedicated GPU, missing sample, or MemoryRelief grants nothing.
    {
        auto in = base;
        in.budgetMB = 12000;
        in.usedMB = 4000;
        in.dedicated = false;
        Check(opf::ComputeVramPolicy(in, empty).Mask() == 0, "VramPolicy: non-dedicated GPU grants nothing");
        in.dedicated = true;
        in.hasSample = false;
        Check(opf::ComputeVramPolicy(in, empty).Mask() == 0, "VramPolicy: missing DXGI sample grants nothing");
        in.hasSample = true;
        in.memReliefUpload = true;
        Check(opf::ComputeVramPolicy(in, empty).Mask() == 0, "VramPolicy: MemoryRelief upload grants nothing");
        in.memReliefUpload = false;
        in.memReliefShared = true;
        Check(opf::ComputeVramPolicy(in, empty).Mask() == 0, "VramPolicy: MemoryRelief shared grants nothing");
    }

    // Matrix: 6/8/12/16 GB budgets across tight-to-spacious spare levels.
    // Total granted claims must NEVER exceed max(0, spare - reserve).
    bool invariantOk = true;
    const uint64_t budgets[] = {6144, 8192, 12288, 16384};
    const uint64_t spares[] = {500, 1500, 2100, 4000, 7000};
    for (uint64_t b : budgets) {
        for (uint64_t s : spares) {
            if (s > b) continue;
            auto in = base;
            in.budgetMB = b;
            in.usedMB = b - s;
            const auto p = opf::ComputeVramPolicy(in, empty);
            const uint64_t cap = s > in.reserveMB ? s - in.reserveMB : 0;
            if (p.grantedMB > cap || p.grantedMB + p.remainingMB != (p.Mask() ? cap : p.remainingMB))
                invariantOk = false;
        }
    }
    Check(invariantOk, "VramPolicy: granted claims never exceed spare - reserve across 6/8/12/16 GB matrix");

    // Anti-double-counting check: at 2100 MiB spare (1076 MiB allocatable after 1024 MiB reserve),
    // legacy code would grant ALL features (~2432 MiB!). VramPolicy grants only LoadingShadowPool (512 MiB).
    {
        auto in = base;
        in.budgetMB = 8192;
        in.usedMB = 8192 - 2100;
        const auto p = opf::ComputeVramPolicy(in, empty);
        Check(p.loadingShadowPool && !p.transientHeap && !p.dfAtlasStartPeak && !p.gpuPoolKeep &&
                  !p.gpuSceneFloor && !p.lumenBufferKeep && !p.uploadPagePreGrow && p.grantedMB == 512,
              "VramPolicy: at 2100 MiB spare on 8 GB, priority order prevents shared 2 GiB double-counting");
    }

    // Hysteresis check: once LoadingShadowPool (512) is granted, a small dip keeps it alive without flapping.
    {
        auto in = base;
        in.budgetMB = 8192;
        in.usedMB = 8192 - 2100;
        const auto p1 = opf::ComputeVramPolicy(in, empty);
        in.usedMB = 8192 - 1600;  // 576 MiB allocatable: < 512+512 (re-enable), >= 512 (keep)
        const auto p2 = opf::ComputeVramPolicy(in, p1);
        const auto pCold = opf::ComputeVramPolicy(in, empty);
        Check(p1.loadingShadowPool && p2.loadingShadowPool && !pCold.loadingShadowPool,
              "VramPolicy: hysteresis keeps granted feature across small dip while blocking cold enable");
    }
}

}  // namespace vrampolicy
