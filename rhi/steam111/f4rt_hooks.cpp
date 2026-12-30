// Fallout 4 1.11.240.0 Runtime Hooks for Fallout4-RT (f4rhi.dll).
// Core bootstrap + Present hooks + modular hook installers.
#include "f4rt_common.h"
#include <d3d11.h>
#include <dxgi.h>

void (*g_log)(const char*, ...) = nullptr;
ExeBase g_exe;
HMODULE g_f4rhi = nullptr;
std::vector<safetyhook::InlineHook> g_inlineHooks;
std::vector<safetyhook::MidHook> g_midHooks;

bool CheckBytes(size_t rva, const uint8_t* expected, size_t n, const char* name) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(g_exe + rva);
    // Another build: its file has the bytes, with the distances inside the instructions as they are there.
    if (const std::vector<uint8_t>* here = f4ext::Bytes(rva)) {
        if (here->size() != n) { if (g_log) g_log("SIG MISMATCH for %s: the address file has %zu bytes, not %zu", name, here->size(), n); return false; }
        expected = here->data();
    }
    if (memcmp(p, expected, n) != 0) {
        if (g_log) g_log("SIG MISMATCH for %s at RVA 0x%llX (%zu bytes checked)", name, (unsigned long long)rva, n);
        return false;
    }
    return true;
}

bool HookIatSlot(size_t iatRva, void* replacement, const char* name) {
    void** slot = reinterpret_cast<void**>(g_exe + iatRva);
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        if (g_log) g_log("ERROR: VirtualProtect failed for IAT %s (0x%llX)", name, (unsigned long long)iatRva);
        return false;
    }
    void* prev = *slot;
    *slot = replacement;
    VirtualProtect(slot, sizeof(void*), old, &old);
    if (g_log) g_log("IAT hook %s (0x%llX): %p -> %p", name, (unsigned long long)iatRva, prev, replacement);
    return true;
}

bool AddMidHook(size_t rva, const uint8_t* sig, size_t sigLen, safetyhook::MidHookFn fn, const char* name) {
    if (sig && sigLen && !CheckBytes(rva, sig, sigLen, name)) return false;
    auto h = safetyhook::create_mid(g_exe + rva, fn);
    bool ok = h.enabled();
    if (g_log) g_log("MidHook %-28s @0x%08llX: %s", name, (unsigned long long)rva, ok ? "OK" : "FAILED");
    if (ok) g_midHooks.push_back(std::move(h));
    return ok;
}

bool AddInlineHook(size_t rva, const uint8_t* sig, size_t sigLen, void* dest, safetyhook::InlineHook& out, const char* name) {
    if (sig && sigLen && !CheckBytes(rva, sig, sigLen, name)) return false;
    out = safetyhook::create_inline(reinterpret_cast<void*>(g_exe + rva), dest);
    bool ok = out.enabled();
    if (g_log) g_log("Inline  %-28s @0x%08llX: %s", name, (unsigned long long)rva, ok ? "OK" : "FAILED");
    return ok;
}

// ---- f4rhi.dll core exports -----------------------------------------------------------------------------------------
using FnCreateDeviceAndSwapChain = HRESULT(WINAPI*)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using FnFrame = void(__stdcall*)(void* rendererData, void* renderTargetManager, void* mainContext);
using FnLoadFlags = unsigned int(__cdecl*)(void);

static FnCreateDeviceAndSwapChain g_f4Create = nullptr;
static FnFrame g_f4Frame = nullptr;
static FnLoadFlags g_f4LoadFlags = nullptr;

// ---- Hook 1b: Clear RendererData->bNvAPIInitialized right after 0x01824E5A writes it --------------------------------
static void Mid_ClearNvApiInit(safetyhook::Context&) {
    char* rd = reinterpret_cast<char*>(Fo4RendererData());
    if (rd && rd[0x25B8]) {
        rd[0x25B8] = 0;
        if (g_log) g_log("Cleared RendererData->bNvAPIInitialized (rd=%p +0x25B8)", rd);
    }
}

// ---- Hook 2: Present wrapper FUN_141d0b670 -> 0x01818550 ------------------------------------------------------------
static void Mid_BeforePresent(safetyhook::Context&) {
    if (g_f4Frame) {
        g_f4Frame(Fo4RendererData(), Fo4RenderTargetManager(), Fo4MainContext());
    }
}

static void Mid_PresentBarrier(safetyhook::Context& ctx) {
    if (g_f4LoadFlags && (g_f4LoadFlags() & 1u)) {
        // Skip the 10-byte `mov dword ptr [0x38E13C0], 1` at 0x01818580 -> 0x0181858A
        ctx.rip = g_exe + 0x0181858A;
    }
}

// Save loads can drain the renderer's resource queue while the loading screen
// is parked. Its event queries are polled with DONOTFLUSH. Without a present,
// an End() on the current command list then has no submission fence to signal.
// This particular loop already holds the renderer lock. Submit outstanding work
// here, leaving normal asynchronous queries and their completion checks alone.
static void Mid_SaveLoadDrain(safetyhook::Context&) {
    static thread_local ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    if (last && now - last < 16) return;
    auto* context = *reinterpret_cast<ID3D11DeviceContext**>(g_exe + 0x038E1390);
    if (!context) return;
    if (!last && g_log) g_log("Save load: submitting pending GPU events during resource drain");
    last = now;
    context->Flush();
}

void InstallFallout4Hooks(void (*logFn)(const char*, ...)) {
    g_log = logFn;
    g_exe.base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

    // Only accept the renderer staged beside the game, even with a custom working directory.
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    if (!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"f4rhi.dll")) {
        g_log("ERROR: cannot locate the renderer beside Fallout4.exe");
        return;
    }
    g_f4rhi = LoadLibraryW(path);
    if (!g_f4rhi) {
        g_log("ERROR: LoadLibraryW(\"f4rhi.dll\") failed (err=%lu)", GetLastError());
        return;
    }
    g_log("Loaded f4rhi.dll at %p", g_f4rhi);

    g_f4Create    = ResolveRhi<FnCreateDeviceAndSwapChain>("F4RHI_CreateDeviceAndSwapChain");
    g_f4Frame     = ResolveRhi<FnFrame>("F4RHI_Frame");
    g_f4LoadFlags = ResolveRhi<FnLoadFlags>("F4RHI_LoadFlags");
    g_log("Core exports: Create=%p Frame=%p LoadFlags=%p", g_f4Create, g_f4Frame, g_f4LoadFlags);

    // 1. Redirect Fallout4.exe's D3D11CreateDeviceAndSwapChain IAT slot (0x2441758) -> F4RHI_CreateDeviceAndSwapChain
    if (!g_f4Create || !g_f4Frame || !g_f4LoadFlags) {
        g_log("ERROR: incompatible f4rhi.dll, missing required renderer exports");
        return;
    }
    if (!HookIatSlot(0x2441758, reinterpret_cast<void*>(g_f4Create), "D3D11CreateDeviceAndSwapChain")) return;

    // 1b. Clear bNvAPIInitialized right at 0x01824E60
    const uint8_t sigNvApi[] = { 0xE8, 0x7B, 0x3A, 0x9F, 0x00 };
    AddMidHook(0x01824E60, sigNvApi, sizeof(sigNvApi), Mid_ClearNvApiInit, "ClearNvApiInit");

    // 2a. Call F4RHI_Frame right before Present at 0x01818572
    const uint8_t sigPres[] = { 0x48, 0x8B, 0x05, 0x37, 0x8E, 0x0C, 0x02 };
    AddMidHook(0x01818572, sigPres, sizeof(sigPres), Mid_BeforePresent, "BeforePresent");

    // 2b. Optionally skip raising PresentBarrier at 0x01818580
    const uint8_t sigBar[] = { 0xC7, 0x05, 0x36, 0x8E, 0x0C, 0x02, 0x01, 0x00, 0x00, 0x00 };
    AddMidHook(0x01818580, sigBar, sizeof(sigBar), Mid_PresentBarrier, "PresentBarrier");

    // After the renderer lock is acquired and before the resource queue poll.
    const uint8_t sigDrain[] = {0x48,0x8D,0x0D,0xAC,0x4A,0xE2,0x02,0xE8,0x87,0xA3,0xC1,0x00};
    AddMidHook(0x00C0124D, sigDrain, sizeof(sigDrain), Mid_SaveLoadDrain, "SaveLoad::Drain");

    InstallRtSceneHooks();
    InstallDlssUiHooks();
    InstallVisibilityHooks();
    InstallTextureHooks();
    InstallAspectHooks();
}
