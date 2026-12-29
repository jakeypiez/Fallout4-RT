// Tests metalrules.h without the game. With a file of material files ("length, bytes" one after the other, made by the owner of a game from it) it also counts what is judged how.
#define _CRT_SECURE_NO_WARNINGS
#include "metalrules.h"
#include <stdio.h>
#include <string>
#include <vector>
#include <map>
using namespace metal; static int bad = 0, n = 0;
static void Is(bool ok, const char* what) { ++n; if (!ok) { ++bad; printf("FAIL  %s\n", what); } }
static Clues Of(const char* root, const char* cube, const char* colour) { Clues c = {}; strcpy(c.root, root); strcpy(c.cube, cube); strcpy(c.colour, colour); c.mirrors = *cube != 0; c.scale = 1; return c; }
static void Put(std::string& s, const void* p, size_t k) { s.append((const char*)p, k); } static void Text(std::string& s, const char* t) { const unsigned k = (unsigned)strlen(t) + 1; Put(s, &k, 4); Put(s, t, k); }
int main(int argc, char** argv)
{
    Is(Has("a/rusty.dds", "^rust") && !Has("a/crusty.dds", "^rust") && Has("x_tin_d", "^tin$") && !Has("tint", "^tin$") && !Has("abc", "x|y"), "words and their edges");
    Is(Judge(Of("t/metaltemplate_wet.bgsm", "", "props/box_d.dds")) == kPlain, "a metal template");
    Is(Judge(Of("t/defaulttemplate_wet.bgsm", "x/mipblur_defaultoutside1_dielectric.dds", "interiors/metalpanel_d.dds")) == kNone, "the reflection image says it is none, whatever the name");
    Is(Judge(Of("", "x/mipblur_defaultoutside1_copper.dds", "props/pot_d.dds")) == kTinted, "copper by its reflection image"); Is(Judge(Of("", "x/metalchrome01cube_e.dds", "vehicles/car02_d.dds")) == kPlain && Judge(Of("", "x/metalchrome01cube_e.dds", "props/autochromeparts01_d.dds")) == kPolished, "chrome by its name, not by its reflection image alone"); Is(Judge(Of("t/metaltemplate_wet.bgsm", "", "setdressing/signage/advertsposters02_d.dds")) == kNone, "a poster made from the metal template");
    Is(Judge(Of("", "", "props/comicsandmagazines/awesometales/awesometales1_d.dds")) == kNone && Judge(Of("t/metaltemplate_wet.bgsm", "", "setdressing/woodcrate/woodcrate_d.dds")) == kNone && Judge(Of("", "x/metalchrome02cube_e.dds", "setdressing/signage/billboardbase01_d.dds")) == kPlain, "magazines, wooden crates and printed boards are none; the board's frame is");
    Is(Judge(Of("t/woodtemplate_wet.bgsm", "", "a/metalwood_d.dds")) == kNone, "wood by its template"); Is(Judge(Of("", "", "clothes/shirt_d.dds")) == kNone, "nothing said: none");
    Is(Judge(Of("t/metaltemplate_wet.bgsm", "", "actors/dog/dog_d.dds")) == kNone, "nothing that lives"); Is(Judge(Of("", "x/outside.dds", "actors/powerarmor/arm_d.dds")) == kPlain, "power armour");
    { Clues c = Of("t/metaltemplate_wet.bgsm", "", "a_d.dds"); c.blended = true; Is(Judge(c) == kNone, "nothing seen through"); }
    for (int k = 1; k <= 3; ++k) for (float s : { 0.f, 0.5f, 1.f, 80.f }) { const float m = Mark((Class)k, s) * 255; Is(m >= 223.99f && m < 235.01f, "marks lie in their range"); } Is(Clear(0.9f) * 255 < 223.5f && Clear(1) == 1 && Clear(0) == 0 && Clear(0.4f) == 0.4f, "other values keep out of it");
    { std::string s = "BGSM"; const unsigned two = 2; const float one = 1, half = 0.5f; char z[64] = {}; Put(s, &two, 4); Put(s, z, 24); Put(s, z, 1 + 8 + 1 + 1 + 2 + 2 + 1 + 5 + 4); s += '\1'; Put(s, &one, 4); s += '\0';
      for (const char* t : { "A\\B_d.dds", "n", "S.dds", "", "Cube.dds", "", "", "", "" }) Text(s, t); Put(s, z, 6); Put(s, &half, 4); Put(s, z, 5); s += '\1'; Put(s, z, 12); Put(s, &one, 4); Put(s, z, 32); Text(s, "Template\\MetalTemplate.bgsm");
      Clues c; Is(Read((const unsigned char*)s.data(), s.size(), c) && !strcmp(c.colour, "a/b_d.dds") && !strcmp(c.cube, "cube.dds") && c.mirrors && c.back == 0.5f && c.scale == 1 && !strcmp(c.root, "template/metaltemplate.bgsm"), "a file is read");
      for (size_t k = 0; k + 1 < s.size(); ++k) if (Read((const unsigned char*)s.data(), k, c)) { Is(false, "a file cut short is refused"); break; } }
    if (argc > 1) { FILE* f = fopen(argv[1], "rb"); unsigned k; std::vector<unsigned char> b; int read = 0, not_ = 0, had = 0; std::map<int, int> v; FILE* o = argc > 2 ? fopen(argv[2], "w") : nullptr;
        while (f && fread(&k, 4, 1, f) == 1) { b.resize(k); if (fread(b.data(), 1, k, f) != k) break; Clues c; if (!Read(b.data(), k, c)) { ++not_; continue; } ++read; const Class j = Judge(c); ++v[j]; if (j && c.back > 0) ++had; if (o) fprintf(o, "%d\t%s\t%s\t%s\t%g\t%g\n", j, c.colour, Leaf(c.root), c.mirrors ? Leaf(c.cube) : "", c.scale, c.back); }
        if (f) fclose(f); if (o) fclose(o); printf("%d files read, %d refused: none %d, metal %d, tinted %d, polished %d; metal with a light from behind of its own: %d\n", read, not_, v[0], v[1], v[2], v[3], had); }
    printf("metalrules: %d checks, %d failed\n", n, bad); return bad != 0;
}
