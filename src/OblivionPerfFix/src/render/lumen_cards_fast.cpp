// LumenCardsFast ([Fixes] LumenCardsFast=0): accelerates two hot loops inside
// UpdateLumenMeshCards (exe+0x1F41AA0) when LumenCardsNarrow falls through to stock:
//   1. Instance-to-mesh-card mapping loop (exe+0x1F42820..0x1F4289E):
//      Stock calls imported memcpy (exe+0x6BFC458 -> VCRUNTIME140.dll+0x1B360) for EVERY
//      4-byte integer, reloads the primitive's group array & upload count every iteration,
//      and multiplies count * stride every iteration. Replaced with hoisted pointers,
//      direct int32 stores, split un-clamped/clamped loops, and one upload-count store.
//   2. Primitive-group upload loop (exe+0x1F41EF0..0x1F42078):
//      Stock computes 32-byte scatter entries with scalar center/extent SSE, dead stack
//      spills, per-element count reloads, and imul. Replaced with hoisted pointers and
//      exact-order SSE packed math (no FMA) writing two 16-byte stores per group.
//
// Safe coexistence with LumenCardsNarrow:
//   LumenCardsNarrow only patches 0x1F4273B (site) and 0x1F428CC (upload call), and reads
//   0x1F42820 during start-up discovery. Install LumenCardsFast *after* InstallLumenCardsNarrow.
//
// 100% bit-identical output (same index order, bounds checks, duplicates, clamp, -1 sentinel,
// and exact IEEE-754 float ops). Opt-in default 0. Mode 1: on. Mode 2: on with stats logged.
#include "common.h"

#include <immintrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace opf {
namespace {

// Mapping loop entry at exe+0x1F42820 (7 bytes displaced: mov eax, [r14+128h])
constexpr char kMapLoop[] =
    "41 8B 86 28 01 00 00 85 C0 7E 33 FF C8 49 8D 96 18 01 00 00 48 8B 4A 08 3B D8 0F 4C C3 "
    "48 85 C9 48 98 48 0F 45 D1 48 63 04 82 48 8D 0C 80 48 8B 87 B0 01 00 00 48 03 C9 8B 54 C8 1C";
constexpr size_t kMapExitDelta = 0x1F428A0 - 0x1F42820;    // 0x80
constexpr size_t kMapBackJumpDelta = 0x1F4289E - 0x1F42820; // 0x7E
constexpr size_t kMapResumeOff = 7;

// Primitive-group upload loop entry at exe+0x1F41EF0 (10 bytes displaced)
constexpr char kGroupLoop[] =
    "4D 63 02 44 3B 87 B8 01 00 00 0F 8D 71 01 00 00 44 3B 87 D8 01 00 00 7D 44 "
    "4C 8D 8F C0 01 00 00 49 8B 41 10";
constexpr size_t kGroupExitDelta = 0x1F4207E - 0x1F41EF0;     // 0x18E
constexpr size_t kGroupBackJumpDelta = 0x1F42078 - 0x1F41EF0; // 0x188
constexpr size_t kGroupResumeOff = 10;

struct UploadBufRaw {
    int32_t* scatter;   // +0x00
    uint8_t* upload;    // +0x08
    int32_t num;        // +0x10
    int32_t max;        // +0x14
    int32_t stride;     // +0x18
};

bool g_installed = false;
bool g_stats = false;
uint8_t* g_mapStub = nullptr;
uint8_t* g_groupStub = nullptr;
uint8_t* g_mapResume = nullptr;
uint8_t* g_mapExit = nullptr;
uint8_t* g_groupResume = nullptr;
uint8_t* g_groupExit = nullptr;

std::atomic<uint64_t> g_mapPrims{0}, g_mapInsts{0}, g_groupCalls{0}, g_groupItems{0};

inline void PackGroupEntry(const uint8_t* __restrict grp, int32_t idx, int32_t* __restrict scatterSlot,
                           uint8_t* __restrict uploadSlot, __m128 half)
{
    const float* const box = reinterpret_cast<const float*>(grp + 0x24);
    const __m128 bmin = _mm_set_ps(0.0f, box[2], box[1], box[0]);
    const __m128 bmax = _mm_set_ps(0.0f, box[5], box[4], box[3]);
    const __m128 center = _mm_mul_ps(_mm_add_ps(bmax, bmin), half);
    const __m128 extent = _mm_mul_ps(_mm_sub_ps(bmax, bmin), half);

    const int32_t mc = *reinterpret_cast<const int32_t*>(grp + 0x1C);
    const int32_t outMc = (mc >= 0) ? mc : -1;
    const uint32_t flags = (grp[0x44] != 0 ? 1u : 0u) |
                           (grp[0x45] != 0 ? 2u : 0u) |
                           (grp[0x46] != 0 ? 4u : 0u) |
                           (grp[0x47] != 0 ? 8u : 0u);

    *scatterSlot = idx;
    __m128 out0 = _mm_castsi128_ps(_mm_insert_epi32(_mm_castps_si128(center), outMc, 3));
    __m128 out1 = _mm_castsi128_ps(_mm_insert_epi32(_mm_castps_si128(extent), static_cast<int32_t>(flags), 3));
    _mm_store_ps(reinterpret_cast<float*>(uploadSlot), out0);
    _mm_store_ps(reinterpret_cast<float*>(uploadSlot + 16), out1);
}

bool LumenCardsMapFast(uint8_t* primInfo, uint8_t* lsd, uint8_t* uploadBufPtr, uint8_t* rspEntry)
{
    auto* up = reinterpret_cast<UploadBufRaw*>(uploadBufPtr);
    if (up->stride != 4) return false;

    const int32_t mapLimit = *reinterpret_cast<const int32_t*>(rspEntry + 0x60);
    const int32_t instOffset = *reinterpret_cast<const int32_t*>(primInfo + 0x238);
    const int32_t instCount = *reinterpret_cast<const int32_t*>(primInfo + 0x23C);
    if (instCount <= 0) return true;

    const int32_t avail = mapLimit - instOffset;
    const int32_t limit = (avail < instCount) ? avail : instCount;
    if (limit <= 0) return true;

    const int32_t oldNum = up->num;
    int32_t* __restrict dstScatter = up->scatter + oldNum;
    int32_t* __restrict dstUpload = reinterpret_cast<int32_t*>(up->upload) + oldNum;

    const int32_t groupNum = *reinterpret_cast<const int32_t*>(primInfo + 0x128);
    if (groupNum <= 0) {
        for (int32_t k = 0; k < limit; ++k) {
            dstScatter[k] = instOffset + k;
            dstUpload[k] = -1;
        }
    } else {
        uint8_t* const sec = *reinterpret_cast<uint8_t* const*>(primInfo + 0x120);
        const int32_t* const groupIds = reinterpret_cast<const int32_t*>(sec ? sec : (primInfo + 0x118));
        const uint8_t* const groupsBase = *reinterpret_cast<uint8_t* const*>(lsd + 0x1B0);

        const int32_t direct = (limit < groupNum) ? limit : groupNum;
        for (int32_t k = 0; k < direct; ++k) {
            const int64_t gi = groupIds[k];
            dstScatter[k] = instOffset + k;
            dstUpload[k] = *reinterpret_cast<const int32_t*>(groupsBase + gi * 80 + 0x1C);
        }
        if (limit > groupNum) {
            const int64_t lastGi = groupIds[groupNum - 1];
            const int32_t tailVal = *reinterpret_cast<const int32_t*>(groupsBase + lastGi * 80 + 0x1C);
            for (int32_t k = groupNum; k < limit; ++k) {
                dstScatter[k] = instOffset + k;
                dstUpload[k] = tailVal;
            }
        }
    }

    up->num = oldNum + limit;
    if (g_stats) {
        g_mapPrims.fetch_add(1, std::memory_order_relaxed);
        g_mapInsts.fetch_add(static_cast<uint64_t>(limit), std::memory_order_relaxed);
    }
    return true;
}

bool LumenGroupUploadFast(const int32_t* cur, const int32_t* end, uint8_t* lsd, uint8_t* uploadBufPtr, uint8_t* rbpEntry)
{
    auto* up = reinterpret_cast<UploadBufRaw*>(uploadBufPtr);
    if (up->stride != 32 || cur >= end) return false;

    const uint8_t* const groupsData = *reinterpret_cast<uint8_t* const*>(lsd + 0x1B0);
    const int32_t groupsNum = *reinterpret_cast<const int32_t*>(lsd + 0x1B8);
    const uint32_t* const bitsSec = *reinterpret_cast<uint32_t* const*>(lsd + 0x1D0);
    const uint32_t* const bits = bitsSec ? bitsSec : reinterpret_cast<const uint32_t*>(lsd + 0x1C0);
    const int32_t bitsNum = *reinterpret_cast<const int32_t*>(lsd + 0x1D8);
    const uint8_t* const defGrp = rbpEntry - 0x60;

    int32_t* __restrict scatter = up->scatter;
    uint8_t* __restrict upload = up->upload;
    int32_t outNum = up->num;
    const __m128 half = _mm_set1_ps(0.5f);

    uint64_t wrote = 0;
    for (const int32_t* p = cur; p < end; ++p) {
        const int32_t idx = *p;
        if (idx >= groupsNum) continue;
        const bool alloc = (idx >= 0 && idx < bitsNum &&
                            ((bits[static_cast<uint32_t>(idx) >> 5] >> (idx & 31)) & 1u) != 0);
        const uint8_t* const grp = alloc ? (groupsData + static_cast<int64_t>(idx) * 80) : defGrp;
        PackGroupEntry(grp, idx, scatter + outNum, upload + static_cast<size_t>(outNum) * 32, half);
        ++outNum;
        ++wrote;
    }
    up->num = outNum;

    if (g_stats) {
        g_groupCalls.fetch_add(1, std::memory_order_relaxed);
        g_groupItems.fetch_add(wrote, std::memory_order_relaxed);
    }
    return true;
}

void WriteAbsJmp(uint8_t* at, const void* target)
{
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(at, jmp, 6);
    memcpy(at + 6, &target, 8);
}

// Entry rsp at exe+0x1F42820 is 16-byte aligned (0x1F41AA0 pushes 7 regs + sub 0x270 = 0x2A8).
void EmitMapStub(uint8_t* buf)
{
    size_t o = 0;
    auto emit = [&](std::initializer_list<uint8_t> bytes) {
        for (uint8_t b : bytes) buf[o++] = b;
    };
    emit({0x49, 0x89, 0xE1});              // mov r9, rsp
    emit({0x4C, 0x89, 0xF1});              // mov rcx, r14
    emit({0x48, 0x89, 0xFA});              // mov rdx, rdi
    emit({0x49, 0x89, 0xF0});              // mov r8, rsi
    emit({0x48, 0x83, 0xEC, 0x20});        // sub rsp, 20h
    emit({0x48, 0xB8});                    // mov rax, &LumenCardsMapFast
    const uint64_t fn = reinterpret_cast<uint64_t>(&LumenCardsMapFast);
    memcpy(buf + o, &fn, 8); o += 8;
    emit({0xFF, 0xD0});                    // call rax
    emit({0x48, 0x83, 0xC4, 0x20});        // add rsp, 20h
    emit({0x84, 0xC0});                    // test al, al
    emit({0x74, 0x0E});                    // jz +14 (fallback)
    WriteAbsJmp(buf + o, g_mapExit);       // 14 bytes -> 0x1F428A0
    o += 14;
    // Fallback: displaced mov eax, [r14+128h]
    emit({0x41, 0x8B, 0x86, 0x28, 0x01, 0x00, 0x00});
    WriteAbsJmp(buf + o, g_mapResume);     // 14 bytes -> 0x1F42827
}

// Entry rsp at exe+0x1F41EF0 is 16-byte aligned; preserve volatile r10/r11 and restore xmm4=0.5f on fallback.
void EmitGroupStub(uint8_t* buf)
{
    size_t o = 0;
    auto emit = [&](std::initializer_list<uint8_t> bytes) {
        for (uint8_t b : bytes) buf[o++] = b;
    };
    emit({0x41, 0x52});                    // push r10
    emit({0x41, 0x53});                    // push r11 (still 16-byte aligned)
    emit({0x4C, 0x89, 0xD1});              // mov rcx, r10
    emit({0x4C, 0x89, 0xDA});              // mov rdx, r11
    emit({0x49, 0x89, 0xF8});              // mov r8, rdi
    emit({0x49, 0x89, 0xD9});              // mov r9, rbx
    emit({0x48, 0x83, 0xEC, 0x30});        // sub rsp, 30h (shadow + 5th arg, aligned)
    emit({0x48, 0x89, 0x6C, 0x24, 0x20});  // mov [rsp+20h], rbp
    emit({0x48, 0xB8});                    // mov rax, &LumenGroupUploadFast
    const uint64_t fn = reinterpret_cast<uint64_t>(&LumenGroupUploadFast);
    memcpy(buf + o, &fn, 8); o += 8;
    emit({0xFF, 0xD0});                    // call rax
    emit({0x48, 0x83, 0xC4, 0x30});        // add rsp, 30h
    emit({0x41, 0x5B});                    // pop r11
    emit({0x41, 0x5A});                    // pop r10
    emit({0x84, 0xC0});                    // test al, al
    emit({0x74, 0x0E});                    // jz +14 (fallback)
    WriteAbsJmp(buf + o, g_groupExit);     // 14 bytes -> 0x1F4207E
    o += 14;
    // Fallback: reload xmm4=0.5f and run displaced instructions
    emit({0xB8, 0x00, 0x00, 0x00, 0x3F});  // mov eax, 0x3F000000 (0.5f)
    emit({0x66, 0x0F, 0x6E, 0xE0});        // movd xmm4, eax
    emit({0x4D, 0x63, 0x02});              // movsxd r8, [r10]
    emit({0x44, 0x3B, 0x87, 0xB8, 0x01, 0x00, 0x00});  // cmp r8d, [rdi+1B8h]
    WriteAbsJmp(buf + o, g_groupResume);   // 14 bytes -> 0x1F41EFA
}

bool Fail(const char* why)
{
    Log("[lumencards] %s: LumenCardsFast not installed", why);
    return false;
}

bool PatchJump(uint8_t* site, size_t siteLen, uint8_t* stub)
{
    const int64_t rel = stub - (site + 5);
    if (rel != static_cast<int32_t>(rel)) return false;
    uint8_t buf[16];
    memset(buf, 0x90, siteLen);
    buf[0] = 0xE9;
    const int32_t r32 = static_cast<int32_t>(rel);
    memcpy(buf + 1, &r32, 4);
    return WriteCode(site, std::span<const uint8_t>(buf, siteLen));
}

}  // namespace

void LumenCardsFastTestPackGroup(const uint8_t* grp, int32_t idx, int32_t* scatterSlot, uint8_t* uploadSlot)
{
    PackGroupEntry(grp, idx, scatterSlot, uploadSlot, _mm_set1_ps(0.5f));
}

int LumenCardsFastTestDiscover(const GameModule& game, uint32_t* mapRva, uint32_t* groupRva)
{
    const auto maps = FindAll(game.text, ParsePattern(kMapLoop));
    const auto groups = FindAll(game.text, ParsePattern(kGroupLoop));
    if (maps.size() != 1 || groups.size() != 1) return 0;

    uint8_t* const m = maps[0];
    uint8_t* const g = groups[0];
    if (m[kMapBackJumpDelta] != 0x7C || static_cast<int8_t>(m[kMapBackJumpDelta + 1]) != -0x80) return 0;
    if (g[kGroupBackJumpDelta] != 0x0F || g[kGroupBackJumpDelta + 1] != 0x85) return 0;
    if (RipTarget(g + kGroupBackJumpDelta, 2, 6) != g) return 0;
    if (mapRva) *mapRva = static_cast<uint32_t>(m - game.base);
    if (groupRva) *groupRva = static_cast<uint32_t>(g - game.base);
    return 1;
}

bool InstallLumenCardsFast(bool beforeGameCode, int mode)
{
    if (g_installed) return true;
    if (!mode) return false;
    if (!beforeGameCode) return Fail("only at start-up");

    const auto& game = Game();
    uint32_t mapRva = 0, groupRva = 0;
    if (!LumenCardsFastTestDiscover(game, &mapRva, &groupRva))
        return Fail("UpdateLumenMeshCards loops did not match");

    uint8_t* const m = game.base + mapRva;
    uint8_t* const g = game.base + groupRva;
    g_mapResume = m + kMapResumeOff;
    g_mapExit = m + kMapExitDelta;
    g_groupResume = g + kGroupResumeOff;
    g_groupExit = g + kGroupExitDelta;

    g_mapStub = AllocNearGame(128);
    g_groupStub = AllocNearGame(128);
    if (!g_mapStub || !g_groupStub) {
        if (g_mapStub) { FreeOwnCode(g_mapStub); g_mapStub = nullptr; }
        if (g_groupStub) { FreeOwnCode(g_groupStub); g_groupStub = nullptr; }
        return Fail("no memory near the game");
    }
    EmitMapStub(g_mapStub);
    EmitGroupStub(g_groupStub);

    DWORD old = 0;
    if (!VirtualProtect(g_mapStub, 128, PAGE_EXECUTE_READ, &old) ||
        !VirtualProtect(g_groupStub, 128, PAGE_EXECUTE_READ, &old)) {
        FreeOwnCode(g_mapStub); g_mapStub = nullptr;
        FreeOwnCode(g_groupStub); g_groupStub = nullptr;
        return Fail("trampoline protection");
    }
    FlushInstructionCache(GetCurrentProcess(), g_mapStub, 128);
    FlushInstructionCache(GetCurrentProcess(), g_groupStub, 128);

    if (!PatchJump(m, kMapResumeOff, g_mapStub)) return Fail("mapping loop patch failed");
    if (!PatchJump(g, kGroupResumeOff, g_groupStub)) return Fail("group loop patch failed");

    g_stats = (mode == 2);
    g_installed = true;
    Log("[lumencards] LumenCardsFast mode %d installed (map exe+0x%X, group exe+0x%X)", mode, mapRva, groupRva);
    return true;
}

void LogLumenCardsFastStats()
{
    if (!g_installed || !g_stats) return;
    const uint64_t mp = g_mapPrims.exchange(0, std::memory_order_relaxed);
    const uint64_t mi = g_mapInsts.exchange(0, std::memory_order_relaxed);
    const uint64_t gc = g_groupCalls.exchange(0, std::memory_order_relaxed);
    const uint64_t gi = g_groupItems.exchange(0, std::memory_order_relaxed);
    if (!mp && !gc) return;
    Log("[lumencards] since last report: map %llu prims / %llu insts, group %llu calls / %llu items",
        static_cast<unsigned long long>(mp), static_cast<unsigned long long>(mi),
        static_cast<unsigned long long>(gc), static_cast<unsigned long long>(gi));
}

}  // namespace opf
