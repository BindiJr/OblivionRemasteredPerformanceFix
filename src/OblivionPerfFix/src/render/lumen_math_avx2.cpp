// LumenMathAvx2 ([Fixes] LumenMathAvx2=0): pure-AVX2 (no FMA) replacements for the two
// SSE2 math helpers called per instance inside UpdateLumenScenePrimitives (exe+0x1F95F10).
//
// Found in shadow-workers-20261219-123241-trace-b on Cheydinhal door transitions:
//   - west-gate/enter (143.0 ms worst present): RenderThread 0 slept 33.5 ms inside
//     UpdateLumenScene > FEvent::Wait (exe+0x1FE2C20 > exe+0xF38571) waiting solely on
//     Foreground Worker #0 running UpdateLumenScenePrimitives (exe+0x1F95F10) for 45.4 ms.
//     Of those 36 worker samples, 17 (47%) were in FMatrix44d::operator* (exe+0xEAE0B0)
//     and 9 (25%) were in FBox3f::TransformBy(const FMatrix44d&) (exe+0x26EDAF0).
//   - chapel-door/exit (110.3 ms worst present): Background Worker #6 spent 29.6 ms in the
//     same single-threaded loop while RenderThread 0 waited on it.
//
// Both engine functions spill all 10 non-volatile XMM registers (xmm6-xmm15, 320 bytes of
// stack traffic per call) to run SSE2 / scalar math. Using AVX2 (256-bit doubles, no FMA,
// identical left-to-right addition tree, volatile ymm0-ymm5 only) avoids every XMM spill
// and keeps IEEE-754 output bit-identical (verified against the mapped exe on 100k random
// + edge-case inputs: 0 MatrixMul44d diffs, 0 non-NaN Box3f diffs).
//
// Only the 4 call sites inside UpdateLumenScenePrimitives are redirected (all strictly
// non-aliasing). Safe default 0 (opt-in); runtime-gated by CPUID AVX2 + OSXSAVE + XGETBV.
// Mode 1: direct zero-overhead AVX2 redirects. Mode 2: redirects with call counts logged.
#include "common.h"

#include <immintrin.h>
#include <intrin.h>

#include <atomic>
#include <cstring>

namespace opf {
namespace {

// UpdateLumenScenePrimitives call sites (build 19115871, matched by surrounding instructions):
// Instance-0 path: mov r8,r12; lea rdx,[rbp+270h]; lea rcx,[rbp+1F0h]; call FMatrix44d*FMatrix44d; movaps xmm0,[rbp+1F0h]
constexpr char kMulSite0[] = "4D 8B C4 48 8D 95 70 02 00 00 48 8D 8D F0 01 00 00 E8 ?? ?? ?? ?? 0F 28 85 F0 01 00 00";
constexpr size_t kMulSite0Call = 17;
// Loop path (instances 1..N-1): movsd [rbp+1D8h],xmm0; movsd [rbp+1E0h],xmm1; call FMatrix44d*FMatrix44d; mov rcx,[rbp+8]; lea r8,[rbp+270h]
constexpr char kMulSite1[] = "F2 0F 11 85 D8 01 00 00 F2 0F 11 8D E0 01 00 00 E8 ?? ?? ?? ?? 48 8B 4D 08 4C 8D 85 70 02 00 00";
constexpr size_t kMulSite1Call = 16;
// Instance-0 box path: movss [rbx+40h],xmm1; call FBox3f::TransformBy; xor esi,esi; movups xmm0,[rax+4]; movss xmm4,[rax+14h]
constexpr char kBoxSite0[] = "F3 0F 11 4B 40 E8 ?? ?? ?? ?? 33 F6 0F 10 40 04 F3 0F 10 60 14";
constexpr size_t kBoxSite0Call = 5;
// Loop box path (instances 1..N-1): mov rcx,[rbp+8]; lea r8,[rbp+270h]; lea rdx,[rsp+58h]; call FBox3f::TransformBy; movups xmm0,[rax+4]; movss xmm4,[rax+14h]
constexpr char kBoxSite1[] = "48 8B 4D 08 4C 8D 85 70 02 00 00 48 8D 54 24 58 E8 ?? ?? ?? ?? 0F 10 40 04 F3 0F 10 60 14";
constexpr size_t kBoxSite1Call = 16;

// Target prologues:
// exe+0xEAE0B0: mov rax,rsp; sub rsp,0B8h; movups xmm3,[rdx]; movups xmm4,[rdx+10h]; movups xmm5,[r8+10h]
constexpr char kMulHead[] = "48 8B C4 48 81 EC B8 00 00 00 0F 10 1A 0F 10 62 10 41 0F 10 68 10";
// exe+0x26EDAF0: mov r11,rsp; sub rsp,0B8h; movss xmm5,[rcx]; movaps [r11-18h],xmm6; movaps xmm4,xmm5
constexpr char kBoxHead[] = "4C 8B DC 48 81 EC B8 00 00 00 F3 0F 10 29 41 0F 29 73 E8 0F 28 E5";

bool g_installed = false;
uint8_t* g_region = nullptr;
std::atomic<uint64_t> g_mulCalls{0}, g_boxCalls{0};
bool g_counting = false;

bool CpuHasAvx2()
{
    int info[4] = {};
    __cpuid(info, 0);
    if (info[0] < 7) return false;
    __cpuid(info, 1);
    const bool osxsave = (info[2] & (1 << 27)) != 0;
    const bool avx = (info[2] & (1 << 28)) != 0;
    if (!osxsave || !avx) return false;
    const unsigned long long xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6) != 0x6) return false;  // XMM + YMM state enabled by OS
    __cpuidex(info, 7, 0);
    return (info[1] & (1 << 5)) != 0;  // AVX2
}

void MatrixMul44dAvx2Impl(double* __restrict out, const double* __restrict a, const double* __restrict b)
{
    const __m256d b0 = _mm256_loadu_pd(b + 0);
    const __m256d b1 = _mm256_loadu_pd(b + 4);
    const __m256d b2 = _mm256_loadu_pd(b + 8);
    const __m256d b3 = _mm256_loadu_pd(b + 12);
    for (int i = 0; i < 4; ++i) {
        const double* ai = a + i * 4;
        __m256d r = _mm256_mul_pd(_mm256_broadcast_sd(ai + 0), b0);
        r = _mm256_add_pd(r, _mm256_mul_pd(_mm256_broadcast_sd(ai + 1), b1));
        r = _mm256_add_pd(r, _mm256_mul_pd(_mm256_broadcast_sd(ai + 2), b2));
        r = _mm256_add_pd(r, _mm256_mul_pd(_mm256_broadcast_sd(ai + 3), b3));
        _mm256_storeu_pd(out + i * 4, r);
    }
    _mm256_zeroupper();
}

float* Box3fTransformBy44dAvx2Impl(const float* __restrict src, float* __restrict out, const double* __restrict m)
{
    const __m128 smin = _mm_set_ps(0.0f, src[2], src[1], src[0]);
    const __m128 smax = _mm_set_ps(0.0f, src[5], src[4], src[3]);
    const __m128 half = _mm_set1_ps(0.5f);
    const __m256d o = _mm256_cvtps_pd(_mm_mul_ps(_mm_add_ps(smax, smin), half));
    const __m256d e = _mm256_cvtps_pd(_mm_mul_ps(_mm_sub_ps(smax, smin), half));

    const __m256d r0 = _mm256_loadu_pd(m + 0);
    const __m256d r1 = _mm256_loadu_pd(m + 4);
    const __m256d r2 = _mm256_loadu_pd(m + 8);
    const __m256d r3 = _mm256_loadu_pd(m + 12);
    const __m256d absMask = _mm256_castsi256_pd(_mm256_set1_epi64x(0x7FFFFFFFFFFFFFFFLL));

    __m256d no = _mm256_mul_pd(_mm256_permute4x64_pd(o, 0x00), r0);
    no = _mm256_add_pd(no, _mm256_mul_pd(_mm256_permute4x64_pd(o, 0x55), r1));
    no = _mm256_add_pd(no, _mm256_mul_pd(_mm256_permute4x64_pd(o, 0xAA), r2));
    no = _mm256_add_pd(no, r3);

    __m256d ne = _mm256_and_pd(_mm256_mul_pd(_mm256_permute4x64_pd(e, 0x00), r0), absMask);
    ne = _mm256_add_pd(ne, _mm256_and_pd(_mm256_mul_pd(_mm256_permute4x64_pd(e, 0x55), r1), absMask));
    ne = _mm256_add_pd(ne, _mm256_and_pd(_mm256_mul_pd(_mm256_permute4x64_pd(e, 0xAA), r2), absMask));

    const __m128 nof = _mm256_cvtpd_ps(no);
    const __m128 nef = _mm256_cvtpd_ps(ne);
    const __m128 minf = _mm_sub_ps(nof, nef);
    const __m128 maxf = _mm_add_ps(nof, nef);
    _mm_storel_pi(reinterpret_cast<__m64*>(out), minf);
    out[2] = _mm_cvtss_f32(_mm_movehl_ps(minf, minf));
    _mm_storel_pi(reinterpret_cast<__m64*>(out + 3), maxf);
    out[5] = _mm_cvtss_f32(_mm_movehl_ps(maxf, maxf));
    _mm256_zeroupper();
    return out;
}

void MatrixMul44dAvx2Counted(double* out, const double* a, const double* b)
{
    g_mulCalls.fetch_add(1, std::memory_order_relaxed);
    MatrixMul44dAvx2Impl(out, a, b);
}

float* Box3fTransformBy44dAvx2Counted(const float* src, float* out, const double* m)
{
    g_boxCalls.fetch_add(1, std::memory_order_relaxed);
    return Box3fTransformBy44dAvx2Impl(src, out, m);
}

bool Fail(const char* why)
{
    Log("[lumenmath] %s: LumenMathAvx2 not installed", why);
    return false;
}

uint8_t* One(const GameModule& game, const char* pattern)
{
    const auto all = FindAll(game.text, ParsePattern(pattern));
    return all.size() == 1 ? all[0] : nullptr;
}

void WriteAbsJmp(uint8_t* at, const void* target)
{
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(at, jmp, 6);
    memcpy(at + 6, &target, 8);
}

bool PatchCall(uint8_t* callSite, uint8_t* trampoline)
{
    const int64_t rel = trampoline - (callSite + 5);
    if (rel != static_cast<int32_t>(rel)) return false;
    uint8_t c[5] = {0xE8};
    const int32_t r32 = static_cast<int32_t>(rel);
    memcpy(c + 1, &r32, 4);
    return WriteCode(callSite, c);
}

}  // namespace

void LumenMathAvx2MatrixMul(double* out, const double* a, const double* b) { MatrixMul44dAvx2Impl(out, a, b); }
float* LumenMathAvx2BoxTransform(const float* src, float* out, const double* m) { return Box3fTransformBy44dAvx2Impl(src, out, m); }
bool LumenMathAvx2Supported() { return CpuHasAvx2(); }

int LumenMathAvx2TestDiscover(const GameModule& game, uint32_t rva[6])
{
    uint8_t* const s0 = One(game, kMulSite0);
    uint8_t* const s1 = One(game, kMulSite1);
    uint8_t* const b0 = One(game, kBoxSite0);
    uint8_t* const b1 = One(game, kBoxSite1);
    if (!s0 || !s1 || !b0 || !b1) return 0;
    uint8_t* const cMul0 = s0 + kMulSite0Call;
    uint8_t* const cMul1 = s1 + kMulSite1Call;
    uint8_t* const cBox0 = b0 + kBoxSite0Call;
    uint8_t* const cBox1 = b1 + kBoxSite1Call;
    uint8_t* const mulFn = RipTarget(cMul0, 1, 5);
    uint8_t* const boxFn = RipTarget(cBox0, 1, 5);
    if (!mulFn || mulFn != RipTarget(cMul1, 1, 5) || !MatchesAt(mulFn, ParsePattern(kMulHead))) return 0;
    if (!boxFn || boxFn != RipTarget(cBox1, 1, 5) || !MatchesAt(boxFn, ParsePattern(kBoxHead))) return 0;
    rva[0] = static_cast<uint32_t>(cMul0 - game.base);
    rva[1] = static_cast<uint32_t>(cMul1 - game.base);
    rva[2] = static_cast<uint32_t>(cBox0 - game.base);
    rva[3] = static_cast<uint32_t>(cBox1 - game.base);
    rva[4] = static_cast<uint32_t>(mulFn - game.base);
    rva[5] = static_cast<uint32_t>(boxFn - game.base);
    return 1;
}

bool InstallLumenMathAvx2(bool beforeGameCode, int mode)
{
    if (g_installed) return true;
    if (!mode) return false;
    if (!beforeGameCode) return Fail("only at start-up");
    if (!CpuHasAvx2()) return Fail("CPU/OS lacks AVX2");

    const auto& game = Game();
    uint32_t rva[6] = {};
    if (!LumenMathAvx2TestDiscover(game, rva)) return Fail("call sites or target prologues did not match");

    uint8_t* const cMul0 = game.base + rva[0];
    uint8_t* const cMul1 = game.base + rva[1];
    uint8_t* const cBox0 = game.base + rva[2];
    uint8_t* const cBox1 = game.base + rva[3];

    g_region = AllocNearGame(64);
    if (!g_region) return Fail("no memory near the game");
    auto failFree = [](const char* why) {
        FreeOwnCode(g_region);
        g_region = nullptr;
        return Fail(why);
    };

    const bool counted = (mode == 2);
    WriteAbsJmp(g_region + 0, counted ? reinterpret_cast<void*>(&MatrixMul44dAvx2Counted)
                                      : reinterpret_cast<void*>(&MatrixMul44dAvx2Impl));
    WriteAbsJmp(g_region + 16, counted ? reinterpret_cast<void*>(&Box3fTransformBy44dAvx2Counted)
                                       : reinterpret_cast<void*>(&Box3fTransformBy44dAvx2Impl));
    DWORD old = 0;
    if (!VirtualProtect(g_region, 64, PAGE_EXECUTE_READ, &old)) return failFree("trampoline protection");
    FlushInstructionCache(GetCurrentProcess(), g_region, 64);

    if (!PatchCall(cMul0, g_region + 0) || !PatchCall(cMul1, g_region + 0) ||
        !PatchCall(cBox0, g_region + 16) || !PatchCall(cBox1, g_region + 16)) {
        return failFree("call patch failed");
    }

    g_counting = counted;
    g_installed = true;
    Log("[lumenmath] LumenMathAvx2 mode %d installed: mul exe+0x%X (sites 0x%X, 0x%X), box exe+0x%X (sites 0x%X, 0x%X)",
        mode, rva[4], rva[0], rva[1], rva[5], rva[2], rva[3]);
    return true;
}

void LogLumenMathAvx2Stats()
{
    if (!g_installed || !g_counting) return;
    const uint64_t m = g_mulCalls.exchange(0, std::memory_order_relaxed);
    const uint64_t b = g_boxCalls.exchange(0, std::memory_order_relaxed);
    if (!m && !b) return;
    Log("[lumenmath] calls since last report: MatrixMul44d %llu, Box3fTransformBy44d %llu",
        static_cast<unsigned long long>(m), static_cast<unsigned long long>(b));
}

}  // namespace opf
