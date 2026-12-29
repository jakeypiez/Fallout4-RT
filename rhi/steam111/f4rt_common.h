#pragma once
// Shared hook infrastructure for Fallout 4 1.11.240.0 runtime port of Fallout4-RT.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include <safetyhook.hpp>

extern void (*g_log)(const char*, ...);
extern uintptr_t g_exe;
extern HMODULE g_f4rhi;
extern std::vector<safetyhook::InlineHook> g_inlineHooks;
extern std::vector<safetyhook::MidHook> g_midHooks;

bool CheckBytes(size_t rva, const uint8_t* expected, size_t n, const char* name);
bool HookIatSlot(size_t iatRva, void* replacement, const char* name);
bool AddMidHook(size_t rva, const uint8_t* sig, size_t sigLen, safetyhook::MidHookFn fn, const char* name);
bool AddInlineHook(size_t rva, const uint8_t* sig, size_t sigLen, void* dest, safetyhook::InlineHook& out, const char* name);

template <typename Fn>
inline Fn ResolveRhi(const char* name) {
    if (!g_f4rhi) return nullptr;
    return reinterpret_cast<Fn>(GetProcAddress(g_f4rhi, name));
}

// Engine global helpers for Fallout 4 1.11.240.0
inline void* Fo4RendererData()        { return *reinterpret_cast<void**>(g_exe + 0x038E13A0); }
inline void* Fo4RenderTargetManager() { return reinterpret_cast<void*>(g_exe + 0x02F4D750); }
inline void* Fo4MainContext()         { return *reinterpret_cast<void**>(g_exe + 0x038E1398); }
inline void* Fo4Renderer()            { return reinterpret_cast<void*>(g_exe + 0x03A25D00); }

// Hook group installers
void InstallRtSceneHooks();
void InstallDlssUiHooks();
void InstallVisibilityHooks();
void InstallTextureHooks();
void InstallAspectHooks();
