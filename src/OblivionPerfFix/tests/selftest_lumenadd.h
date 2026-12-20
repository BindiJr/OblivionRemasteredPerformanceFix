#pragma once
// Self-test for LumenAddFast (render/lumen_add_fast.cpp): verifies loop entry/exit/alloc
// patterns and tests FusedInstanceBoxAvx2 bit-for-bit against the mapped exe's
// FMatrix44d::operator* + FBox3f::TransformBy(const FMatrix44d&).
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>

namespace ladd {

inline void Run(const opf::GameModule& game)
{
    uint32_t entryRva = 0, allocRva = 0;
    const int found = opf::LumenAddFastTestDiscover(game, &entryRva, &allocRva);
    Check(found == 1, "LumenAddFast: loop entry/back-jump/exit/alloc found");
    if (!found) return;
    Check(entryRva == 0x1F978A3 && allocRva == 0x1DF8960,
          "LumenAddFast: entry at exe+0x1F978A3, Allocate at exe+0x1DF8960");
    if (!opf::LumenMathAvx2Supported()) {
        Check(true, "LumenAddFast: CPU lacks AVX2, numerical parity skipped");
        return;
    }

    using MulFn = void (*)(double*, const double*, const double*);
    using BoxFn = float* (*)(const float*, float*, const double*);
    auto origMul = reinterpret_cast<MulFn>(game.base + 0xEAE0B0);
    auto origBox = reinterpret_cast<BoxFn>(game.base + 0x26EDAF0);

    std::mt19937_64 rng(20261220);
    std::uniform_real_distribution<double> ddist(-100000.0, 100000.0);
    std::uniform_real_distribution<float> fdist(-5000.0f, 5000.0f);
    int diffs = 0;
    for (int i = 0; i < 2000; ++i) {
        float inst12[12];
        for (int j = 0; j < 12; ++j) inst12[j] = fdist(rng);
        double a[16] = {
            inst12[0], inst12[1], inst12[2], 0.0,
            inst12[3], inst12[4], inst12[5], 0.0,
            inst12[6], inst12[7], inst12[8], 0.0,
            inst12[9], inst12[10], inst12[11], 1.0,
        };
        double b[16];
        for (int j = 0; j < 16; ++j) b[j] = ddist(rng);
        float src[6];
        src[0] = fdist(rng); src[1] = fdist(rng); src[2] = fdist(rng);
        src[3] = src[0] + fabsf(fdist(rng));
        src[4] = src[1] + fabsf(fdist(rng));
        src[5] = src[2] + fabsf(fdist(rng));

        double m[16];
        float expected[6], actual[6];
        origMul(m, a, b);
        origBox(src, expected, m);
        opf::LumenAddFastTestFusedBox(inst12, b, src, actual);
        if (memcmp(expected, actual, sizeof(expected)) != 0) ++diffs;
    }
    Check(diffs == 0, "LumenAddFast: fused AVX2 instance box bit-identical on 2000 cases");
}

}  // namespace ladd
