// Offline test of the options window (rhi\options\options_window.inl) without the game and without a device: the DLL is
// loaded from the folder of this program (a scratch copy; run.ps1 puts it there) with F4RHI_OPTIONS_WINDOW=2, driven by
// made-up keys and clicks through F4RHI_OptionsWindowTest, and every page is drawn into window_<n>.bmp beside it.
// What it cannot show: the game's side (its input held back, the pause menu closed, the world stopped, the picture on screen).
#include "../options.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

int main()
{
    char path[MAX_PATH]; GetModuleFileNameA(nullptr, path, MAX_PATH); char* const file = strrchr(path, '\\') + 1; const size_t room = MAX_PATH - (file - path); strcpy_s(file, room, "f4rhi.dll");
    SetEnvironmentVariableA("F4RHI_OPTIONS_INGAME", "1"); SetEnvironmentVariableA("F4RHI_OPTIONS_WINDOW", "2"); SetEnvironmentVariableA("F4RHI_INI", "0");
    HMODULE dll = LoadLibraryA(path); if (!dll) { printf("FAIL: %s did not load (error %lu)\n", path, GetLastError()); return 1; }
    auto word = reinterpret_cast<int (__cdecl*)(const char*)>(GetProcAddress(dll, "F4RHI_OptionsWindowTest"));
    auto find = reinterpret_cast<int (__cdecl*)(const char*)>(GetProcAddress(dll, "F4RHI_OptionFind"));
    auto get = reinterpret_cast<int (__cdecl*)(int, char*, int)>(GetProcAddress(dll, "F4RHI_OptionGet"));
    struct Row { unsigned size; unsigned id; int movieType; int choiceCount; double value; const char* text; const char* choices[8]; };
    auto rowOf = reinterpret_cast<int (__cdecl*)(int, Row*)>(GetProcAddress(dll, "F4RHI_OptionsMenuRow"));
    auto change = reinterpret_cast<int (__cdecl*)(unsigned, double)>(GetProcAddress(dll, "F4RHI_OptionsMenuChange"));
    if (!word || !find || !get || !rowOf || !change) { printf("FAIL: an export is missing\n"); return 1; }
    const auto is = [&](const char* name, const char* want) { char v[64] = ""; get(find(name), v, sizeof v); if (!_stricmp(v, want)) return true; printf("  %s is %s, wanted %s\n", name, v, want); return false; };

    // the game's Display list: three rows, the third opens the window
    Row r = {}; r.size = sizeof r; int rows = 0; while (rows < 64 && rowOf(rows, &r)) ++rows; CHECK(rows == 3);
    CHECK(rowOf(0, &r) && r.id == 0xFF400000u + find("F4RHI_DLSS")); CHECK(rowOf(1, &r) && r.id == 0xFF400000u + find("F4RHI_FG")); CHECK(rowOf(2, &r) && r.id == 0xFF4000F0u && r.movieType == 1 && r.choiceCount == 3 && r.value == 1 && !strcmp(r.choices[1], "Open"));
    CHECK(!word("page 1")); CHECK(change(0xFF4000F0u, 1.0) == 1); CHECK(!word("page 1")); CHECK(change(0xFF4000F0u, 2.0) == 1); CHECK(change(0xFF4000F0u, 0.0) == 0);   // open already

    // keys: down to the third row of Ray tracing (soft shadows; the quality and the sun's shadows stand above it), off and on again; nothing beyond the ends
    CHECK(is("F4RHI_SOFTSHADOWS", "1")); CHECK(word("press 0 28")); CHECK(word("press 0 28")); CHECK(word("press 0 25")); CHECK(is("F4RHI_SOFTSHADOWS", "0")); word("press 0 25"); CHECK(is("F4RHI_SOFTSHADOWS", "0")); word("press 0 d"); CHECK(is("F4RHI_SOFTSHADOWS", "1"));
    // a row whose need is not met does not move
    word("press 0 26"); word("press 0 d"); CHECK(is("F4RHI_SHADOWS", "0")); word("press 0 28"); word("press 0 25"); CHECK(is("F4RHI_SOFTSHADOWS", "1")); word("press 0 26"); word("press 0 d"); CHECK(is("F4RHI_SHADOWS", "1"));
    // the controller: page on, a choice, page back
    word("page 4"); word("row 6"); word("press 2 8"); CHECK(is("F4RHI_FPSCAP", "60")); word("press 2 4"); CHECK(is("F4RHI_FPSCAP", "0")); word("press 2 100"); word("press 2 200");
    // reset: asks once, then does it
    word("row 0"); word("press 0 27"); CHECK(is("F4RHI_DLSS", "balanced")); word("press 0 52"); CHECK(is("F4RHI_DLSS", "balanced")); word("press 0 52"); CHECK(is("F4RHI_DLSS", "quality"));
    // every page has room for its rows and can be drawn, at two sizes
    for (int size = 0; size < 2; ++size) for (int p = 0; p < 6; ++p) { char w[MAX_PATH + 32]; sprintf_s(w, "page %d", p); CHECK(word(w)); strcpy_s(file, room, ""); sprintf_s(w, "picture %swindow_%d%s.bmp %d %d", path, p, size ? "_small" : "", size ? 1920 : 3840, size ? 1080 : 2160); CHECK(word(w)); }
    // a click on Close
    word("page 0"); word("picture NUL 3840 2160"); CHECK(word("mouse 1400 1570")); CHECK(!word("page 1"));
    printf("options window test: %s\n", g_fail ? "FAILED" : "passed"); return g_fail ? 1 : 0;
}
