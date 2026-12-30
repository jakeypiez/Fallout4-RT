#pragma once
// Forced into every file of hooks_test: the "own executable" is the mapped Fallout4.exe.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
extern HMODULE g_testImage;
inline HMODULE TestModule(const char* name) { return name ? (GetModuleHandleA)(name) : g_testImage; }
#define GetModuleHandleA(name) TestModule(name)
