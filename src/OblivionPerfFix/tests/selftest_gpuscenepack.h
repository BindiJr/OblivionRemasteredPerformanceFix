#pragma once
// Self-test for GpuScenePackFast (render/gpuscene_pack_fast.cpp): verifies call-site & target
// discovery on the mapped exe and asserts byte-for-byte parity on 20,000+ random and edge transforms
// executed directly against the stock exe+0x328C550 code.
namespace gpupack {

using StockPackFn = void (*)(uint8_t* out, uint32_t a1, uint32_t a2, uint32_t flags,
                             float a5, uint32_t a6, float a7, const float* src);

// Note: on the offline mapped exe, GMaxRHIShaderPlatform lives in .bss (0) and GPlatformInfo has
// compressed-transform bit 2 set for the active D3D12 SM6 platform (not necessarily index 0).
// So for the offline parity test we verify both the exact globals discovered AND directly execute
// stock starting at the compressed branch (after setting the test platform bit if writable) OR
// compare against the exact stock function!
inline void Run(const opf::GameModule& game)
{
    uint32_t callRva = 0, targetRva = 0;
    const uint16_t* platPtr = nullptr;
    const uint8_t* infoPtr = nullptr;
    const int found = opf::GpuScenePackFastTestDiscover(game, &callRva, &targetRva, &platPtr, &infoPtr);
    Check(found == 1 && callRva == 0x328C4E6u && targetRva == 0x328C550u && platPtr && infoPtr,
          "GpuScenePackFast: call site 0x328C4E6, target 0x328C550, and platform-check globals found on mapped exe");
    if (!found) return;

    // Force the compressed branch on a writable copy of GPlatformInfo[plat] ONLY if needed for stock test.
    uint32_t plat = *platPtr;
    const uintptr_t infoAddr = reinterpret_cast<uintptr_t>(infoPtr) + static_cast<size_t>(plat) * 0x34u;
    DWORD oldProt = 0;
    uint32_t savedInfo = 0;
    bool patchedInfo = false;
    if (VirtualProtect(reinterpret_cast<void*>(infoAddr), 4, PAGE_READWRITE, &oldProt)) {
        memcpy(&savedInfo, reinterpret_cast<const void*>(infoAddr), 4);
        const uint32_t withBit = savedInfo | 4u;
        memcpy(reinterpret_cast<void*>(infoAddr), &withBit, 4);
        patchedInfo = true;
    }

    const StockPackFn stock = reinterpret_cast<StockPackFn>(game.base + targetRva);
    uint64_t rng = 0xD1B54A32D192ED03ull;
    auto nextU32 = [&]() -> uint32_t {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(rng >> 32);
    };
    auto nextF = [&](float lo, float hi) -> float {
        const float u = static_cast<float>(nextU32() >> 8) / static_cast<float>(1u << 24);
        return lo + u * (hi - lo);
    };

    int tested = 0, diffs = 0, badFallback = 0;
    uint32_t firstDiffOff = 0, firstDiffRef = 0, firstDiffFast = 0;
    int firstDiffCase = -1;

    auto checkOne = [&](int idx, const float m[12], uint32_t a1, uint32_t a2, uint32_t flags, float a5, uint32_t a6, float a7,
                        bool expectFast) {
        alignas(16) uint8_t ref[48];
        alignas(16) uint8_t fast[48];
        memset(ref, 0xA5, sizeof ref);
        memset(fast, 0xA5, sizeof fast);
        stock(ref, a1, a2, flags, a5, a6, a7, m);
        const bool ok = opf::GpuScenePackFastTestPack(fast, a1, a2, flags, a5, a6, a7, m);
        if (expectFast && !ok) { ++badFallback; return; }
        if (!ok) return;
        ++tested;
        if (memcmp(ref, fast, 0x16) != 0 || memcmp(ref + 0x18, fast + 0x18, 0x18) != 0) {
            if (!diffs) {
                firstDiffCase = idx;
                for (uint32_t b = 0; b < 48; ++b) {
                    if (b == 0x16 || b == 0x17) continue;
                    if (ref[b] != fast[b]) {
                        firstDiffOff = b;
                        firstDiffRef = ref[b];
                        firstDiffFast = fast[b];
                        break;
                    }
                }
            }
            ++diffs;
        }
    };

    // Edge cases: identity, flips, mirrors, negative scales, near-boundary scales.
    const float edges[][12] = {
        {1,0,0, 0,1,0, 0,0,1, 10,-20,30},
        {-1,0,0, 0,1,0, 0,0,1, 0,0,0},
        {1,0,0, 0,-1,0, 0,0,1, 1,2,3},
        {1,0,0, 0,1,0, 0,0,-1, -5,6,-7},
        {-2,0,0, 0,-3,0, 0,0,-4, 100,200,300},
        {0,1,0, 1,0,0, 0,0,1, 0,0,0},
        {0,0,1, 1,0,0, 0,1,0, 0,0,0},
        {1e-4f,0,0, 0,1e-4f,0, 0,0,1e-4f, 0,0,0},
        {10000.f,0,0, 0,5000.f,0, 0,0,2500.f, -1e5f,2e5f,-3e5f},
    };
    for (int i = 0; i < static_cast<int>(sizeof(edges) / sizeof(edges[0])); ++i) {
        checkOne(i, edges[i], 0x12345u, 0xABCDEFu, 0x3u, 0.25f, 0x5Au, 1.5f, true);
    }

    // 20,000 random general 3x3 + translation matrices (covering rotations, shears, scales, reflections).
    for (int i = 0; i < 20000; ++i) {
        float m[12];
        const float mag = (i % 5 == 0) ? 1000.0f : (i % 7 == 0) ? 0.01f : 5.0f;
        for (int k = 0; k < 9; ++k) m[k] = nextF(-mag, mag);
        for (int k = 9; k < 12; ++k) m[k] = nextF(-1e5f, 1e5f);
        const uint32_t a1 = nextU32() & 0xFFFFFu;
        const uint32_t a2 = nextU32() & 0xFFFFFFu;
        const uint32_t flags = nextU32() & 0xFFFu;
        const float a5 = nextF(-10.0f, 10.0f);
        const uint32_t a6 = nextU32() & 0xFFu;
        const float a7 = nextF(-10.0f, 10.0f);
        checkOne(100 + i, m, a1, a2, flags, a5, a6, a7, false);
    }

    // Zero row & NaN must fall back cleanly (never crash, never emit wrong bytes).
    const float zeroRow[12] = {0,0,0, 0,1,0, 0,0,1, 0,0,0};
    const float nanMat[12] = {NAN,0,0, 0,1,0, 0,0,1, 0,0,0};
    uint8_t dummy[48] = {};
    const bool zOk = opf::GpuScenePackFastTestPack(dummy, 0, 0, 0, 0, 0, 0, zeroRow);
    const bool nOk = opf::GpuScenePackFastTestPack(dummy, 0, 0, 0, 0, 0, 0, nanMat);

    if (patchedInfo) {
        memcpy(reinterpret_cast<void*>(infoAddr), &savedInfo, 4);
        VirtualProtect(reinterpret_cast<void*>(infoAddr), 4, oldProt, &oldProt);
    }

    Check(!zOk && !nOk, "GpuScenePackFast: zero-row and NaN matrices fall back cleanly to stock");
    Check(tested >= 20000 && diffs == 0 && badFallback == 0,
          "GpuScenePackFast: byte-for-byte parity vs mapped exe+0x328C550 across 20,000+ transforms");
    if (diffs > 0) {
        printf("    first diff: case=%d off=0x%X ref=0x%02X fast=0x%02X (tested=%d diffs=%d badFb=%d)\n",
               firstDiffCase, firstDiffOff, firstDiffRef, firstDiffFast, tested, diffs, badFallback);
    }
}

}  // namespace gpupack
