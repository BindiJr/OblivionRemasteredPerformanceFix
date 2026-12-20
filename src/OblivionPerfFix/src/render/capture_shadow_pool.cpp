// CaptureShadowPoolKeep (maplocal 2026-12-15, S-051): the world view keeps its shadow page texture over a scene capture.
//
// What the engine does (UE 5.3, FVirtualShadowMapArray::Initialize, run once per rendered view family on the render
// thread): it sizes the shadow page pool of the cache manager it is given. A scene capture without a view state of its
// own gets the scene's cache manager, the one of the world view, and asks for a smaller pool (a console variable of its own).
// The manager then lets go of the world view's pool texture (256 MB here) and the render target pool destroys it; the
// world view right after it asks for its own size again and the texture is made anew. With reserved textures that is
// 16 heaps of 16 MB, each with a wait: ~23 ms of the render thread, twice per map open on the local map page (its
// pictures are scene captures). UE 5.4 dropped the separate size for captures, so it has no such change of size.
//
// What this does: the call of Initialize in the deferred renderer goes through a wrapper. Before a capture's call with the
// world view's manager, still holding the world view's texture, it takes one more reference to that texture. Before the next
// call that is not a capture's it gives the reference back, so the texture is a free one in the engine's own pool when the engine
// looks for one of that size, and it takes it instead of making a new one. Nothing else changes: the sizes, the dropped
// cache, the new page table data and the order are the engine's. A page is cleared before its first use after the cache was dropped
// (as for every page the engine hands out again), so the old contents are never read.
//
// Not covered: the small depth pyramid texture of the same manager (~5 ms per change). The engine may read it without
// asking whether its contents are valid, so an old one could hide a shadow where a new one cannot. Left to the engine.
//
// Memory: the texture stays for the capture instead of being destroyed and made again; at most the capture's own (16 MB)
// on top. If the world view then asks for another size (a settings change), the old texture is a free one like any other: the engine
// drops it after three unused frames if its pool is over its budget (r.RenderTargetPoolMin, 400 MB by default).
// If no world view follows (the world is not drawn behind a loading screen; not seen so far), the engine would be left with the
// capture's 16 MB, so ours goes back at the end of a game frame: as soon as a loading screen shows, or after kMaxHoldFrames. Giving it back
// early is always safe: the next world view then finds it free or has it made, as without the key. The longest hold is logged.
//
// Found by bytes: the deferred renderer's call (the capture flag of the view, the scene's manager, the call) and, inside
// the called function, the pool's field with the vtable slots of AddRef. Start-up install, then live.
//
// LoadingShadowPoolKeep (optional): keep one extra reference from the last ordinary world draw. We cannot
// take it from g_pool at a later frame end: the manager may already have let go. On a loading freeze carry
// that reference over pool cleanups and preview draws. Release it BEFORE the first world Initialize after
// fade-to-game. Only the engine chooses a compatible free texture. Never restore a manager or page metadata.
#include "common.h"

#include <atomic>
#include <cstddef>
#include <cstring>

namespace opf {
namespace {

// movzx edi,[view+capture flag]; call GetVirtualShadowMapCache; movzx r9d,r14b; mov [rsp+20h],dil; mov r8,rax;
// lea rcx,[renderer+array]; mov rdx,r12; call Initialize
constexpr char kCall[] = "0F B6 BA ?? ?? 00 00 E8 ?? ?? ?? ?? 45 0F B6 CE 40 88 7C 24 20 4C 8B C0 48 8D 8B ?? ?? 00 00 49 8B D4 E8";
constexpr size_t kCallSite = 34;
// in Initialize: call SetPhysicalPoolSize; mov rcx,[rdi]; mov rcx,[rcx+pool]; mov [rsp+30h],rcx; test; je; mov rax,[rcx]; call [rax+30h] (AddRef)
constexpr char kPool[] = "E8 ?? ?? ?? ?? 48 8B 0F 48 8B 89 ?? ?? 00 00 48 89 4C 24 30 48 85 C9 74 06 48 8B 01 FF 50 30";
constexpr size_t kPoolField = 11;
// ... else (no virtual shadow maps): the same field given back through slot 38h (Release)
constexpr char kDrop[] = "48 8B 1F 48 8B 8B ?? ?? 00 00 48 85 C9 74 ?? 4C 89 B3 ?? ?? 00 00 48 8B 01 FF 50 38";
constexpr size_t kDropField = 6, kDropField2 = 18;
constexpr size_t kAddRef = 0x30 / 8, kRelease = 0x38 / 8;
// SetPhysicalPoolSize: manager's pool -> GetDesc, compare width, height and layer count, then
// construct a single-mip, single-sample R32_UINT descriptor on mismatch.
constexpr char kExtent[] = "48 8B 89 ?? ?? 00 00 48 85 C9 74 ?? 48 8B 01 FF 50 10 39 58 2C 75 ?? 8B 4D 73 39 48 30";
constexpr char kLayers[] = "48 8B 8F ?? ?? 00 00 48 8B 01 FF 50 10 0F B7 48 36 41 3B CF";
constexpr char kPageFormat[] = "66 C7 45 12 1C 00 48 89 5D 03 66 44 89 7D 0D 66 C7 45 0F 01 01";

using InitializeFn = void (*)(void* array, void* graph, void* manager, bool enabled, bool capture);
using RefFn = uint32_t (*)(void* target);

InitializeFn g_orig = nullptr;
uint32_t g_field = 0;  // the manager's pool texture
constexpr uint32_t kMaxHoldFrames = 4;  // the world view after a capture is drawn in the same frame or the next one
std::atomic<int> g_mode{0};
bool g_installed = false;

// render thread only
void* g_manager = nullptr;  // the manager of the last call that was not a capture's (compared, never read)
void* g_pool = nullptr;     // ... and the texture it held after it (compared, never read)
bool g_changed = false;     // a capture has run since that call and found the world view's texture

// the texture we hold a reference to: taken by the render thread; whoever swaps it out (the render thread at the next world view, the
// game thread at a frame's end) gives the reference back. The engine's reference counts are interlocked (UE 5.3 FPooledRenderTarget).
std::atomic<void*> g_held{nullptr};
std::atomic<uint32_t> g_frame{0}, g_heldFrame{0};  // game frames (CaptureShadowPoolFrameEnd)
std::atomic<int64_t> g_heldAt{0};
std::atomic<uint32_t> g_longFrames{0};
std::atomic<int64_t> g_longTicks{0};
std::atomic<uint64_t> g_early{0}, g_earlyLoad{0};  // given back at a frame's end: after kMaxHoldFrames / at a loading screen
bool (*g_freezeOf)(int32_t*, int32_t*) = &ReadMenuFreeze;  // the self-test swaps it

// [0] key off, [1] key on: the first world view call after a capture that found the world view's texture
std::atomic<uint64_t> g_calls[2], g_ticks[2];
std::atomic<uint64_t> g_kept{0}, g_back{0};

void* PoolOf(void* manager) { return manager ? *reinterpret_cast<void**>(static_cast<uint8_t*>(manager) + g_field) : nullptr; }
void Ref(void* target, size_t slot) { (*reinterpret_cast<RefFn**>(target))[slot](target); }

int64_t Now()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
// render or game thread; nullptr = nothing was held (any more)
void* GiveBack()
{
    if (!g_held.load(std::memory_order_relaxed)) return nullptr;
    const uint32_t frames = g_frame.load(std::memory_order_relaxed) - g_heldFrame.load(std::memory_order_relaxed);
    const int64_t ticks = Now() - g_heldAt.load(std::memory_order_relaxed);
    void* const held = g_held.exchange(nullptr, std::memory_order_acq_rel);
    if (!held) return nullptr;
    Ref(held, kRelease);
    if (frames > g_longFrames.load(std::memory_order_relaxed)) g_longFrames.store(frames, std::memory_order_relaxed);
    if (ticks > g_longTicks.load(std::memory_order_relaxed)) g_longTicks.store(ticks, std::memory_order_relaxed);
    return held;
}


double TicksMs(int64_t ticks);
uint32_t Disp32(const uint8_t* p);

bool g_loadLayout = false;
std::atomic<bool> g_loadOn{false}, g_observe{false}, g_drain{false};
std::atomic<int> g_loadMode{0};
bool (*g_preDraw)() = &DrawBehindLoadingScreenActive;  // the self-test swaps it
uint32_t g_lastFade = 0;  // render thread
uint32_t g_preDrawLoggedFade = UINT32_MAX;  // render thread
uint32_t (*g_fades)(bool*) = &FadeToGameCalls;
constexpr uint64_t kLoadMs = 5000, kLoadMsLong = 15000;
uint64_t LoadTimeoutMs() { return g_loadMode.load(std::memory_order_relaxed) >= 2 ? kLoadMsLong : kLoadMs; }
struct LoadSlot {
    void* texture = nullptr;
    uint32_t frame = 0, fade = 0, mib = 0;
    uint64_t since = 0;
    bool pending = false, frozen = false;
};
LoadSlot g_load;
SRWLOCK g_loadLock = SRWLOCK_INIT;  // slot only. No calls into the engine under this lock.

bool Room(uint64_t used, uint64_t budget)
{
    return used && budget > used && budget - used >= (2048ull << 20);
}

uint32_t PageMiB(void* target)
{
    using DescFn = const uint8_t* (*)(void*);
    const auto desc = (*reinterpret_cast<DescFn**>(target))[0x10 / 8](target);
    if (!desc) return 0;
    const auto w = Disp32(desc + 0x2C), h = Disp32(desc + 0x30);
    uint16_t layers;
    memcpy(&layers, desc + 0x36, 2);
    if (!w || !h || w > 16384 || h > 16384 || !layers || layers > 2) return 0;
    const uint64_t bytes = uint64_t(w) * h * layers * 4;
    return bytes <= (512ull << 20) ? static_cast<uint32_t>((bytes + 1048575) >> 20) : 0;
}

// Game thread. A named menu alone never extends a hold. Some interiors unfreeze before
// fade-to-game, so wait for the fade counter even if the freeze ends first.
void LoadFrame(bool on, bool frozen, uint32_t frame, uint32_t fade, uint64_t now)
{
    void* drop = nullptr;
    AcquireSRWLockExclusive(&g_loadLock);
    const bool start = frozen && !g_load.frozen;
    if (!on || (g_load.pending ? now - g_load.since >= LoadTimeoutMs() || start : frame - g_load.frame > kMaxHoldFrames)) {
        drop = g_load.texture;
        g_load = {};
    }
    if (on && start) {
        g_load.pending = true;
        g_load.fade = fade;
        g_load.since = now;
    }
    g_load.frozen = on && frozen;
    ReleaseSRWLockExclusive(&g_loadLock);
    if (drop) Ref(drop, kRelease);
}

// Render thread. A capture takes its own short reference before we release an ordinary frame's.
// In mode 2, DrawBehindLoadingScreen (preDraw) also borrows the held texture without dropping pending state,
// so it reuses the world's pool instead of allocating a second 256 MiB copy, then RememberWorld re-holds it.
LoadSlot BeforeView(bool capture, uint32_t fade, bool preDraw = false, bool* keptPending = nullptr)
{
    if (keptPending) *keptPending = false;
    LoadSlot offer;
    void* drop = nullptr;
    const uint64_t now = GetTickCount64();
    AcquireSRWLockExclusive(&g_loadLock);
    const bool expired = g_load.pending && now - g_load.since >= LoadTimeoutMs();
    if (preDraw && !capture && g_load.pending && !expired && fade == g_load.fade && g_load.texture) {
        offer = g_load;
        drop = g_load.texture;
        g_load.texture = nullptr;
        if (keptPending) *keptPending = true;
    } else if (!g_load.pending || expired || (!capture && fade != g_load.fade)) {
        if (g_load.pending && !expired && fade == g_load.fade + 1) offer = g_load;
        drop = g_load.texture;
        g_load.texture = nullptr;
        g_load.pending = false;
    }
    ReleaseSRWLockExclusive(&g_loadLock);
    if (drop) Ref(drop, kRelease);
    return offer;
}

void RememberWorld(void* target, bool allowPending = false)
{
    const uint32_t mib = PageMiB(target);
    if (!mib) return;
    Ref(target, kAddRef);
    AcquireSRWLockExclusive(&g_loadLock);
    const bool keep = g_loadOn.load() && (allowPending || !g_load.pending) && !g_load.texture;
    if (keep) {
        g_load.texture = target;
        g_load.mib = mib;
        g_load.frame = g_frame.load();
    }
    ReleaseSRWLockExclusive(&g_loadLock);
    if (!keep) Ref(target, kRelease);
}

void InitializeHook(void* array, void* graph, void* manager, bool enabled, bool capture)
{
    const bool on = g_loadOn.load(std::memory_order_relaxed);
    if (capture) {
        if (g_pool && manager == g_manager && PoolOf(manager) == g_pool) {
            g_changed = true;
            if (!g_held.load(std::memory_order_relaxed) && g_mode.load(std::memory_order_relaxed)) {
                Ref(g_pool, kAddRef);
                g_heldFrame.store(g_frame.load(std::memory_order_relaxed), std::memory_order_relaxed);
                g_heldAt.store(Now(), std::memory_order_relaxed);
                g_held.store(g_pool, std::memory_order_release);
                g_kept.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (on) BeforeView(true, 0);
        g_orig(array, graph, manager, enabled, capture);
        return;
    }
    void* const held = GiveBack();  // also with the key switched off meanwhile
    const uint32_t fade = on || g_observe.load(std::memory_order_relaxed) ? g_fades(nullptr) : g_lastFade;
    const auto offer = on ? BeforeView(false, fade, false, nullptr) : LoadSlot{};
    const bool report = fade != g_lastFade;
    g_lastFade = fade;
    const bool owned = offer.texture && PoolOf(manager) == offer.texture;
    const int64_t start = report ? Now() : 0;
    if (g_changed) {
        g_changed = false;
        const int64_t t0 = Now();
        g_orig(array, graph, manager, enabled, capture);
        const int64_t t1 = Now();
        g_calls[held ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
        g_ticks[held ? 1 : 0].fetch_add(static_cast<uint64_t>(t1 - t0), std::memory_order_relaxed);
    } else {
        g_orig(array, graph, manager, enabled, capture);
    }
    const int64_t elapsed = report ? Now() - start : 0;
    g_manager = manager;
    g_pool = PoolOf(manager);
    if (report) {
        const char* result = !on ? "off" : !offer.texture ? "none" : owned ? "owned" :
                             g_pool == offer.texture ? "matched" : "miss";
        Log("[loadshadow] fade %u: %s, init %.3f ms, offered %u MiB, held %llu ms", fade, result,
            TicksMs(elapsed), offer.texture ? offer.mib : 0u, offer.texture ? GetTickCount64() - offer.since : 0ull);
    }
    if (on && enabled && g_pool) RememberWorld(g_pool, false);
    if (held && g_pool == held) g_back.fetch_add(1, std::memory_order_relaxed);
}

double MeanMs(int k)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    const uint64_t n = g_calls[k].load();
    return n ? 1000.0 * static_cast<double>(g_ticks[k].load()) / static_cast<double>(f.QuadPart) / static_cast<double>(n) : 0.0;
}

double TicksMs(int64_t ticks)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return 1000.0 * static_cast<double>(ticks) / static_cast<double>(f.QuadPart);
}

uint32_t Disp32(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

}  // namespace

const char* CaptureShadowPoolFind(const GameModule& game, CaptureShadowPoolSites* out)
{
    *out = {};
    const auto calls = FindAll(game.text, ParsePattern(kCall));
    if (calls.size() != 1) return "the deferred renderer's call of the shadow map set-up not found once";
    uint8_t* const site = calls[0] + kCallSite;
    uint8_t* const target = RipTarget(site, 1, 5);
    if (!game.text.Contains(target)) return "the call's target is not the game's code";
    const auto pools = FindAll(game.text, ParsePattern(kPool));
    const auto drops = FindAll(game.text, ParsePattern(kDrop));
    uint8_t* pool = nullptr;
    int nPool = 0, nDrop = 0;
    for (uint8_t* p : pools) if (PrimaryFunction(game, p) == target) pool = p, ++nPool;
    if (nPool != 1) return "the page texture's field not found in the shadow map set-up";
    const uint32_t field = Disp32(pool + kPoolField);
    for (uint8_t* p : drops)  // the depth pyramid's field is given back by the same bytes: only the page texture's counts
        if (PrimaryFunction(game, p) == target && Disp32(p + kDropField) == field && Disp32(p + kDropField2) == field) ++nDrop;
    if (nDrop != 1 || (field & 7) || field > 0x400) return "the page texture's field differs between its uses";
    out->call = site;
    out->initialize = target;
    out->field = field;
    // A mismatch disables only the loading extension. The map fix needs no descriptor access.
    uint8_t* const resize = RipTarget(pool, 1, 5);
    if (game.text.Contains(resize) && game.text.end - resize >= 0x180) {
        const Section body{resize, resize + 0x180};
        const auto extent = FindAll(body, ParsePattern(kExtent));
        const auto layers = FindAll(body, ParsePattern(kLayers));
        const auto format = FindAll(body, ParsePattern(kPageFormat));
        out->loadLayout = extent.size() == 1 && layers.size() == 1 && format.size() == 1 &&
            extent[0] < layers[0] && layers[0] < format[0] && PrimaryFunction(game, format[0]) == resize &&
            Disp32(extent[0] + 3) == field && Disp32(layers[0] + 3) == field;
    }
    return nullptr;
}

// the byte of a view that says it is a scene capture's (UE 5.3 FSceneView::bIsSceneCapture), from the same call: movzx edi,[rdx+disp32]
bool SceneCaptureFlagOffset(const GameModule& game, uint32_t* out)
{
    const auto hits = FindAll(game.text, ParsePattern(kCall));
    if (hits.size() != 1) return false;
    *out = *reinterpret_cast<const uint32_t*>(hits[0] + 3);
    return true;
}

bool InstallCaptureShadowPool(bool beforeGameCode)
{
    if (g_installed) return true;
    if (!beforeGameCode) {
        Log("[capshadow] CaptureShadowPoolKeep: start-up only (loaded late here), not installed");
        return false;
    }
    const GameModule& game = Game();
    CaptureShadowPoolSites s;
    if (const char* why = CaptureShadowPoolFind(game, &s)) {
        Log("[capshadow] CaptureShadowPoolKeep not installed: %s (another game version?)", why);
        return false;
    }
    uint8_t* const thunk = AllocNearGame(16);  // jmp [rip+0]; dq hook
    if (!thunk) {
        Log("[capshadow] CaptureShadowPoolKeep not installed: no free memory near the game's code");
        return false;
    }
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
    void* const hook = reinterpret_cast<void*>(&InitializeHook);
    memcpy(thunk, jmp, sizeof jmp);
    memcpy(thunk + 6, &hook, sizeof hook);
    DWORD old;
    const int64_t rel = thunk - (s.call + 5);
    bool ok = VirtualProtect(thunk, 16, PAGE_EXECUTE_READ, &old) && rel == static_cast<int32_t>(rel);
    if (ok) {
        FlushInstructionCache(GetCurrentProcess(), thunk, 16);
        g_orig = reinterpret_cast<InitializeFn>(s.initialize);
        g_field = s.field;
        uint8_t patch[5]{0xE8};
        const int32_t rel32 = static_cast<int32_t>(rel);
        memcpy(patch + 1, &rel32, 4);
        ok = WriteCode(s.call, patch);
    }
    if (!ok) {
        FreeOwnCode(thunk);
        g_orig = nullptr;
        Log("[capshadow] CaptureShadowPoolKeep not installed: could not write the call");
        return false;
    }
    g_loadLayout = s.loadLayout;
    g_installed = true;
    Log("[capshadow] CaptureShadowPoolKeep installed: shadow map set-up exe+0x%llX, its call exe+0x%llX, page texture at +0x%X of the cache",
        static_cast<unsigned long long>(s.initialize - game.base), static_cast<unsigned long long>(s.call - game.base), s.field);
    return true;
}

void SetCaptureShadowPool(int mode)
{
    if (!g_installed) return;
    const int now = mode != 0 ? 1 : 0;
    if (g_mode.exchange(now) != now) Log("[capshadow] CaptureShadowPoolKeep %d", now);
}


// Monitor thread, once per second. Require a real dedicated-memory sample and the frame/fade hooks.
void SetLoadingShadowPool(int mode, bool allowed, bool observe)
{
    if (!g_installed) return;
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    bool hooked = false;
    FadeToGameCalls(&hooked);
    g_observe = observe && hooked;
    uint64_t used = 0, budget = 0;
    const bool requested = mode != 0;
    const bool on = requested && allowed && g_loadLayout && g_mode.load() && hooked &&
        GameGpuMemoryKind() == GpuMemoryKind::Dedicated && LatestGameVram(&used, &budget) && Room(used, budget);
    static int wantedMode = 0;
    const int prevMode = g_loadMode.exchange(on ? mode : 0, std::memory_order_relaxed);
    const bool wasOn = g_loadOn.exchange(on);
    if (wasOn && !on) g_drain = true;
    if (wasOn != on || prevMode != (on ? mode : 0) || wantedMode != mode) {
        Log("[loadshadow] LoadingShadowPoolKeep %d, requested %d, layout %d, fade %d, allowed %d, spare %llu MiB",
            on ? mode : 0, mode, int(g_loadLayout), int(hooked), int(allowed), budget > used ? (budget - used) >> 20 : 0ull);
        wantedMode = mode;
    }
}

// game thread, every frame's end (NpcCreationPacing's frame hook; without it the texture is held until the next world view)
void CaptureShadowPoolFrameEnd()
{
    if (!g_installed && !g_orig) return;
    const uint32_t frame = g_frame.fetch_add(1, std::memory_order_relaxed) + 1;
    const bool on = g_loadOn.load();
    const bool drain = g_drain.load() && g_drain.exchange(false);
    if (!on && !drain && !g_held.load(std::memory_order_relaxed)) return;
    int32_t named = 0, mode = 0;
    const bool loading = g_freezeOf(&named, &mode) && mode == 1 && named == 0;
    if (on || drain) LoadFrame(on && !drain, loading, frame, g_fades(nullptr), GetTickCount64());
    if (!g_held.load(std::memory_order_relaxed)) return;
    if (!loading && static_cast<int32_t>(frame - g_heldFrame.load(std::memory_order_relaxed)) <= static_cast<int32_t>(kMaxHoldFrames)) return;
    if (GiveBack()) (loading ? g_earlyLoad : g_early).fetch_add(1, std::memory_order_relaxed);
}

void LogCaptureShadowPoolStats()
{
    static uint64_t logged = 0;  // monitor thread only
    const uint64_t n = g_calls[0].load() + g_calls[1].load();
    if (n == logged) return;
    logged = n;
    Log("[capshadow] since start: the world's shadow page texture kept over a capture %llu x, taken back %llu x; shadow map set-up of the "
        "world view after a capture: kept %.2f ms (n %llu), made anew %.2f ms (n %llu); longest hold %u frames, %.1f ms; given back early: "
        "no world view in %u frames %llu x, a loading screen %llu x",
        static_cast<unsigned long long>(g_kept.load()), static_cast<unsigned long long>(g_back.load()), MeanMs(1),
        static_cast<unsigned long long>(g_calls[1].load()), MeanMs(0), static_cast<unsigned long long>(g_calls[0].load()),
        g_longFrames.load(), TicksMs(g_longTicks.load()), kMaxHoldFrames, static_cast<unsigned long long>(g_early.load()),
        static_cast<unsigned long long>(g_earlyLoad.load()));
}

// ---- self-test: the wrapper on a fake engine pool (nothing installed) ----
namespace {

// A fake of the engine's side: textures with a reference count (1 = only the pool's own: free), a manager with the
// field at +0xB0, and a set-up that asks for a size: another size lets go of the held texture, destroys it if free,
// then takes a free one of that size or makes one.
struct FakeTexture {
    void** vtable;
    int refs = 0, size = 0;  // refs 0 = not in the pool
};
FakeTexture g_tex[8];
int g_tMade = 0, g_tDestroyed = 0;
uint32_t FakeAddRef(void* t) { return static_cast<uint32_t>(++static_cast<FakeTexture*>(t)->refs); }
uint32_t FakeRelease(void* t) { return static_cast<uint32_t>(--static_cast<FakeTexture*>(t)->refs); }
const uint8_t* FakeDesc(void* t)
{
    static uint8_t desc[0x38]{};
    const uint32_t w = 8192, h = static_cast<uint32_t>(static_cast<FakeTexture*>(t)->size) * 32;
    memcpy(desc + 0x2C, &w, 4);
    memcpy(desc + 0x30, &h, 4);
    desc[0x36] = 1;
    return desc;
}
uint32_t g_tFade = 0;
uint32_t FakeFades(bool*) { return g_tFade; }
bool g_tPreDraw = false;
bool FakePreDraw() { return g_tPreDraw; }
void* g_tVtable[8] = {nullptr, nullptr, reinterpret_cast<void*>(&FakeDesc), nullptr, nullptr, nullptr, reinterpret_cast<void*>(&FakeAddRef), reinterpret_cast<void*>(&FakeRelease)};
int g_tWorldSize = 256;
int g_tFreezeMode = 0, g_tNamed = 0;
bool FakeFreeze(int32_t* named, int32_t* mode)
{
    *named = g_tNamed, *mode = g_tFreezeMode;
    return true;
}

void FakeInitialize(void*, void*, void* manager, bool enabled, bool capture)
{
    FakeTexture*& out = *reinterpret_cast<FakeTexture**>(static_cast<uint8_t*>(manager) + g_field);
    const int want = capture ? 16 : g_tWorldSize;
    if (!enabled) {  // virtual shadow maps off for this view: the manager gives the texture back, the pool keeps it
        if (out) --out->refs;
        out = nullptr;
        return;
    }
    if (out && out->size == want) return;
    if (out) {
        FakeTexture* const was = out;
        out = nullptr;
        if (--was->refs == 1) was->refs = 0, ++g_tDestroyed;
    }
    for (FakeTexture& t : g_tex)
        if (t.refs == 1 && t.size == want) { out = &t; ++t.refs; return; }
    for (FakeTexture& t : g_tex)
        if (t.refs == 0) { t = {g_tVtable, 2, want}; out = &t; ++g_tMade; return; }
}

}  // namespace

int CaptureShadowPoolTestLogic()
{
    if (g_installed) return 0x40000000;  // never on a live install
    int fail = 0;
    g_orig = &FakeInitialize;
    g_freezeOf = &FakeFreeze;
    g_field = 0xB0;
    alignas(8) uint8_t a[0xC0] = {}, b[0xC0] = {};  // the world's manager, another one
    const auto pool = [](uint8_t* m) { return *reinterpret_cast<FakeTexture**>(m + 0xB0); };
    const auto reset = [&](int mode) {
        for (FakeTexture& t : g_tex) t = {};
        memset(a, 0, sizeof a), memset(b, 0, sizeof b);
        g_tMade = g_tDestroyed = 0, g_tWorldSize = 256;
        g_manager = g_pool = nullptr, g_held = nullptr, g_changed = false;
        g_kept = 0, g_back = 0, g_early = 0, g_earlyLoad = 0;
        g_longFrames = 0, g_longTicks = 0, g_tFreezeMode = g_tNamed = 0;
        for (int i = 0; i < 2; ++i) g_calls[i] = 0, g_ticks[i] = 0;
        g_mode = mode;
    };
    const auto world = [&](uint8_t* m) { InitializeHook(nullptr, nullptr, m, true, false); };
    const auto capture = [&](uint8_t* m, bool on = true) { InitializeHook(nullptr, nullptr, m, on, true); };
    // key off: as the engine does it: made anew
    reset(0);
    world(a), capture(a), capture(a), world(a);
    if (g_tMade != 3 || g_tDestroyed != 2 || g_held || g_calls[0] != 1 || g_calls[1] != 0) fail |= 1;
    // key on: the same texture back after two captures, one reference (the manager's) besides the pool's; the capture's one gone
    reset(1);
    world(a);
    FakeTexture* const first = pool(a);
    capture(a);
    if (g_held != first || first->refs != 2 || pool(a) == first) fail |= 2;
    capture(a);
    world(a);
    if (pool(a) != first || first->refs != 2 || g_held || g_tMade != 2 || g_tDestroyed != 1 || g_kept != 1 || g_back != 1 || g_calls[1] != 1) fail |= 4;
    world(a);  // an ordinary frame: nothing
    if (g_calls[0] + g_calls[1] != 1 || first->refs != 2) fail |= 8;
    // a capture with a manager of its own: nothing held, the world's texture untouched
    reset(1);
    world(a), capture(b), world(a);
    if (g_kept != 0 || g_tDestroyed != 0 || g_calls[0] + g_calls[1] != 0) fail |= 16;
    // a capture without virtual shadow maps: the manager gives the texture back; ours keeps it until the world view
    reset(1);
    world(a);
    FakeTexture* const second = pool(a);
    capture(a, false);
    if (second->refs != 2 || pool(a)) fail |= 32;
    world(a);
    if (pool(a) != second || second->refs != 2 || g_tMade != 1) fail |= 64;
    // the world view asks for another size next: the old texture is left free for the pool, not held
    reset(1);
    world(a);
    FakeTexture* const third = pool(a);
    capture(a);
    g_tWorldSize = 128;
    world(a);
    if (g_held || third->refs != 1 || g_back != 0 || pool(a)->size != 128) fail |= 128;
    // switched off while held: given back at the next world view call, nothing taken after it
    reset(1);
    world(a), capture(a);
    g_mode = 0;
    world(a);
    if (g_held || pool(a)->refs != 2) fail |= 256;
    capture(a);
    if (g_held) fail |= 512;
    // another world's view next: the reference is given back as well
    reset(1);
    world(a);
    FakeTexture* const fourth = pool(a);
    capture(a), world(b);
    if (g_held || g_manager != b || fourth->refs != 2 || pool(b) != fourth) fail |= 1024;
    // a capture before any world view: nothing
    reset(1);
    capture(a);
    if (g_held || g_kept != 0) fail |= 2048;
    // no world view after the capture: given back at a frame's end after kMaxHoldFrames, not before; the world then finds it free
    reset(1);
    world(a);
    FakeTexture* const fifth = pool(a);
    capture(a);
    for (uint32_t i = 0; i < kMaxHoldFrames; ++i) CaptureShadowPoolFrameEnd();
    if (g_held != fifth || g_early != 0) fail |= 4096;
    CaptureShadowPoolFrameEnd();
    if (g_held || fifth->refs != 1 || g_early != 1 || g_earlyLoad != 0 || g_longFrames != kMaxHoldFrames + 1) fail |= 8192;
    world(a);
    if (pool(a) != fifth || fifth->refs != 2 || g_back != 0 || g_tMade != 2) fail |= 16384;
    // a loading screen (mode 1, no named freeze): at the next frame's end; a menu (a named freeze): not
    reset(1);
    world(a);
    FakeTexture* const sixth = pool(a);
    capture(a);
    g_tFreezeMode = 1, g_tNamed = 1;
    CaptureShadowPoolFrameEnd();
    if (g_held != sixth) fail |= 32768;
    g_tNamed = 0;
    CaptureShadowPoolFrameEnd();
    CaptureShadowPoolFrameEnd();
    if (g_held || sixth->refs != 1 || g_earlyLoad != 1 || g_early != 0) fail |= 65536;
    // the usual case: the world view one frame later: one frame held, nothing given back early
    reset(1);
    world(a), capture(a);
    CaptureShadowPoolFrameEnd();
    world(a);
    if (g_held || g_longFrames != 1 || g_early + g_earlyLoad != 0 || g_back != 1) fail |= 131072;
    // Last world -> clean loading freeze -> manager teardown and smaller preview -> fade.
    reset(1);
    g_fades = &FakeFades;
    g_tFade = g_lastFade = 0;
    g_loadOn = true;
    g_tWorldSize = 512;
    world(a);
    FakeTexture* const full = pool(a);
    g_tFreezeMode = 1;
    CaptureShadowPoolFrameEnd();
    FakeInitialize(nullptr, nullptr, a, false, false);
    g_tWorldSize = 256;
    world(b);
    g_tFreezeMode = 0;
    for (int i = 0; i < 8; ++i) CaptureShadowPoolFrameEnd();
    if (!g_load.pending || g_load.texture != full || full->refs != 2 || g_load.mib != 512 || pool(b) == full) fail |= 262144;
    ++g_tFade;
    g_tWorldSize = 512;
    world(b);
    if (g_load.pending || pool(b) != full || full->refs != 3 || g_tMade != 2) fail |= 524288;
    // Ordinary capture logic still owns just one extra reference during a map draw.
    capture(b);
    if (g_load.texture || g_held != full || full->refs != 2) fail |= 1048576;
    world(b);
    g_tFreezeMode = g_tNamed = 1;
    for (uint32_t i = 0; i <= kMaxHoldFrames; ++i) CaptureShadowPoolFrameEnd();
    if (g_load.texture || full->refs != 2 || g_load.pending) fail |= 2097152;
    world(b);
    g_tNamed = 0;
    CaptureShadowPoolFrameEnd();
    LoadFrame(true, true, g_frame.load(), g_tFade, g_load.since + kLoadMs);
    if (g_load.texture || full->refs != 2 || g_load.pending) fail |= 4194304;
    world(b);
    g_loadOn = false;
    g_drain = true;
    CaptureShadowPoolFrameEnd();
    if (g_load.texture || full->refs != 2 || g_drain) fail |= 8388608;
    full->size = 513;
    if (PageMiB(full) || Room(0, 0) || Room(10, 9) || Room(1, 2048ull << 20) ||
        !Room(1024ull << 20, 3072ull << 20)) fail |= 16777216;
    // Mode 2: DrawBehindLoadingScreen reuses the held pool without losing pending state, and timeout is 15 s.
    reset(1);
    g_fades = &FakeFades;
    g_preDraw = &FakePreDraw;
    g_tPreDraw = false;
    g_tFade = g_lastFade = 0;
    g_loadMode = 2;
    g_loadOn = true;
    g_tWorldSize = 512;
    world(a);
    FakeTexture* const held2 = pool(a);
    g_tFreezeMode = 1;
    CaptureShadowPoolFrameEnd();  // arms pending, holds held2
    FakeInitialize(nullptr, nullptr, a, false, false);  // teardown
    // Preview draw without preDraw still leaves held2 untouched.
    g_tWorldSize = 256;
    world(b);
    if (!g_load.pending || g_load.texture != held2 || held2->refs != 2 || pool(b) == held2) fail |= (1 << 25);
    // Mode 2 now keeps held2 intact even when preDraw is true (DrawBehindLoadingScreen returns 0.003 ms/miss),
    // and only raises the expiry timeout from 5 s to 15 s.
    g_tPreDraw = true;
    g_tWorldSize = 512;
    world(b);
    if (!g_load.pending || g_load.texture != held2 || held2->refs != 2) fail |= (1 << 26);
    // Long loading screen: 5500 ms still held in mode 2, expired at 15000 ms; mode 1 still expires at 5000 ms.
    g_tPreDraw = false;
    LoadFrame(true, true, g_frame.load(), g_tFade, g_load.since + kLoadMs + 500);
    if (!g_load.pending || g_load.texture != held2) fail |= (1 << 27);
    LoadFrame(true, true, g_frame.load(), g_tFade, g_load.since + kLoadMsLong);
    if (g_load.pending || g_load.texture || held2->refs != 1) fail |= (1 << 28);
    g_loadMode = 1;
    g_tFreezeMode = 0;
    CaptureShadowPoolFrameEnd();
    world(b);
    g_tFreezeMode = 1;
    CaptureShadowPoolFrameEnd();
    if (!g_load.pending || !g_load.texture) fail |= (1 << 29);
    LoadFrame(true, true, g_frame.load(), g_tFade, g_load.since + kLoadMs);
    if (g_load.pending || g_load.texture) fail |= (1 << 29);
    g_preDraw = &DrawBehindLoadingScreenActive;
    g_tPreDraw = false;
    g_loadMode = 0;
    g_loadOn = false;
    g_fades = &FadeToGameCalls;
    g_lastFade = 0;
    reset(0);
    g_freezeOf = &ReadMenuFreeze;
    g_orig = nullptr;
    g_field = 0;
    return fail;
}

}  // namespace opf
