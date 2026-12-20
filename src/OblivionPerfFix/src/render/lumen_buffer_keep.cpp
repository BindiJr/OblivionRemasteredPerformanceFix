// LumenBufferKeep ([Fixes] LumenBufferKeep=0): keeps Lumen's four persistent GPU scene buffers
// inside UpdateLumenMeshCards (exe+0x1F41AA0) at their existing capacity instead of shrinking
// and reallocating them on every interior <-> exterior door transition.
//
// Found in ftrace-20261219-162540-full (after LoadingShadowPoolKeep, RT pool retention,
// TransientHeapKeepMB=512, LumenMathAvx2, LumenAddFast, and LumenCardsFast):
//   CreateCommittedResource was 57/163 (35%) of remaining RenderThread 0 samples during fade-ins,
//   with UpdateLumenMeshCards buffer resize/init accounting for 7 samples right inside fade-ins.
//   Both ResizeStructuredBufferIfNeeded (exe+0x270CB10) and ResizeByteAddressBufferIfNeeded
//   (exe+0x270C9A0) compare `requestedBytes == existingBytes` (0x270CBF4) and destroy + recreate
//   the GPU buffer even when the requested size is *smaller*.
//
// Hooked call sites (all inside UpdateLumenMeshCards, exe+0x1F41AA0):
//   0: exe+0x1F41E03 -> ResizeStructuredBufferIfNeeded ("Lumen.PrimitiveGroup", 16-byte struct)
//   1: exe+0x1F420C8 -> ResizeStructuredBufferIfNeeded ("Lumen.MeshCards", 16-byte struct)
//   2: exe+0x1F42449 -> ResizeStructuredBufferIfNeeded ("Lumen.Heightfield", 16-byte struct)
//   3: exe+0x1F426E7 -> ResizeByteAddressBufferIfNeeded ("Lumen.SceneInstanceIndexToMeshCardsIndexBuffer", 4-byte)
//
// Note on site 3: [rsp+60h] stores the element count *before* the call, so raising r8d passed to
// ResizeByteAddressBufferIfNeeded leaves all CPU bounds checks untouched.
//
// 100% bit-identical: shaders index by explicit element counts, never buffer capacity.
// Respects MemoryRelief (passes through exact requested size when short on RAM/commit/VRAM).
// Opt-in default 0. Mode 1: on. Mode 2: on with reuse/MB stats logged.
#include "common.h"

#include <atomic>
#include <cstdint>
#include <cstring>

namespace opf {
namespace {

using ResizeFn = void* (*)(void* graphBuilder, void** outPooledBuffer, uint32_t numBytes, const wchar_t* name);

// Unique byte patterns anchored right around each E8 call inside UpdateLumenMeshCards.
constexpr char kSite0[] = "48 8D 97 B8 02 00 00 03 C0 4C 8D 0D ?? ?? ?? ?? 41 8B CC 45 8B C4 0F 45 C8 FF C9 48 8D 04 4D 01 00 00 00 48 0F BD C8 41 D3 E0 49 8B CE 41 C1 E0 04 E8";
constexpr size_t kSite0Call = 49;
constexpr char kSite1[] = "48 8D 97 B8 04 00 00 45 8B C4 4C 8D 0D ?? ?? ?? ?? 8D 0C 40 41 8B C4 03 C9 0F 45 C1 FF C8 48 8D 04 45 01 00 00 00 48 0F BD C8 41 D3 E0 49 8B CE 41 C1 E0 04 E8";
constexpr size_t kSite1Call = 52;
constexpr char kSite2[] = "48 8D 97 30 06 00 00 45 8B C4 4C 8D 0D ?? ?? ?? ?? 8D 0C 40 41 8B C4 85 C9 0F 45 C1 FF C8 48 8D 04 45 01 00 00 00 48 0F BD C8 41 D3 E0 49 8B CE 41 C1 E0 04 E8";
constexpr size_t kSite2Call = 52;
constexpr char kSite3[] = "48 8D 97 A0 06 00 00 4C 8B 7C 24 70 4C 8D 0D ?? ?? ?? ?? 85 C0 41 8B CC 45 8B C6 0F 45 C8 FF C9 48 8D 04 4D 01 00 00 00 48 0F BD C8 B8 00 04 00 00 41 D3 E4 49 8B CF 44 3B E0 41 0F 47 C4 44 0F AF C0 89 44 24 60 E8";
constexpr size_t kSite3Call = 70;

constexpr uint64_t kMaxKeepBytes = 512ull * 1024 * 1024;  // safety ceiling per buffer (never exceed game's own peak)
constexpr uint32_t kMinWorldBytes = 16u * 1024;            // ignore tiny/empty/preview scenes before jumping to peak

const char* const kNames[4] = {"PrimitiveGroup", "MeshCards", "Heightfield", "InstanceToMeshCards"};

bool g_installed = false;
uint8_t* g_tramp = nullptr;
std::atomic<bool> g_stats{false};
std::atomic<bool> g_allow{true};
ResizeFn g_origStruct = nullptr;
ResizeFn g_origByte = nullptr;

std::atomic<uint64_t> g_peakBytes[4]{};
std::atomic<uint64_t> g_calls[4]{}, g_kept[4]{}, g_jumped[4]{}, g_grown[4]{}, g_keptBytes[4]{};

uint64_t ExistingBytes(void** outPooledBuffer, uint32_t alignBytes)
{
    if (!outPooledBuffer || alignBytes == 0) return 0;
    uint32_t bpe = 0, num = 0;
    __try {
        const uint8_t* const buf = static_cast<const uint8_t*>(*outPooledBuffer);
        if (!buf) return 0;
        // Matches exe+0x270CBAD: desc.BytesPerElement (+0x10) * desc.NumElements (+0x14).
        memcpy(&bpe, buf + 0x10, sizeof bpe);
        memcpy(&num, buf + 0x14, sizeof num);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (bpe == 0 || bpe != alignBytes || num == 0) return 0;
    return static_cast<uint64_t>(bpe) * static_cast<uint64_t>(num);
}

uint32_t ChooseBytes(int idx, void** outBuf, uint32_t alignBytes, uint32_t numBytes, bool allow, bool trackStats)
{
    uint32_t useBytes = numBytes;
    if (allow && numBytes > 0 && (numBytes % alignBytes) == 0) {
        const bool hasExisting = outBuf && *outBuf != nullptr;
        const uint64_t cur = ExistingBytes(outBuf, alignBytes);
        if (hasExisting && cur == 0) {
            if (trackStats) g_calls[idx].fetch_add(1, std::memory_order_relaxed);
            return numBytes;
        }
        uint64_t peak = (idx >= 0 && idx < 4) ? g_peakBytes[idx].load(std::memory_order_relaxed) : 0;
        if (numBytes <= kMaxKeepBytes && numBytes > peak) {
            peak = numBytes;
            if (idx >= 0 && idx < 4) g_peakBytes[idx].store(peak, std::memory_order_relaxed);
        }
        // Hold at the larger of existing capacity and session peak (for world-sized requests)
        // so a recreated FLumenSceneData skips the power-of-2 growth ladder across doors.
        const uint64_t want = (numBytes >= kMinWorldBytes && peak > cur) ? peak : cur;
        if (want > numBytes && want <= kMaxKeepBytes) {
            useBytes = static_cast<uint32_t>(want);
            if (trackStats) {
                if (want > cur) g_jumped[idx].fetch_add(1, std::memory_order_relaxed);
                else g_kept[idx].fetch_add(1, std::memory_order_relaxed);
                g_keptBytes[idx].store(want - numBytes, std::memory_order_relaxed);
            }
        } else if (trackStats && cur != numBytes) {
            g_grown[idx].fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (trackStats) g_calls[idx].fetch_add(1, std::memory_order_relaxed);
    return useBytes;
}

void* WrapResize(int idx, ResizeFn orig, uint32_t alignBytes, void* graph, void** outBuf,
                 uint32_t numBytes, const wchar_t* name)
{
    const uint32_t useBytes = ChooseBytes(idx, outBuf, alignBytes, numBytes,
                                          g_allow.load(std::memory_order_relaxed), true);
    return orig(graph, outBuf, useBytes, name);
}

void* Hook0(void* g, void** b, uint32_t n, const wchar_t* s) { return WrapResize(0, g_origStruct, 16, g, b, n, s); }
void* Hook1(void* g, void** b, uint32_t n, const wchar_t* s) { return WrapResize(1, g_origStruct, 16, g, b, n, s); }
void* Hook2(void* g, void** b, uint32_t n, const wchar_t* s) { return WrapResize(2, g_origStruct, 16, g, b, n, s); }
void* Hook3(void* g, void** b, uint32_t n, const wchar_t* s) { return WrapResize(3, g_origByte, 4, g, b, n, s); }

bool Fail(const char* why)
{
    Log("[lumenbuf] %s: LumenBufferKeep not installed", why);
    return false;
}

void WriteAbsJmp(uint8_t* at, const void* target)
{
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(at, jmp, 6);
    memcpy(at + 6, &target, 8);
}

bool RedirectCall(uint8_t* callSite, const void* target)
{
    const int64_t rel = static_cast<const uint8_t*>(target) - (callSite + 5);
    if (rel != static_cast<int32_t>(rel)) return false;
    const int32_t r32 = static_cast<int32_t>(rel);
    return WriteCode(callSite + 1, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(&r32), 4));
}

}  // namespace

uint32_t LumenBufferKeepTestChoose(void** outBuf, uint32_t alignBytes, uint32_t requestedBytes, bool allow)
{
    return ChooseBytes(0, outBuf, alignBytes, requestedBytes, allow, false);
}

void LumenBufferKeepTestResetPeaks()
{
    for (int i = 0; i < 4; ++i) g_peakBytes[i].store(0, std::memory_order_relaxed);
}

int LumenBufferKeepTestDiscover(const GameModule& game, uint32_t siteRva[4], uint32_t targetRva[2])
{
    const char* const pats[4] = {kSite0, kSite1, kSite2, kSite3};
    const size_t offs[4] = {kSite0Call, kSite1Call, kSite2Call, kSite3Call};
    uint8_t* calls[4] = {};
    for (int i = 0; i < 4; ++i) {
        const auto all = FindAll(game.text, ParsePattern(pats[i]));
        if (all.size() != 1) return 0;
        calls[i] = all[0] + offs[i];
        if (calls[i][0] != 0xE8) return 0;
    }
    uint8_t* const t0 = RipTarget(calls[0], 1, 5);
    uint8_t* const t1 = RipTarget(calls[1], 1, 5);
    uint8_t* const t2 = RipTarget(calls[2], 1, 5);
    uint8_t* const t3 = RipTarget(calls[3], 1, 5);
    if (!t0 || t0 != t1 || t0 != t2 || !t3 || t3 == t0) return 0;
    if (siteRva) {
        for (int i = 0; i < 4; ++i) siteRva[i] = static_cast<uint32_t>(calls[i] - game.base);
    }
    if (targetRva) {
        targetRva[0] = static_cast<uint32_t>(t0 - game.base);
        targetRva[1] = static_cast<uint32_t>(t3 - game.base);
    }
    return 1;
}

bool InstallLumenBufferKeep(bool beforeGameCode, int mode)
{
    if (g_installed) return true;
    if (!mode) return false;
    if (!beforeGameCode) return Fail("only at start-up");

    const auto& game = Game();
    uint32_t siteRva[4] = {}, targetRva[2] = {};
    if (!LumenBufferKeepTestDiscover(game, siteRva, targetRva))
        return Fail("UpdateLumenMeshCards buffer resize sites did not match");

    g_origStruct = reinterpret_cast<ResizeFn>(game.base + targetRva[0]);
    g_origByte = reinterpret_cast<ResizeFn>(game.base + targetRva[1]);
    g_tramp = AllocNearGame(64);
    if (!g_tramp) return Fail("no memory near the game");
    const void* const hooks[4] = {
        reinterpret_cast<const void*>(&Hook0),
        reinterpret_cast<const void*>(&Hook1),
        reinterpret_cast<const void*>(&Hook2),
        reinterpret_cast<const void*>(&Hook3),
    };
    for (int i = 0; i < 4; ++i) WriteAbsJmp(g_tramp + i * 16, hooks[i]);
    DWORD old = 0;
    if (!VirtualProtect(g_tramp, 64, PAGE_EXECUTE_READ, &old)) {
        FreeOwnCode(g_tramp); g_tramp = nullptr;
        return Fail("trampoline protection");
    }
    FlushInstructionCache(GetCurrentProcess(), g_tramp, 64);

    // Preflight all rel32 offsets and save original targets before patching any site.
    uint8_t* sites[4] = {};
    uint8_t origRel[4][4] = {};
    for (int i = 0; i < 4; ++i) {
        sites[i] = game.base + siteRva[i];
        const int64_t rel = (g_tramp + i * 16) - (sites[i] + 5);
        if (rel != static_cast<int32_t>(rel)) {
            FreeOwnCode(g_tramp); g_tramp = nullptr;
            return Fail("call redirect out of range");
        }
        memcpy(origRel[i], sites[i] + 1, 4);
    }

    for (int i = 0; i < 4; ++i) {
        if (!RedirectCall(sites[i], g_tramp + i * 16)) {
            for (int k = i - 1; k >= 0; --k)
                WriteCode(sites[k] + 1, std::span<const uint8_t>(origRel[k], 4));
            FreeOwnCode(g_tramp); g_tramp = nullptr;
            g_origStruct = nullptr;
            g_origByte = nullptr;
            return Fail("call redirect write failed (rolled back)");
        }
    }

    g_stats.store(mode == 2, std::memory_order_relaxed);
    g_allow.store(true, std::memory_order_relaxed);
    g_installed = true;
    Log("[lumenbuf] LumenBufferKeep mode %d installed (sites 0x%X/0x%X/0x%X/0x%X -> 0x%X/0x%X)",
        mode, siteRva[0], siteRva[1], siteRva[2], siteRva[3], targetRva[0], targetRva[1]);
    return true;
}

void SetLumenBufferKeepAllowed(bool allow)
{
    if (!g_installed) return;
    const bool prev = g_allow.exchange(allow, std::memory_order_relaxed);
    if (prev != allow) Log("[lumenbuf] %s", allow ? "resumed" : "paused (memory relief)");
}

void LogLumenBufferKeepStats()
{
    if (!g_installed || !g_stats.load(std::memory_order_relaxed)) return;
    uint64_t any = 0;
    for (int i = 0; i < 4; ++i) any += g_calls[i].load(std::memory_order_relaxed);
    if (!any) return;
    for (int i = 0; i < 4; ++i) {
        const uint64_t c = g_calls[i].exchange(0, std::memory_order_relaxed);
        const uint64_t k = g_kept[i].exchange(0, std::memory_order_relaxed);
        const uint64_t j = g_jumped[i].exchange(0, std::memory_order_relaxed);
        const uint64_t g = g_grown[i].exchange(0, std::memory_order_relaxed);
        const uint64_t b = g_keptBytes[i].exchange(0, std::memory_order_relaxed);
        const uint64_t pk = g_peakBytes[i].load(std::memory_order_relaxed);
        if (!c) continue;
        Log("[lumenbuf] %s: %llu calls, %llu kept, %llu jumpedToPeak, %llu resized, peak=%.2f MiB, lastDelta=%.2f MiB",
            kNames[i], static_cast<unsigned long long>(c), static_cast<unsigned long long>(k),
            static_cast<unsigned long long>(j), static_cast<unsigned long long>(g),
            pk / (1024.0 * 1024.0), b / (1024.0 * 1024.0));
    }
}

}  // namespace opf
