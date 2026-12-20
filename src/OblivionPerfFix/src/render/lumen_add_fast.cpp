// LumenAddFast ([Fixes] LumenAddFast=0): replaces the per-instance loop in
// UpdateLumenScenePrimitives (exe+0x1F978A3..0x1F97E7E) with a fused, batched AVX2 loop.
//
// Found from LumenMathAvx2 mode 2 counts (lmath-20261219-140412-c2):
//   One 4-minute Cheydinhal run executes ~7.0M iterations (3.14M in 66 s around west-gate,
//   ~1.5M per exterior door transition). Stock runs every instance one by one:
//     - FSpanAllocator::Allocate(1) (exe+0x1DF8960 -> linear scan exe+0x37326D0)
//     - double-initializes every 80-byte FLumenPrimitiveGroup (0x1F979D0 then 0x1F97CE9)
//     - calls TBitArray::SetRange(idx, 1, true) per instance (0x1F97A80)
//     - calls TBitArray::Add + SetRange per instance on +0x180 (0x1F97AC9/0x1F97ADA)
//     - calls GetLocalBounds (0x35DA940) per instance when NumLocalBounds == 0
//     - scalar float->double copy (0x1F97CF3) + SSE2 MatrixMul44d (0xEAE0B0)
//       + SSE2 Box3fTransformBy44d (0x26EDAF0) through a 128-byte stack matrix.
//
// What this does (100% bit-identical to stock, same group indices, same order):
//   - Pops all K indices from FSpanAllocator in O(K + F) without rescanning len==0 spans
//     (and calls the game's Consolidate when needed).
//   - Calls the game's ResizeGrow (so LumenGroupsPrior keeps firing), BitArray::Add,
//     BitArray::SetRange, and IntArray::ResizeGrow at most once per primitive.
//   - Initializes each 80-byte FLumenPrimitiveGroup once.
//   - Computes InstanceToWorld (skipping the affine {0,0,0,1} column) and transforms
//     LocalBounds directly from the 12 contiguous floats in registers using pure AVX2
//     (no FMA, exact IEEE-754 addition order, zero 128-byte stack matrix traffic).
//   - Hoists the NumLocalBounds == 0 fallback call once per primitive.
//
// Opt-in default 0. Mode 1: fast path. Mode 2: fast path with batch stats logged.
// Start-up install only; runtime CPUID AVX2 + OSXSAVE + XGETBV gated.
#include "common.h"

#include <immintrin.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace opf {
namespace {

// Entry at 0x1F978A3: lea rbx,[r12+30h]; mov edx,1; mov rcx,rbx; call Allocate(1); movzx ecx,[rbx+0D0h]
constexpr char kLoopEntry[] =
    "49 8D 5C 24 30 BA 01 00 00 00 48 8B CB E8 ?? ?? ?? ?? 0F B6 8B D0 00 00 00";
constexpr size_t kCallAllocOff = 13;
constexpr size_t kResumeOff = 18;
constexpr size_t kLoopExitDelta = 0x1F980D7 - 0x1F978A3;       // 0x834
constexpr size_t kResizeGrowDelta = 0x1F97902 - 0x1F978A3;     // 0x5F
constexpr size_t kFreeDelta = 0x1F97A0A - 0x1F978A3;           // 0x167
constexpr size_t kBitAddDelta = 0x1F9798C - 0x1F978A3;         // 0xE9
constexpr size_t kBitSetDelta = 0x1F9799E - 0x1F978A3;         // 0xFB
constexpr size_t kIntGrowDelta = 0x1F97B3F - 0x1F978A3;        // 0x29C
constexpr size_t kBoundsFnDelta = 0x1F97C58 - 0x1F978A3;       // 0x3B5
constexpr size_t kBackJumpDelta = 0x1F97E7E - 0x1F978A3;       // 0x5DB
constexpr size_t kJmpToExitDelta = 0x1F97E84 - 0x1F978A3;      // 0x5E1

// Inside FSpanAllocator::Allocate (exe+0x1DF8960): call Consolidate at +0x2C
constexpr size_t kConsolidateCallOff = 0x2C;

using ResizeGrowFn = void (*)(void* arr, int32_t oldNum);
using FreeFn = void (*)(void* ptr);
using BitAddFn = int32_t (*)(void* bitArr, int32_t count);
using BitSetFn = void (*)(void* bitArr, int32_t start, int32_t count, bool value);
using IntGrowFn = void (*)(void* arr, int32_t oldNum);
using GetBoundsFn = void (*)(const void* primInfo, int32_t a, void* outBox, int32_t b);
using ConsolidateFn = void (*)(void* spanAlloc);

struct TBitArrayRaw {
    uint32_t inlineData[4];  // +0x00
    uint32_t* secondary;     // +0x10
    int32_t numBits;         // +0x18
    int32_t maxBits;         // +0x1C
};
static_assert(sizeof(TBitArrayRaw) == 0x20);

struct TSparseGroupsRaw {
    uint8_t* data;           // +0x00 (80-byte FLumenPrimitiveGroup)
    int32_t num;             // +0x08
    int32_t max;             // +0x0C
    TBitArrayRaw allocFlags; // +0x10
    // FSpanAllocator at +0x30:
    int32_t curMaxSize;      // +0x30
    int32_t peakMaxSize;     // +0x34
    int32_t firstFreeIdx;    // +0x38
    int32_t spanPad;         // +0x3C
    uint64_t inlineSpans[10];// +0x40..+0x8F
    uint64_t* secSpans;      // +0x90
    int32_t freeSpansNum;    // +0x98
    int32_t freeSpansMax;    // +0x9C
    uint8_t spanMid[0x58];   // +0xA0..+0xF7
    int32_t pendingRemoves;  // +0xF8
    int32_t spanPad2;        // +0xFC
    uint8_t trackPeak;       // +0x100
};
static_assert(offsetof(TSparseGroupsRaw, curMaxSize) == 0x30);
static_assert(offsetof(TSparseGroupsRaw, freeSpansNum) == 0x98);
static_assert(offsetof(TSparseGroupsRaw, pendingRemoves) == 0xF8);
static_assert(offsetof(TSparseGroupsRaw, trackPeak) == 0x100);

struct TUniqueIntArrayRaw {
    int32_t* data;           // +0x00
    int32_t num;             // +0x08
    int32_t max;             // +0x0C
    TBitArrayRaw bits;       // +0x10
};
static_assert(offsetof(TUniqueIntArrayRaw, bits) == 0x10);

struct alignas(16) LumenGroupRaw {
    void* primInline;        // +0x00
    void* primSecondary;     // +0x08
    int32_t primNum;         // +0x10
    int32_t primMax;         // +0x14
    int32_t instanceIndex;   // +0x18
    int32_t meshCardsIndex;  // +0x1C
    int32_t cardUpdateIdx;   // +0x20
    float box[6];            // +0x24..+0x3B
    int32_t rtGroupElemId;   // +0x3C
    float instanceScale;     // +0x40
    uint8_t bValidCards;     // +0x44
    uint8_t bFarField;       // +0x45
    uint8_t bHeightfield;    // +0x46
    uint8_t bEmissive;       // +0x47
    uint32_t cardResScale;   // +0x48
    uint32_t pad4C;          // +0x4C
};
static_assert(sizeof(LumenGroupRaw) == 0x50);
static_assert(offsetof(LumenGroupRaw, box) == 0x24);
static_assert(offsetof(LumenGroupRaw, bValidCards) == 0x44);
static_assert(offsetof(LumenGroupRaw, cardResScale) == 0x48);

bool g_installed = false;
bool g_stats = false;
uint8_t* g_region = nullptr;
uint8_t* g_resumeAddr = nullptr;
uint8_t* g_exitAddr = nullptr;
void* g_allocOne = nullptr;
ResizeGrowFn g_resizeGrow = nullptr;
FreeFn g_free = nullptr;
BitAddFn g_bitAdd = nullptr;
BitSetFn g_bitSet = nullptr;
IntGrowFn g_intGrow = nullptr;
GetBoundsFn g_getBounds = nullptr;
ConsolidateFn g_consolidate = nullptr;

std::atomic<uint64_t> g_prims{0}, g_insts{0}, g_bigBatches{0}, g_maxBatch{0}, g_qpcTicks{0};

bool CpuHasAvx2()
{
    int info[4] = {};
    __cpuid(info, 0);
    if (info[0] < 7) return false;
    __cpuid(info, 1);
    if (((info[2] & (1 << 27)) == 0) || ((info[2] & (1 << 28)) == 0)) return false;
    if ((_xgetbv(0) & 0x6) != 0x6) return false;
    __cpuidex(info, 7, 0);
    return (info[1] & (1 << 5)) != 0;
}

uint32_t* BitData(TBitArrayRaw* b) { return b->secondary ? b->secondary : b->inlineData; }

void EnsureBitCapacity(TBitArrayRaw* b, int32_t maxIdx)
{
    const int32_t need = maxIdx + 1;
    if (need <= b->numBits) return;
    const int32_t add = ((maxIdx + 64) & ~63) - b->numBits;
    if (add <= 0) return;
    const int32_t start = g_bitAdd(b, add);
    g_bitSet(b, start, add, false);
}

// Pops K single-element indices from FSpanAllocator in the exact same order as calling Allocate(1) K times.
// Also returns the highest index allocated.
int32_t SpanAllocBatch(TSparseGroupsRaw* g, int32_t count, std::vector<int32_t>& outIdx)
{
    outIdx.resize(static_cast<size_t>(count));
    int32_t maxIdx = -1;
    int32_t done = 0;

    auto consumeFree = [&]() {
        uint64_t* spans = g->secSpans ? g->secSpans : g->inlineSpans;
        int32_t cursor = g->firstFreeIdx;
        while (done < count && cursor < g->freeSpansNum) {
            const uint64_t s = spans[cursor];
            uint32_t start = static_cast<uint32_t>(s);
            uint32_t len = static_cast<uint32_t>(s >> 32);
            if (len == 0) {
                ++cursor;
                continue;
            }
            const int32_t take = std::min<int32_t>(static_cast<int32_t>(len), count - done);
            for (int32_t t = 0; t < take; ++t) {
                const int32_t idx = static_cast<int32_t>(start + t);
                outIdx[static_cast<size_t>(done++)] = idx;
                if (idx > maxIdx) maxIdx = idx;
            }
            start += static_cast<uint32_t>(take);
            len -= static_cast<uint32_t>(take);
            spans[cursor] = static_cast<uint64_t>(start) | (static_cast<uint64_t>(len) << 32);
            if (len == 0 && cursor == g->firstFreeIdx) {
                ++cursor;
                g->firstFreeIdx = cursor;
            }
        }
    };

    if (g->firstFreeIdx < g->freeSpansNum) consumeFree();
    if (done < count && g->pendingRemoves != 0) {
        g_consolidate(&g->curMaxSize);
        if (g->firstFreeIdx < g->freeSpansNum) consumeFree();
    }
    if (done < count) {
        const int32_t rem = count - done;
        const int32_t base = g->curMaxSize;
        const int32_t next = base + rem;
        g->curMaxSize = next;
        if (next > g->peakMaxSize) g->peakMaxSize = next;
        for (int32_t t = 0; t < rem; ++t) {
            const int32_t idx = base + t;
            outIdx[static_cast<size_t>(done++)] = idx;
        }
        if (next - 1 > maxIdx) maxIdx = next - 1;
    }
    return maxIdx;
}

// Fused pure-AVX2 transform: InstanceLocalToPrimitive (12 contiguous floats, column 3 = {0,0,0,1})
// * Primitive.LocalToWorld (4x4 doubles) -> Box3f.TransformBy(InstanceToWorld).
// Bit-identical IEEE-754 order (no FMA); skips the 128-byte stack matrix write/read.
inline void FusedInstanceBoxAvx2(const float* __restrict inst12, const __m256d b0, const __m256d b1,
                                 const __m256d b2, const __m256d b3, const float* __restrict srcBox,
                                 float* __restrict dstBox)
{
    // Load rows 0..2 (3 floats each) and row 3 (translation, 3 floats) as doubles.
    const __m256d r0 = _mm256_cvtps_pd(_mm_set_ps(0.0f, inst12[2], inst12[1], inst12[0]));
    const __m256d r1 = _mm256_cvtps_pd(_mm_set_ps(0.0f, inst12[5], inst12[4], inst12[3]));
    const __m256d r2 = _mm256_cvtps_pd(_mm_set_ps(0.0f, inst12[8], inst12[7], inst12[6]));
    const __m256d r3 = _mm256_cvtps_pd(_mm_set_ps(1.0f, inst12[11], inst12[10], inst12[9]));

    // Affine multiply: row[3] is 0 for rows 0..2 and 1 for row 3.
    __m256d m0 = _mm256_mul_pd(_mm256_permute4x64_pd(r0, 0x00), b0);
    m0 = _mm256_add_pd(m0, _mm256_mul_pd(_mm256_permute4x64_pd(r0, 0x55), b1));
    m0 = _mm256_add_pd(m0, _mm256_mul_pd(_mm256_permute4x64_pd(r0, 0xAA), b2));

    __m256d m1 = _mm256_mul_pd(_mm256_permute4x64_pd(r1, 0x00), b0);
    m1 = _mm256_add_pd(m1, _mm256_mul_pd(_mm256_permute4x64_pd(r1, 0x55), b1));
    m1 = _mm256_add_pd(m1, _mm256_mul_pd(_mm256_permute4x64_pd(r1, 0xAA), b2));

    __m256d m2 = _mm256_mul_pd(_mm256_permute4x64_pd(r2, 0x00), b0);
    m2 = _mm256_add_pd(m2, _mm256_mul_pd(_mm256_permute4x64_pd(r2, 0x55), b1));
    m2 = _mm256_add_pd(m2, _mm256_mul_pd(_mm256_permute4x64_pd(r2, 0xAA), b2));

    __m256d m3 = _mm256_mul_pd(_mm256_permute4x64_pd(r3, 0x00), b0);
    m3 = _mm256_add_pd(m3, _mm256_mul_pd(_mm256_permute4x64_pd(r3, 0x55), b1));
    m3 = _mm256_add_pd(m3, _mm256_mul_pd(_mm256_permute4x64_pd(r3, 0xAA), b2));
    m3 = _mm256_add_pd(m3, b3);

    const __m128 smin = _mm_set_ps(0.0f, srcBox[2], srcBox[1], srcBox[0]);
    const __m128 smax = _mm_set_ps(0.0f, srcBox[5], srcBox[4], srcBox[3]);
    const __m128 half = _mm_set1_ps(0.5f);
    const __m256d o = _mm256_cvtps_pd(_mm_mul_ps(_mm_add_ps(smax, smin), half));
    const __m256d e = _mm256_cvtps_pd(_mm_mul_ps(_mm_sub_ps(smax, smin), half));
    const __m256d absMask = _mm256_castsi256_pd(_mm256_set1_epi64x(0x7FFFFFFFFFFFFFFFLL));

    __m256d no = _mm256_mul_pd(_mm256_permute4x64_pd(o, 0x00), m0);
    no = _mm256_add_pd(no, _mm256_mul_pd(_mm256_permute4x64_pd(o, 0x55), m1));
    no = _mm256_add_pd(no, _mm256_mul_pd(_mm256_permute4x64_pd(o, 0xAA), m2));
    no = _mm256_add_pd(no, m3);

    __m256d ne = _mm256_and_pd(_mm256_mul_pd(_mm256_permute4x64_pd(e, 0x00), m0), absMask);
    ne = _mm256_add_pd(ne, _mm256_and_pd(_mm256_mul_pd(_mm256_permute4x64_pd(e, 0x55), m1), absMask));
    ne = _mm256_add_pd(ne, _mm256_and_pd(_mm256_mul_pd(_mm256_permute4x64_pd(e, 0xAA), m2), absMask));

    const __m128 nof = _mm256_cvtpd_ps(no);
    const __m128 nef = _mm256_cvtpd_ps(ne);
    const __m128 minf = _mm_sub_ps(nof, nef);
    const __m128 maxf = _mm_add_ps(nof, nef);
    _mm_storel_pi(reinterpret_cast<__m64*>(dstBox), minf);
    dstBox[2] = _mm_cvtss_f32(_mm_movehl_ps(minf, minf));
    _mm_storel_pi(reinterpret_cast<__m64*>(dstBox + 3), maxf);
    dstBox[5] = _mm_cvtss_f32(_mm_movehl_ps(maxf, maxf));
}

bool LumenAddInstancesFast(uint8_t* rspEntry, uint8_t* rbpEntry, uint8_t* r12, uint8_t* r14)
{
    const int32_t numInstances = *reinterpret_cast<const int32_t*>(rspEntry + 0x40);
    const int32_t startI = *reinterpret_cast<const int32_t*>(rspEntry + 0x50);
    const int32_t count = numInstances - startI;
    if (count < 2) return false;

    LARGE_INTEGER t0 = {};
    if (g_stats) QueryPerformanceCounter(&t0);

    uint8_t* const lumenSceneData = *reinterpret_cast<uint8_t* const*>(rspEntry + 0x48);
    void* const lumenPrim = *reinterpret_cast<void* const*>(rspEntry + 0x78);
    const int32_t baseGroupIdxOff = *reinterpret_cast<const int32_t*>(rbpEntry - 0x40);
    const uint8_t* const transformsBase = *reinterpret_cast<const uint8_t* const*>(rbpEntry - 0x80) - 8;

    auto* groups = reinterpret_cast<TSparseGroupsRaw*>(r12);
    auto* dirtyGroups = reinterpret_cast<TUniqueIntArrayRaw*>(lumenSceneData + 0x180);

    // Compute/fetch LocalBounds array once (hoists 0x35DA940 when numLocalBounds == 0).
    uint8_t* const boundsArr = r14 + 0xD0;
    int32_t numLocalBounds = *reinterpret_cast<const int32_t*>(boundsArr + 0x20);
    const float* boundsPtr = nullptr;
    float fallbackBox[6] = {};
    if (numLocalBounds == 0) {
        const int32_t maxB = *reinterpret_cast<const int32_t*>(boundsArr + 0x24);
        if (1 > maxB) return false;  // rare resize path: let stock handle it without mutating num
        *reinterpret_cast<int32_t*>(boundsArr + 0x20) = 1;
        const double* bd = reinterpret_cast<const double*>(r14 + 0x258);
        fallbackBox[0] = static_cast<float>(bd[0] - bd[3]);
        fallbackBox[1] = static_cast<float>(bd[1] - bd[4]);
        fallbackBox[2] = static_cast<float>(bd[2] - bd[5]);
        fallbackBox[3] = static_cast<float>(bd[0] + bd[3]);
        fallbackBox[4] = static_cast<float>(bd[1] + bd[4]);
        fallbackBox[5] = static_cast<float>(bd[2] + bd[5]);
        g_getBounds(r14, 0, fallbackBox, 0);
        uint8_t* sec = *reinterpret_cast<uint8_t* const*>(boundsArr + 0x18);
        boundsPtr = reinterpret_cast<const float*>(sec ? sec : boundsArr);
        numLocalBounds = 1;
    } else {
        uint8_t* sec = *reinterpret_cast<uint8_t* const*>(boundsArr + 0x18);
        boundsPtr = reinterpret_cast<const float*>(sec ? sec : boundsArr);
    }

    thread_local std::vector<int32_t> tlIndices;
    const int32_t maxIdx = SpanAllocBatch(groups, count, tlIndices);
    const int32_t spanMax = groups->trackPeak ? groups->peakMaxSize : groups->curMaxSize;

    // Grow PrimitiveGroups once if needed (goes through LumenGroupsPrior hook if installed).
    if (spanMax > groups->num) {
        const int32_t oldNum = groups->num;
        const int32_t delta = spanMax - oldNum;
        groups->num = spanMax;
        if (delta > groups->max - oldNum) {
            g_resizeGrow(groups, oldNum);
        }
        // Only initialize allocation-flag range once.
        const int32_t flagStart = g_bitAdd(&groups->allocFlags, delta);
        g_bitSet(&groups->allocFlags, flagStart, delta, false);
        // Zero secondary pointer on newly grown slots (actual fields written once below).
        LumenGroupRaw* base = reinterpret_cast<LumenGroupRaw*>(groups->data);
        for (int32_t k = oldNum; k < spanMax; ++k) base[k].primSecondary = nullptr;
    }

    // Reserve PrimitiveGroupIndicesToUpdateInBuffer (+0x180) once.
    EnsureBitCapacity(&dirtyGroups->bits, maxIdx);
    const int32_t oldDirtyNum = dirtyGroups->num;
    if (oldDirtyNum + count > dirtyGroups->max) {
        dirtyGroups->num = oldDirtyNum + count;
        g_intGrow(dirtyGroups, oldDirtyNum);
        dirtyGroups->num = oldDirtyNum;
    }

    // Primitive group indices output array on FLumenPrimitive (+0x118).
    uint8_t* const lp = static_cast<uint8_t*>(lumenPrim);
    uint8_t* const lpSec = *reinterpret_cast<uint8_t* const*>(lp + 0x120);
    int32_t* const lpOut = reinterpret_cast<int32_t*>(lpSec ? lpSec : (lp + 0x118));

    // Loop-invariant flags and LocalToWorld rows.
    const uint8_t bFarField = (r14[0x78] >> 5) & 1;
    const uint8_t bEmissive = (r14[0x6F] >> 6) & 1;
    const uint32_t cardResScale = r14[0x7B];
    const double* const l2w = reinterpret_cast<const double*>(r14 + 0x1A0);
    const __m256d b0 = _mm256_loadu_pd(l2w + 0);
    const __m256d b1 = _mm256_loadu_pd(l2w + 4);
    const __m256d b2 = _mm256_loadu_pd(l2w + 8);
    const __m256d b3 = _mm256_loadu_pd(l2w + 12);

    LumenGroupRaw* const groupBase = reinterpret_cast<LumenGroupRaw*>(groups->data);
    uint32_t* const allocBits = BitData(&groups->allocFlags);
    uint32_t* const dirtyBits = BitData(&dirtyGroups->bits);
    int32_t* dirtyData = dirtyGroups->data;
    int32_t dirtyNum = dirtyGroups->num;

    for (int32_t j = 0; j < count; ++j) {
        const int32_t instI = startI + j;
        const int32_t idx = tlIndices[static_cast<size_t>(j)];
        LumenGroupRaw* const grp = &groupBase[idx];
        if (grp->primSecondary) g_free(grp->primSecondary);

        const uint32_t w = static_cast<uint32_t>(idx) >> 5;
        const uint32_t mask = 1u << (idx & 31);
        allocBits[w] |= mask;
        lpOut[baseGroupIdxOff + instI] = idx;
        if (!(dirtyBits[w] & mask)) {
            dirtyBits[w] |= mask;
            dirtyData[dirtyNum++] = idx;
        }

        const int32_t bi = (instI < numLocalBounds) ? instI : 0;
        const float* const srcBox = boundsPtr + bi * 6;
        const float* const inst12 = reinterpret_cast<const float*>(transformsBase + static_cast<size_t>(j) * 0x30);

        grp->primInline = lumenPrim;
        grp->primSecondary = nullptr;
        grp->primNum = 1;
        grp->primMax = 1;
        grp->instanceIndex = instI;
        grp->meshCardsIndex = -1;
        grp->cardUpdateIdx = -1;
        FusedInstanceBoxAvx2(inst12, b0, b1, b2, b3, srcBox, grp->box);
        grp->rtGroupElemId = -1;
        grp->instanceScale = 1.0f;
        grp->bValidCards = 1;
        grp->bFarField = bFarField;
        grp->bHeightfield = 0;
        grp->bEmissive = bEmissive;
        grp->cardResScale = cardResScale;
        grp->pad4C = 0;
    }
    dirtyGroups->num = dirtyNum;
    _mm256_zeroupper();

    if (g_stats) {
        LARGE_INTEGER t1;
        QueryPerformanceCounter(&t1);
        g_prims.fetch_add(1, std::memory_order_relaxed);
        g_insts.fetch_add(static_cast<uint64_t>(count), std::memory_order_relaxed);
        if (count >= 512) g_bigBatches.fetch_add(1, std::memory_order_relaxed);
        uint64_t prev = g_maxBatch.load(std::memory_order_relaxed);
        while (static_cast<uint64_t>(count) > prev &&
               !g_maxBatch.compare_exchange_weak(prev, static_cast<uint64_t>(count))) {}
        g_qpcTicks.fetch_add(static_cast<uint64_t>(t1.QuadPart - t0.QuadPart), std::memory_order_relaxed);
    }
    return true;
}

bool Fail(const char* why)
{
    Log("[lumenadd] %s: LumenAddFast not installed", why);
    return false;
}

void WriteAbsJmp(uint8_t* at, const void* target)
{
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(at, jmp, 6);
    memcpy(at + 6, &target, 8);
}

// Emits the stub at g_region:
//   Entry rsp at exe+0x1F978A3 is 16-byte aligned (confirmed in ladd crash-1: 0x4745FFF5E0).
//   sub rsp, 0x20 keeps rsp 16-byte aligned before `call rax` so LumenAddInstancesFast sees rsp%16 == 8.
//   rcx = rsp (entry), rdx = rbp, r8 = r12, r9 = r14
//   sub rsp, 0x20; call LumenAddInstancesFast; add rsp, 0x20
//   test al, al; jnz -> jmp [g_exitAddr]
//   lea rbx, [r12+30h]; mov edx, 1; mov rcx, rbx; call [g_allocOne]; jmp [g_resumeAddr]
void EmitStub(uint8_t* buf)
{
    size_t o = 0;
    auto emit = [&](std::initializer_list<uint8_t> bytes) {
        for (uint8_t b : bytes) buf[o++] = b;
    };
    emit({0x48, 0x89, 0xE1});              // mov rcx, rsp
    emit({0x48, 0x89, 0xEA});              // mov rdx, rbp
    emit({0x4D, 0x89, 0xE0});              // mov r8, r12
    emit({0x4D, 0x89, 0xF1});              // mov r9, r14
    emit({0x48, 0x83, 0xEC, 0x20});        // sub rsp, 20h (entry rsp is 16n -> call pushes 8 -> callee sees 16m+8)
    emit({0x48, 0xB8});                    // mov rax, imm64 (&LumenAddInstancesFast)
    const uint64_t fn = reinterpret_cast<uint64_t>(&LumenAddInstancesFast);
    memcpy(buf + o, &fn, 8); o += 8;
    emit({0xFF, 0xD0});                    // call rax
    emit({0x48, 0x83, 0xC4, 0x20});        // add rsp, 20h
    emit({0x84, 0xC0});                    // test al, al
    emit({0x74, 0x0E});                    // jz +14 (fallback)
    WriteAbsJmp(buf + o, g_exitAddr);      // 14 bytes -> exit (0x1F980D7)
    o += 14;
    // Fallback: displaced instructions
    emit({0x49, 0x8D, 0x5C, 0x24, 0x30});  // lea rbx, [r12+30h]
    emit({0xBA, 0x01, 0x00, 0x00, 0x00});  // mov edx, 1
    emit({0x48, 0x8B, 0xCB});              // mov rcx, rbx
    emit({0x48, 0xB8});                    // mov rax, imm64 (g_allocOne)
    const uint64_t ao = reinterpret_cast<uint64_t>(g_allocOne);
    memcpy(buf + o, &ao, 8); o += 8;
    emit({0xFF, 0xD0});                    // call rax
    WriteAbsJmp(buf + o, g_resumeAddr);    // 14 bytes -> resume (0x1F978B5)
    o += 14;
}

}  // namespace

void LumenAddFastTestFusedBox(const float* inst12, const double* primL2W, const float* srcBox, float* dstBox)
{
    const __m256d b0 = _mm256_loadu_pd(primL2W + 0);
    const __m256d b1 = _mm256_loadu_pd(primL2W + 4);
    const __m256d b2 = _mm256_loadu_pd(primL2W + 8);
    const __m256d b3 = _mm256_loadu_pd(primL2W + 12);
    FusedInstanceBoxAvx2(inst12, b0, b1, b2, b3, srcBox, dstBox);
    _mm256_zeroupper();
}

int LumenAddFastTestDiscover(const GameModule& game, uint32_t* entryRva, uint32_t* allocRva)
{
    const auto all = FindAll(game.text, ParsePattern(kLoopEntry));
    if (all.size() != 1) return 0;
    uint8_t* const e = all[0];
    if (e[kBackJumpDelta] != 0x0F || e[kBackJumpDelta + 1] != 0x8C) return 0;
    if (RipTarget(e + kBackJumpDelta, 2, 6) != e) return 0;
    if (e[kJmpToExitDelta] != 0xE9 || RipTarget(e + kJmpToExitDelta, 1, 5) != e + kLoopExitDelta) return 0;
    uint8_t* const alloc = RipTarget(e + kCallAllocOff, 1, 5);
    if (!alloc) return 0;
    if (entryRva) *entryRva = static_cast<uint32_t>(e - game.base);
    if (allocRva) *allocRva = static_cast<uint32_t>(alloc - game.base);
    return 1;
}

bool InstallLumenAddFast(bool beforeGameCode, int mode)
{
    if (g_installed) return true;
    if (!mode) return false;
    if (!beforeGameCode) return Fail("only at start-up");
    if (!CpuHasAvx2()) return Fail("CPU/OS lacks AVX2");

    const auto& game = Game();
    uint32_t entryRva = 0, allocRva = 0;
    if (!LumenAddFastTestDiscover(game, &entryRva, &allocRva)) return Fail("loop entry or targets did not match");

    uint8_t* const e = game.base + entryRva;
    uint8_t* const alloc = game.base + allocRva;
    g_allocOne = alloc;
    g_resumeAddr = e + kResumeOff;
    g_exitAddr = e + kLoopExitDelta;
    g_resizeGrow = reinterpret_cast<ResizeGrowFn>(RipTarget(e + kResizeGrowDelta, 1, 5));
    g_free = reinterpret_cast<FreeFn>(RipTarget(e + kFreeDelta, 1, 5));
    g_bitAdd = reinterpret_cast<BitAddFn>(RipTarget(e + kBitAddDelta, 1, 5));
    g_bitSet = reinterpret_cast<BitSetFn>(RipTarget(e + kBitSetDelta, 1, 5));
    g_intGrow = reinterpret_cast<IntGrowFn>(RipTarget(e + kIntGrowDelta, 1, 5));
    g_getBounds = reinterpret_cast<GetBoundsFn>(RipTarget(e + kBoundsFnDelta, 1, 5));
    g_consolidate = reinterpret_cast<ConsolidateFn>(RipTarget(alloc + kConsolidateCallOff, 1, 5));
    if (!g_resizeGrow || !g_free || !g_bitAdd || !g_bitSet || !g_intGrow || !g_getBounds || !g_consolidate)
        return Fail("failed to decode helper call targets");

    g_region = AllocNearGame(128);
    if (!g_region) return Fail("no memory near the game");
    EmitStub(g_region);
    DWORD old = 0;
    if (!VirtualProtect(g_region, 128, PAGE_EXECUTE_READ, &old)) {
        FreeOwnCode(g_region);
        g_region = nullptr;
        return Fail("trampoline protection");
    }
    FlushInstructionCache(GetCurrentProcess(), g_region, 128);

    const int64_t rel = g_region - (e + 5);
    if (rel != static_cast<int32_t>(rel)) {
        FreeOwnCode(g_region);
        g_region = nullptr;
        return Fail("stub out of reach");
    }
    uint8_t j[5] = {0xE9};
    const int32_t r32 = static_cast<int32_t>(rel);
    memcpy(j + 1, &r32, 4);
    if (!WriteCode(e, j)) {
        FreeOwnCode(g_region);
        g_region = nullptr;
        return Fail("entry patch failed");
    }

    g_stats = (mode == 2);
    g_installed = true;
    Log("[lumenadd] LumenAddFast mode %d installed at exe+0x%X (exit 0x%X, alloc 0x%X)",
        mode, entryRva, static_cast<unsigned>(g_exitAddr - game.base), allocRva);
    return true;
}

void LogLumenAddFastStats()
{
    if (!g_installed || !g_stats) return;
    const uint64_t p = g_prims.exchange(0, std::memory_order_relaxed);
    const uint64_t n = g_insts.exchange(0, std::memory_order_relaxed);
    const uint64_t big = g_bigBatches.exchange(0, std::memory_order_relaxed);
    const uint64_t mx = g_maxBatch.exchange(0, std::memory_order_relaxed);
    const uint64_t tk = g_qpcTicks.exchange(0, std::memory_order_relaxed);
    if (!p) return;
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const double ms = tk * 1000.0 / freq.QuadPart;
    Log("[lumenadd] since last report: %llu primitives, %llu instances, %llu batches>=512, maxBatch=%llu, total=%.2f ms",
        static_cast<unsigned long long>(p), static_cast<unsigned long long>(n),
        static_cast<unsigned long long>(big), static_cast<unsigned long long>(mx), ms);
}

}  // namespace opf
