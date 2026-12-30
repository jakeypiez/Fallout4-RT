// Installs every hook of the port on a real Fallout4.exe that is laid out in memory and never run: the hook sources as they
// are, a SafetyHook that only writes down what it is asked (safetyhook.hpp in this folder). Also refuses bad address files.
// Needs the executable: hooks_test.exe <Fallout4.exe>, with f4rt_addresses beside hooks_test.exe. build.ps1 does it all.
#include "test_image.h"
#include "../f4rt_common.h"
#include "../../f4_addrs.h"
#include <stdarg.h>
#include <set>
HMODULE g_testImage = nullptr; std::vector<uintptr_t> g_testHooks; static int g_bad = 0, g_ok = 0;
void InstallFallout4Hooks(void (*)(const char*, ...));
static void Log(const char* fmt, ...)
{
    char s[600]; va_list a; va_start(a, fmt); vsnprintf(s, sizeof s, fmt, a); va_end(a);
    if (strstr(s, "MISMATCH") || strstr(s, "FAILED") || strstr(s, "ERROR")) { ++g_bad; printf("  %s\n", s); } else if (strstr(s, ": OK")) ++g_ok;
}
static void Check(const char* what, bool ok) { printf("%-66s %s\n", what, ok ? "ok" : "FAILED"); if (!ok) ++g_bad; }
static int Try(const std::string& text, const IMAGE_NT_HEADERS* nt, std::string* why = nullptr)
{
    const wchar_t* const name = L"hooks_test_file.tmp"; FILE* f = nullptr; if (_wfopen_s(&f, name, L"wb") || !f) return -9; fwrite(text.data(), 1, text.size(), f); fclose(f);
    f4ext::State s; const int r = f4ext::ReadFileInto(name, nt, s); if (why) *why = s.note; DeleteFileW(name); return r;
}
int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) return 2;
    g_testImage = LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES); if (!g_testImage) { printf("cannot map the executable (%lu)\n", GetLastError()); return 2; }
    const f4ext::State& s = f4ext::Get(); printf("game: %s; %s\n", s.game.c_str(), s.note.c_str()); if (!s.ok) return 1;
    InstallFallout4Hooks(Log); printf("hooks: %d ok, %d bad\n", g_ok, g_bad);
    Check("95 hooks installed", g_ok == 95);
    Check("no two hooks at one place", std::set<uintptr_t>(g_testHooks.begin(), g_testHooks.end()).size() == g_testHooks.size());
    const auto& t = f4addr::Get(); Check("the renderer sees a 1.11 host", t.version == 111);
    if (!s.steam) {
        Check("the renderer's addresses are translated", t.rendererDataPtr == s.Find(0x38E13A0) && t.callMaterialRead == s.Find(0x17A95E0) && t.vtNiNode == s.Find(0x26849B8));
        Check("offsets in structures are not", t.tlsContextOff == 0xB20 && t.rendererLockInRdOff == 0x2580 && t.rtmHeld == 0xFE1);
        std::string good; { wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); std::wstring w(p); w = w.substr(0, w.rfind(L'\\') + 1);
            const std::string n = s.note; w += std::wstring(n.begin(), n.end()); FILE* f = nullptr; if (!_wfopen_s(&f, w.c_str(), L"rt") && f) { char b[4096]; size_t k; while ((k = fread(b, 1, sizeof b, f)) != 0) good.append(b, k); fclose(f); } }
        const auto* nt = f4ext::Headers(g_testImage); auto swap = [&](const char* a, const char* b) { std::string x = good; const size_t i = x.find(a); if (i != std::string::npos) x.replace(i, strlen(a), b); return x; };
        std::string why;
        Check("the file is read", Try(good, nt) == 1);
        Check("a file for another executable is passed over", Try(swap("image ", "image 0 "), nt) == 0);
        Check("a file cut off is refused", Try(good.substr(0, good.size() / 2), nt, &why) == -1); printf("    %s\n", why.c_str());
        Check("a file with a missing address is refused", Try(swap("\na ", "\n#a "), nt, &why) == -1); printf("    %s\n", why.c_str());
        Check("a file for another version of the port is refused", Try(swap("keys 2", "keys 3"), nt, &why) == -1);
        Check("a line of nonsense is refused", Try(swap("\na ", "\nzz "), nt, &why) == -1); printf("    %s\n", why.c_str());
        Check("a text that is no address file is passed over", Try("hello\n", nt) == 0);
    }
    if (!s.steam) Check("the right file is found among others (build.ps1 lays two beside it)", s.note.find("0-") == std::string::npos);
    printf(g_bad ? "FAILED\n" : "passed\n"); return g_bad != 0;
}
