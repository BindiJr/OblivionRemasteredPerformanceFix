// GpuScenePackFast ([Fixes] GpuScenePackFast=0): bit-exact SSE2 replacement for the hot instance
// transform compression routine called inside FGPUScene::UploadGeneral (exe+0x1DEBFF0 -> 0x1DEC8F3
// -> 0x328C0E0 -> 0x328C4E6 -> 0x328C550 in build 19115871).
//
// Found in the west-gate trace (otrace-20261219-201818-full): during the worst visible 55.29 ms
// transition, 49 of 60 samples across the five other workers were GPUScene uploads under 0x328C0E0,
// with 111 of 168 matched-door samples directly inside 0x328C550. Stock 0x328C550 uses a 280-byte
// stack frame, security cookie, 10 saved XMM registers, 3 serial sqrtss, 5 serial divss, and 7
// serial cvtss2si with repeated stack spills.
//
// This replacement hooks only the E8 call at exe+0x328C4E6 (4-byte rel32 redirect via a near-game
// trampoline, transactional on failure), packs the 3 row normalizations in one sqrtps/divps, packs
// the octahedral and tangent denominators in one divps, packs the integer conversions with SSE2, and
// avoids stack cookie / callee-saved XMM saves. No FMA, no approximate reciprocals. Falls back to
// stock when the platform lacks compressed transforms or on non-finite / zero / subnormal / extreme
// exponent inputs.
//
// Opt-in default 0. Mode 1: on. Mode 2: proof mode (runs both stock and fast, compares all 46
// deterministic output bytes, logs counts and any mismatch).
#include "common.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

namespace opf {
namespace {

using PackFn = void (*)(uint8_t* out, uint32_t a1, uint32_t a2, uint32_t flags,
                        float a5, uint32_t a6, float a7, const float* src);

// Unique call site inside exe+0x328C0E0 calling exe+0x328C550 (E8 at +34).
constexpr char kCallSite[] =
    "8B 85 28 01 00 00 44 8B C7 F3 0F 11 44 24 30 8B D6 89 44 24 28 49 8B CE "
    "8B 85 20 01 00 00 89 44 24 20 E8 ?? ?? ?? ?? 48 8B 4D 30 48 33 CC";
constexpr size_t kCallOff = 34;

// Prologue of exe+0x328C550.
constexpr char kTargetPrologue[] =
    "48 8B C4 48 81 EC 18 01 00 00 0F 29 70 E8 0F 29 78 D8 44 0F 29 40 C8 44 0F 29 A8 78 FF FF FF";

// Platform compressed-transform check inside exe+0x328C550 (+0xF0).
constexpr char kPlatformCheck[] =
    "0F B7 05 ?? ?? ?? ?? 48 6B C8 34 48 8D 05 ?? ?? ?? ?? 8B 04 01 C1 E8 02 A8 01 0F 84";
constexpr size_t kPlatformCheckFrom = 0xD0, kPlatformCheckTo = 0x130;

bool g_installed = false;
uint8_t* g_tramp = nullptr;
PackFn g_orig = nullptr;
const uint16_t* g_shaderPlatform = nullptr;
const uint8_t* g_platformInfo = nullptr;
std::atomic<bool> g_proof{false};
std::atomic<uint64_t> g_calls{0}, g_fast{0}, g_fallback{0}, g_mismatches{0};

inline uint32_t FBits(float f) noexcept
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

inline float BitsF(uint32_t u) noexcept
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

inline bool IsNormalOrZeroFinite(float f) noexcept
{
    const uint32_t b = FBits(f) & 0x7F800000u;
    return b != 0x7F800000u;
}

// Returns true when fast SSE2 path produced the 46 deterministic output bytes (preserving out+0x16..0x17).
// Returns false if input should fall back to stock.
bool PackFastImpl(uint8_t* out, uint32_t a1, uint32_t a2, uint32_t flags,
                  float a5, uint32_t a6, float a7, const float* m) noexcept
{
    // Exact check of stock platform bit (GPlatformInfo[GMaxRHIShaderPlatform * 0x34] >> 2) & 1.
    if (g_shaderPlatform && g_platformInfo) {
        const uint32_t plat = *g_shaderPlatform;
        uint32_t pflags = 0;
        memcpy(&pflags, g_platformInfo + static_cast<size_t>(plat) * 0x34u, 4);
        if (((pflags >> 2) & 1u) == 0u) return false;
    }

    // Fast finiteness check on the 3x3 basis.
    for (int i = 0; i < 9; ++i) {
        if (!IsNormalOrZeroFinite(m[i])) return false;
    }

    // Row lengths squared: 3 parallel lanes (x=row0, y=row1, z=row2, w=1.0).
    const float r0x = m[0], r0y = m[1], r0z = m[2];
    const float r1x = m[3], r1y = m[4], r1z = m[5];
    const float r2x = m[6], r2y = m[7], r2z = m[8];

    const __m128 vx = _mm_set_ps(1.0f, r2x, r1x, r0x);
    const __m128 vy = _mm_set_ps(0.0f, r2y, r1y, r0y);
    const __m128 vz = _mm_set_ps(0.0f, r2z, r1z, r0z);
    const __m128 dot = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vx, vx), _mm_mul_ps(vy, vy)), _mm_mul_ps(vz, vz));
    const __m128 lensV = _mm_sqrt_ps(dot);
    alignas(16) float lens[4];
    _mm_store_ps(lens, lensV);

    // Zero or subnormal row length: let stock handle edge cases identically.
    if ((FBits(lens[0]) & 0x7F800000u) == 0u || (FBits(lens[1]) & 0x7F800000u) == 0u ||
        (FBits(lens[2]) & 0x7F800000u) == 0u) {
        return false;
    }

    // One packed divps for all three inverse row lengths.
    const __m128 oneV = _mm_set1_ps(1.0f);
    const __m128 invV = _mm_div_ps(oneV, lensV);
    alignas(16) float inv[4];
    _mm_store_ps(inv, invV);

    // Determinant in exact stock order (0x14328C597..0x14328C610).
    const float c0 = r1y * r2z - r1z * r2y;
    const float c1 = r0y * r2z - r0z * r2y;
    const float c2 = r0y * r1z - r0z * r1y;
    const float det = (c0 * r0x - c1 * r1x) + c2 * r2x;
    const uint32_t bit = (det >= 0.0f) ? (flags & ~1u) : (flags | 1u);

    // Normalized rows (exact mul order).
    const float inv0 = inv[0], inv1 = inv[1], inv2 = inv[2];
    const float xx = r0x * inv0, xy = r0y * inv0, xz = r0z * inv0;
    const float yx = r1x * inv1, yy = r1y * inv1, yz = r1z * inv1;
    float zx = r2x * inv2, zy = r2y * inv2, zz = r2z * inv2;
    float len0 = lens[0], len1 = lens[1], len2 = lens[2];

    if (zz < 0.0f) {
        zx = -zx; zy = -zy; zz = -zz;
        len2 = -len2;
    }

    // Exact stock L1 norm and Z+1 denominators in ONE packed divps.
    const float l1 = (fabsf(zy) + fabsf(zx)) + fabsf(zz);
    const float zp1 = zz + 1.0f;
    if (l1 == 0.0f || zp1 == 0.0f || !IsNormalOrZeroFinite(l1) || !IsNormalOrZeroFinite(zp1)) return false;
    alignas(16) float den[4];
    _mm_store_ps(den, _mm_div_ps(oneV, _mm_set_ps(1.0f, 1.0f, zp1, l1)));
    const float invL1 = den[0];
    const float invZp1 = den[1];

    const float oct0 = (zy + zx) * invL1;
    const float oct1 = (zx - zy) * invL1;

    const float bxy = (zy * zx) * invZp1;
    // Exact stock order (0x14328C86A..0x14328C8CE): xmm15 = tx uses xx, xmm13 = ty uses xy.
    const float tx = ((1.0f - (zx * zx) * invZp1) * xx) - (bxy * xy) - (zx * xz);
    const float ty = ((1.0f - (zy * zy) * invZp1) * xy) - (bxy * xx) - (zy * xz);

    const bool swap = fabsf(ty) > fabsf(tx);
    const float pivot = swap ? ty : tx;
    const float saved = swap ? tx : ty;
    const float sPivot = (pivot >= 0.0f) ? 1.0f : -1.0f;
    len0 = len0 * sPivot;
    const float txMinor = sPivot * saved;

    // Handedness (0x14328C908..0x14328C995). Note len1 tracks BOTH sPivot and sHand!
    const float cx = xx * zz - xz * zx;
    const float cy = xz * zy - xy * zz;
    const float cz = xy * zx - xx * zy;
    const float hand = (cx * yy + cy * yx) + cz * yz;
    const float sHand = (hand < 0.0f) ? -sPivot : sPivot;
    len1 = sHand * len1;

    // Scale exponent (0x14328CA20..0x14328CAA2).
    float maxS = fabsf(len1);
    const float aLen0 = fabsf(len0);
    const float aLen2 = fabsf(len2);
    if (aLen0 > maxS) maxS = aLen0;
    if (aLen2 > maxS) maxS = aLen2;
    const uint32_t rawExp = (FBits(maxS) >> 23) & 0xFFu;
    if (rawExp == 0u || rawExp >= 254u) return false;
    uint16_t exp = static_cast<uint16_t>(rawExp + 1u);
    const uint32_t invPowBits = (static_cast<uint32_t>(13 - static_cast<int32_t>(exp)) << 23) & 0x7F800000u;
    float invPow = BitsF(invPowBits);
    const float half = 0.5f;
    const float testM = maxS * invPow;
    const int testI = _mm_cvtss_si32(_mm_set_ss((testM + testM) + half));
    if ((testI & ~1) == 0x10000) {
        ++exp;
        invPow *= half;
    }

    // Pack oct0, oct1, len0, len1 in one vector pipeline + len2, txMinor.
    constexpr float kRot = 32767.0f;         // 0x46FFFE00
    constexpr float kTx = 46338.12109375f;   // 0x4735021F
    const __m128 vals = _mm_set_ps(len1, len0, oct1, oct0);
    const __m128 sc = _mm_set_ps(invPow, invPow, kRot, kRot);
    const __m128 p = _mm_mul_ps(vals, sc);
    const __m128 halfV = _mm_set1_ps(half);
    const __m128i qi = _mm_cvtps_epi32(_mm_add_ps(_mm_add_ps(p, p), halfV));
    alignas(16) int32_t q[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(q), _mm_srai_epi32(qi, 1));

    const float p2 = len2 * invPow;
    const int32_t q2 = _mm_cvtss_si32(_mm_set_ss((p2 + p2) + half)) >> 1;
    const int32_t qTx = _mm_cvtss_si32(_mm_set_ss((txMinor * kTx) + half)) >> 1;

    const uint16_t w0 = static_cast<uint16_t>(q[0] + 0x8000);
    const uint16_t w1 = static_cast<uint16_t>(q[1] + 0x8000);
    const uint16_t w2 = static_cast<uint16_t>(((qTx - 0x4000) & 0x7FFF) | (swap ? 0x8000u : 0u));
    const uint16_t w3 = static_cast<uint16_t>(q[2] + 0x8000);
    const uint16_t w4 = static_cast<uint16_t>(q[3] + 0x8000);
    const uint16_t w5 = static_cast<uint16_t>(q2 + 0x8000);

    // Header (0x00..0x0F).
    const uint32_t h0 = (bit << 20) | a1;
    const uint32_t h1 = (a6 << 24) | a2;
    memcpy(out + 0x00, &h0, 4);
    memcpy(out + 0x04, &h1, 4);
    memcpy(out + 0x08, &a5, 4);
    memcpy(out + 0x0C, &a7, 4);
    // Compressed rotation + scale (preserving out+0x16..0x17 unwritten by stock).
    memcpy(out + 0x10, &w0, 2);
    memcpy(out + 0x12, &w1, 2);
    memcpy(out + 0x14, &w2, 2);
    memcpy(out + 0x18, &w3, 2);
    memcpy(out + 0x1A, &w4, 2);
    memcpy(out + 0x1C, &w5, 2);
    memcpy(out + 0x1E, &exp, 2);
    // Translation + 1.0f (0x20..0x2F).
    const float one = 1.0f;
    memcpy(out + 0x20, m + 9, 12);
    memcpy(out + 0x2C, &one, 4);
    return true;
}

void PackHook(uint8_t* out, uint32_t a1, uint32_t a2, uint32_t flags,
              float a5, uint32_t a6, float a7, const float* src)
{
    g_calls.fetch_add(1, std::memory_order_relaxed);
    if (g_proof.load(std::memory_order_relaxed)) {
        uint8_t ref[48] = {};
        uint8_t fast[48] = {};
        g_orig(ref, a1, a2, flags, a5, a6, a7, src);
        const bool ok = PackFastImpl(fast, a1, a2, flags, a5, a6, a7, src);
        if (ok) {
            g_fast.fetch_add(1, std::memory_order_relaxed);
            if (memcmp(ref, fast, 0x16) != 0 || memcmp(ref + 0x18, fast + 0x18, 0x18) != 0) {
                const uint64_t mm = g_mismatches.fetch_add(1, std::memory_order_relaxed) + 1;
                if (mm <= 8) {
                    Log("[gpupack] MISMATCH #%llu (flags=0x%X)", static_cast<unsigned long long>(mm), flags);
                }
            }
        } else {
            g_fallback.fetch_add(1, std::memory_order_relaxed);
        }
        memcpy(out, ref, 48);
        return;
    }

    if (PackFastImpl(out, a1, a2, flags, a5, a6, a7, src)) {
        g_fast.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_fallback.fetch_add(1, std::memory_order_relaxed);
    g_orig(out, a1, a2, flags, a5, a6, a7, src);
}

bool Fail(const char* why)
{
    Log("[gpupack] %s: GpuScenePackFast not installed", why);
    return false;
}

void WriteAbsJmp(uint8_t* at, const void* target)
{
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(at, jmp, 6);
    memcpy(at + 6, &target, 8);
}

}  // namespace

int GpuScenePackFastTestDiscover(const GameModule& game, uint32_t* callRva, uint32_t* targetRva,
                                  const uint16_t** shaderPlatform, const uint8_t** platformInfo)
{
    const auto hits = FindAll(game.text, ParsePattern(kCallSite));
    if (hits.size() != 1) return 0;
    uint8_t* const call = hits[0] + kCallOff;
    if (call[0] != 0xE8) return 0;
    uint8_t* const target = RipTarget(call, 1, 5);
    const Pattern pro = ParsePattern(kTargetPrologue);
    if (!target || !game.text.Contains(target) || target + pro.size() > game.text.end || !MatchesAt(target, pro))
        return 0;

    const Pattern chk = ParsePattern(kPlatformCheck);
    const uint8_t* chkAt = nullptr;
    for (size_t off = kPlatformCheckFrom; off + chk.size() <= kPlatformCheckTo; ++off) {
        if (target + off + chk.size() > game.text.end) break;
        if (MatchesAt(target + off, chk)) {
            chkAt = target + off;
            break;
        }
    }
    if (!chkAt) return 0;
    const uint8_t* const plat = RipTarget(const_cast<uint8_t*>(chkAt), 3, 7);
    const uint8_t* const info = RipTarget(const_cast<uint8_t*>(chkAt) + 11, 3, 7);
    if (!plat || !info) return 0;

    if (callRva) *callRva = static_cast<uint32_t>(call - game.base);
    if (targetRva) *targetRva = static_cast<uint32_t>(target - game.base);
    if (shaderPlatform) *shaderPlatform = reinterpret_cast<const uint16_t*>(plat);
    if (platformInfo) *platformInfo = info;
    return 1;
}

bool GpuScenePackFastTestPack(uint8_t* out, uint32_t a1, uint32_t a2, uint32_t flags,
                              float a5, uint32_t a6, float a7, const float* src)
{
    return PackFastImpl(out, a1, a2, flags, a5, a6, a7, src);
}

bool InstallGpuScenePackFast(bool beforeGameCode, int mode)
{
    if (g_installed) return true;
    if (!mode) return false;
    if (!beforeGameCode) return Fail("only at start-up");

    const auto& game = Game();
    uint32_t callRva = 0, targetRva = 0;
    if (!GpuScenePackFastTestDiscover(game, &callRva, &targetRva, &g_shaderPlatform, &g_platformInfo))
        return Fail("GPUScene pack call site did not match");

    g_orig = reinterpret_cast<PackFn>(game.base + targetRva);
    g_tramp = AllocNearGame(16);
    if (!g_tramp) return Fail("no memory near the game");
    WriteAbsJmp(g_tramp, reinterpret_cast<const void*>(&PackHook));
    DWORD old = 0;
    if (!VirtualProtect(g_tramp, 16, PAGE_EXECUTE_READ, &old)) {
        FreeOwnCode(g_tramp);
        g_tramp = nullptr;
        return Fail("trampoline protection");
    }
    FlushInstructionCache(GetCurrentProcess(), g_tramp, 16);

    uint8_t* const callSite = game.base + callRva;
    const int64_t rel = g_tramp - (callSite + 5);
    if (rel != static_cast<int32_t>(rel)) {
        FreeOwnCode(g_tramp);
        g_tramp = nullptr;
        return Fail("call redirect out of range");
    }
    const int32_t r32 = static_cast<int32_t>(rel);
    if (!WriteCode(callSite + 1, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&r32), 4))) {
        FreeOwnCode(g_tramp);
        g_tramp = nullptr;
        return Fail("call redirect write failed");
    }

    g_proof.store(mode == 2, std::memory_order_relaxed);
    g_installed = true;
    Log("[gpupack] GpuScenePackFast mode %d installed (call exe+0x%X -> exe+0x%X)",
        mode, callRva, targetRva);
    return true;
}

void LogGpuScenePackFastStats()
{
    if (!g_installed) return;
    const uint64_t calls = g_calls.exchange(0, std::memory_order_relaxed);
    if (!calls) return;
    const uint64_t fast = g_fast.exchange(0, std::memory_order_relaxed);
    const uint64_t fb = g_fallback.exchange(0, std::memory_order_relaxed);
    const uint64_t mm = g_mismatches.load(std::memory_order_relaxed);
    Log("[gpupack] %llu calls (%llu fast, %llu fallback, %llu mismatches)",
        static_cast<unsigned long long>(calls), static_cast<unsigned long long>(fast),
        static_cast<unsigned long long>(fb), static_cast<unsigned long long>(mm));
}

}  // namespace opf
