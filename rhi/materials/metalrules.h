// May this material be metal? Decided once for each material file (BGSM), from what the file itself says: the template it was made from, the reflection image it
// names, its paths. Nothing here holds a list of the game's files; hand corrections are kNever / kAlways below. Tested without the game by metalrules_test.cpp.
// A tinted specular colour is no clue in this game: food, eyes and leaves have it as well.
#pragma once
#include <ctype.h>
#include <string.h>
namespace metal {
enum Class { kNone = 0, kPlain = 1, kTinted = 2, kPolished = 3 };   // kTinted: copper, bronze, brass, gold: orange and yellow are the metal's own colour, not rust or paint. kPolished: chrome: light grey is metal as well
struct Clues { char root[200], cube[200], colour[200], shine[200]; bool mirrors, blended, hair, decal; float scale, back; };   // paths in lower case with '/'; scale: the material's specular scale; back: its light from behind

static inline bool Has(const char* s, const char* words)   // one of the words, parted by '|', is in s; a word that begins with '^' must not follow a letter, one that ends with '$' none may follow
{
    for (const char* w = words; *w;) {
        const char* e = strchr(w, '|'); if (!e) e = w + strlen(w);
        const bool from = *w == '^', to = e[-1] == '$'; const char* a = w + from; const size_t n = (size_t)(e - to - a);
        for (const char* p = s; (p = strstr(p, "")) != nullptr && *p; ++p) if (!strncmp(p, a, n) && (!from || p == s || !isalpha((unsigned char)p[-1])) && (!to || !isalpha((unsigned char)p[n]))) return true;
        w = *e ? e + 1 : e;
    }
    return false;
}
static inline const char* Leaf(const char* path) { const char* s = strrchr(path, '/'); return s ? s + 1 : path; }

static const char* const kNever = "viciousdog|/mongrel|anglerspit|/lure|barnacle|poster|thatch|tarpaper|tires|babybook|windowglass|glasswindow|diamondwindows|potatocrisps|subwayticket|operatorssuit|vaultsuit|grognak|stingwingnest|inquisitorhood"
    "|comicsandmagazines|woodcrate|glassdiff|glasstile|rubberfloor|butchermeat|radstagstew|platesettings_d|platesettingsplastic|porcelain|hairbrush|fiberglass|coastsand|wooden|receiverleather|institutecouch|institutebed|bedroombed"
    "|monkoutfit|overseermaps|xraylightbox|billboards|signbanner|04banner|suitpackage|vfloortiles|coastalraider|gassign|paddleball|pictureframes|groundcables";   // made from a metal template or with a metal's reflection, and are not
static const char* const kAlways = "";
static const char* const kMetalWords = "metal|steel|^iron$|chrome|copper|brass|bronze|alumin|^mtl|^rust|silver|^tin$|^girder|^rebar";
static const char* const kOtherWords = "wood|plank|concrete|brick|cloth|fabric|leather|skin|plaster|paper|rock|dirt|grass|tree|leaf|leaves|plastic|rubber|glass|ceramic|carpet|ground|^mud|hair|flesh|bone|stone|marble|food|meat|^eye|poster|book|blood|bark|vine|flower";
static const char* const kMachines = "powerarmor|createabot|robot|assaultron|protectron|sentrybot|mrhandy|handy|turret|vertibird|libertyprime|/synth|eyebot|roboticarm|/vehicles/|^vehicles/|prydwen|interiors/vault|setdressing/vault|^weapons/|/weapons/|airport|^armor/metal|submarine|^ship";

static inline Class Judge(const Clues& c)
{
    if (c.blended || c.hair || c.decal) return kNone;
    const char* const root = Leaf(c.root), * const cube = c.mirrors ? Leaf(c.cube) : "";
    if (*kAlways && Has(c.colour, kAlways)) return kPlain;
    if (Has(c.colour, kNever)) return kNone;
    const bool alive = Has(c.colour, "^actors/|/actors/") && !Has(c.colour, kMachines);
    int say = 0;   // the reflection image knows best, then the template, then the name
    if (Has(cube, "dielectric|dialectric|^mud|glass|eye|window|irides")) say = -1;
    else if (Has(cube, "metal|chrome|bronze|copper|brass|steel|gold")) say = 1;
    else if (Has(root, "metal")) say = 1;
    else if (Has(root, "wood|brick|dirt|leaf|cloth|grass|rock|asphalt|plastic|skin|concrete|fur|rubber|mud|outfit|creature")) say = -1;
    else if (Has(root, "vehicle")) say = 1;
    else if (Has(c.colour, kOtherWords)) say = -1;
    else if (Has(c.colour, kMetalWords)) say = 1;
    else if (Has(c.colour, kMachines)) say = c.mirrors || Has(c.colour, "weapons/") ? 1 : -1;
    if (say <= 0 || alive) return kNone;
    if (Has(cube, "bronze|copper|brass|gold") || (Has(c.colour, "copper|brass|bronze|^gold$") && !Has(c.colour, "painted"))) return kTinted;
    return Has(c.colour, "chrome|shoppingcart") ? kPolished : kPlain;   // (a chrome reflection image alone is no sign: whole painted cars, sinks and washing machines name one)
}

// The mark: a value of the material's light from behind (fBackLightPower), which the prepass writes into the albedo target's alpha. Metal has none of its own
// (0 in 99 of 100 such files). 224 .. 235 of 255: class and how strongly the material is told to shine, four steps. metal.hlsli reads it.
static const int kFirst = 224;
static inline float Mark(Class k, float scale) { const int step = scale <= 0.35f ? 0 : scale <= 0.65f ? 1 : scale <= 1.05f ? 2 : 3; return (kFirst + (k - 1) * 4 + step) / 255.0f; }
static inline float Clear(float back) { return back > 223.5f / 255 && back < 236.5f / 255 ? 223.0f / 255 : back; }   // another material's own value that would read as a mark

// The binary material file as the game's own reader (exe+0x27bf030) goes through it. False: not one, or not a lighting material.
static inline bool Read(const unsigned char* b, size_t size, Clues& c)
{
    size_t i = 0; bool ok = true;
    const auto Take = [&](void* to, size_t n) { if (!ok || i + n > size) { ok = false; memset(to, 0, n); return; } memcpy(to, b + i, n); i += n; };
    const auto Skip = [&](size_t n) { i += n; if (i > size) ok = false; };
    const auto Byte = [&] { unsigned char v; Take(&v, 1); return v; }; const auto Number = [&] { unsigned v; Take(&v, 4); return v; }; const auto Real = [&] { float v; Take(&v, 4); return v; };
    const auto Text = [&](char (&to)[200]) { const unsigned n = Number(); to[0] = 0; if (!ok || n > 512 || i + n > size) { ok = false; return; } const unsigned m = n < 199 ? n : 199; for (unsigned k = 0; k < m; ++k) { const char x = (char)tolower(b[i + k]); to[k] = x == '\\' ? '/' : x; } to[m] = 0; i += n; };
    c = {}; if (size < 80 || memcmp(b, "BGSM", 4)) return false; i = 4;
    const unsigned version = Number(); if (version > 2) return false;
    Skip(4 + 16 + 4); c.blended = Byte() != 0; Skip(4 + 4 + 1); Byte(); Skip(2 + 2); c.decal = Byte() != 0; Skip(5); Skip(4); c.mirrors = Byte() != 0; Skip(4); Skip(1);
    char other[200]; Text(c.colour); Text(other); Text(c.shine); Text(other); Text(c.cube); for (int k = 0; k < 4; ++k) Text(other);
    Skip(2 + 4); c.back = Real(); Skip(1 + 4); const bool shines = Byte() != 0; Skip(12); c.scale = Real(); if (!shines) c.scale = 0; Skip(4 + 4 + 24); Text(c.root);
    if (!c.cube[0]) c.mirrors = false;
    return ok;
}
}   // namespace metal
