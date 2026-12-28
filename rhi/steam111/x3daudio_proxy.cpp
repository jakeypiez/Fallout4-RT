// Fallout 4 1.11.240.0 transparent X3DAudio1_7.dll proxy + SafetyHook bridge for Fallout4-RT (f4rhi.dll).
// Does NOT modify Fallout4.exe on disk and never interferes with Steam startup (.bind).
// Waits until Fallout4.exe invokes dxgi!CreateDXGIFactory (after SteamStub hands off to game code),
// then loads f4rhi.dll and installs all runtime hooks with byte-signature verification.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi.h>
#include <d3d11.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <atomic>
#include <safetyhook.hpp>

// ---- Logging (f4rt_111.log beside Fallout4.exe) ---------------------------------------------------------------------
static FILE* g_log = nullptr;
static CRITICAL_SECTION g_logCs;

static void PLog(const char* fmt, ...) {
    EnterCriticalSection(&g_logCs);
    if (g_log) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(g_log, "[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
        fprintf(g_log, "\n");
        fflush(g_log);
    }
    LeaveCriticalSection(&g_logCs);
}

// ---- Forwarded X3DAudio1_7 exports ----------------------------------------------------------------------------------
static HMODULE g_realX3d = nullptr;
using FnX3DInit = HRESULT(__cdecl*)(UINT32, float, void*);
using FnX3DCalc = void(__cdecl*)(const void*, const void*, const void*, UINT32, void*);
static FnX3DInit g_realInit = nullptr;
static FnX3DCalc g_realCalc = nullptr;

static void EnsureRealX3D() {
    if (g_realX3d) return;
    char sysDir[MAX_PATH] = {};
    GetSystemDirectoryA(sysDir, MAX_PATH);
    char path[MAX_PATH] = {};
    snprintf(path, sizeof(path), "%s\\X3DAudio1_7.dll", sysDir);
    g_realX3d = LoadLibraryA(path);
    if (g_realX3d) {
        g_realInit = reinterpret_cast<FnX3DInit>(GetProcAddress(g_realX3d, "X3DAudioInitialize"));
        g_realCalc = reinterpret_cast<FnX3DCalc>(GetProcAddress(g_realX3d, "X3DAudioCalculate"));
    }
}

extern "C" HRESULT __cdecl Proxy_X3DAudioInitialize(UINT32 SpeakerChannelMask, float SpeedOfSound, void* Instance) {
    EnsureRealX3D();
    return g_realInit ? g_realInit(SpeakerChannelMask, SpeedOfSound, Instance) : E_FAIL;
}

extern "C" void __cdecl Proxy_X3DAudioCalculate(const void* Instance, const void* pListener, const void* pEmitter, UINT32 Flags, void* pDSPSettings) {
    EnsureRealX3D();
    if (g_realCalc) g_realCalc(Instance, pListener, pEmitter, Flags, pDSPSettings);
}

// ---- External hook installer (f4rt_hooks.cpp) -----------------------------------------------------------------------
extern void InstallFallout4Hooks(void (*logFn)(const char*, ...));

// ---- One-shot dxgi!CreateDXGIFactory hook (fires safely after SteamStub .bind completes) ----------------------------
static safetyhook::InlineHook g_dxgiHook;
static std::atomic<bool> g_hooksInstalled{ false };

static HRESULT WINAPI Hook_CreateDXGIFactory(REFIID riid, void** ppFactory) {
    if (!g_hooksInstalled.exchange(true)) {
        PLog("CreateDXGIFactory triggered (post-SteamStub) — installing Fallout 4 1.11.240.0 hooks");
        InstallFallout4Hooks(PLog);
    }
    return g_dxgiHook.stdcall<HRESULT>(riid, ppFactory);
}

static bool IsTargetFallout4Process() {
    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    const char* base = strrchr(exePath, '\\');
    base = base ? base + 1 : exePath;
    if (_stricmp(base, "Fallout4.exe") != 0) return false;
    const char* mod = reinterpret_cast<const char*>(GetModuleHandleA(nullptr));
    if (!mod) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(mod + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    // Refuse other Steam builds, even if their image sizes happen to match.
    return nt->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
           nt->FileHeader.TimeDateStamp == 0x6A727FCCu &&
           nt->OptionalHeader.CheckSum == 0x034C8BF9u &&
           nt->OptionalHeader.SizeOfImage == 0x425A000u;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        InitializeCriticalSection(&g_logCs);
        EnsureRealX3D();
        if (IsTargetFallout4Process()) {
            // The game queries the desktop before creating its window. Keep
            // Scaleform and the swap chain in physical pixels on scaled displays.
            const BOOL aware = SetProcessDPIAware();
            char logPath[MAX_PATH] = {};
            GetModuleFileNameA(hinst, logPath, MAX_PATH);
            char* slash = strrchr(logPath, '\\');
            if (slash) strcpy_s(slash + 1, sizeof(logPath) - (slash + 1 - logPath), "f4rt_111.log");
            else strcpy_s(logPath, "f4rt_111.log");
            g_log = _fsopen(logPath, "w", _SH_DENYNO);
            PLog("X3DAudio1_7 proxy attached to Fallout4.exe 1.11.240.0 (SizeOfImage=0x425A000)");
            PLog("Physical pixels: DPI request %d, process aware %d, desktop %dx%d",
                 aware, IsProcessDPIAware(), GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
            HMODULE dxgi = GetModuleHandleA("dxgi.dll");
            if (!dxgi) dxgi = LoadLibraryA("dxgi.dll");
            void* fn = dxgi ? reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory")) : nullptr;
            if (fn) {
                g_dxgiHook = safetyhook::create_inline(fn, reinterpret_cast<void*>(&Hook_CreateDXGIFactory));
                PLog("Armed post-SteamStub trigger on dxgi!CreateDXGIFactory (%p, active=%d)", fn, (int)g_dxgiHook.enabled());
            } else {
                PLog("ERROR: could not locate dxgi!CreateDXGIFactory");
            }
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log) { fclose(g_log); g_log = nullptr; }
    }
    return TRUE;
}
