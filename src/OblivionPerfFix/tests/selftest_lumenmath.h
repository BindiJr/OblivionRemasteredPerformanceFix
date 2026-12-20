#pragma once
// Self-test for LumenMathAvx2 (render/lumen_math_avx2.cpp): verifies all 4 call sites and
// both target prologues match exactly once, then compares AVX2 output bit-for-bit against
// the mapped exe's own FMatrix44d*FMatrix44d and FBox3f::TransformBy(const FMatrix44d&).
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

namespace lmath {

inline void Run(const opf::GameModule& game)
{
    uint32_t rva[6] = {};
    const int found = opf::LumenMathAvx2TestDiscover(game, rva);
    Check(found == 1, "LumenMathAvx2: all 4 sites and both prologues found");
    if (!found) return;
    Check(rva[0] == 0x1F96A12 && rva[1] == 0x1F97DBE && rva[2] == 0x1F97781 && rva[3] == 0x1F97DD3 &&
              rva[4] == 0xEAE0B0 && rva[5] == 0x26EDAF0,
          "LumenMathAvx2: sites at exe+0x1F96A12/1F97DBE/1F97781/1F97DD3, targets EAE0B0/26EDAF0");
    if (!opf::LumenMathAvx2Supported()) {
        Check(true, "LumenMathAvx2: CPU lacks AVX2, numerical parity skipped");
        return;
    }

    using MulFn = void (*)(double*, const double*, const double*);
    using BoxFn = float* (*)(const float*, float*, const double*);
    auto origMul = reinterpret_cast<MulFn>(game.base + rva[4]);
    auto origBox = reinterpret_cast<BoxFn>(game.base + rva[5]);

    std::mt19937_64 rng(20261219);
    std::uniform_real_distribution<double> ddist(-100000.0, 100000.0);
    std::uniform_real_distribution<float> fdist(-5000.0f, 5000.0f);
    int mulDiff = 0, boxDiff = 0;
    for (int i = 0; i < 2000; ++i) {
        double a[16], b[16], o1[16], o2[16];
        for (int j = 0; j < 16; ++j) {
            a[j] = ddist(rng);
            b[j] = ddist(rng);
        }
        if (i == 0) {
            const double edge[] = {0.0, -0.0, 1.0, -1.0, 1e-310, -1e-310, 1e200, -1e200};
            for (int j = 0; j < 16; ++j) {
                a[j] = edge[j & 7];
                b[j] = edge[(j * 3) & 7];
            }
        }
        origMul(o1, a, b);
        opf::LumenMathAvx2MatrixMul(o2, a, b);
        if (memcmp(o1, o2, sizeof(o1)) != 0) ++mulDiff;

        float src[6], bx1[6], bx2[6];
        src[0] = fdist(rng); src[1] = fdist(rng); src[2] = fdist(rng);
        src[3] = src[0] + fabsf(fdist(rng));
        src[4] = src[1] + fabsf(fdist(rng));
        src[5] = src[2] + fabsf(fdist(rng));
        origBox(src, bx1, o1);
        float* ret = opf::LumenMathAvx2BoxTransform(src, bx2, o1);
        if (ret != bx2 || memcmp(bx1, bx2, sizeof(bx1)) != 0) ++boxDiff;
    }
    Check(mulDiff == 0, "LumenMathAvx2: MatrixMul44d bit-identical on 2000 cases");
    Check(boxDiff == 0, "LumenMathAvx2: Box3fTransformBy44d bit-identical on 2000 cases");
}

}  // namespace lmath
