#pragma once
// Address files: let the 1.11 port run on builds of Fallout4.exe other than the Steam one it was written against.
//
// The code keeps the Steam 1.11.240.0 addresses everywhere, as names of places. For another build of the same source
// (the Epic Games Store's, or a later one), a file in <game>\f4rt_addresses\*.txt says where each of these places is:
//
//     f4rt-addresses 1                          format
//     game Epic 1.11.240.0                      for people and the log
//     image 6A72811E 03494BBA 0421E000          TimeDateStamp CheckSum SizeOfImage of the executable it is for
//     keys 208 0123456789ABCDEF                 how many addresses, and a hash of which (f4_extern_keys.h)
//     a 038E13A0 038DEF20                       Steam address, address here
//     s 01824E60 E8CB2D9F00                     the bytes at that place here (Steam address, bytes)
//     end
//
// Any number of files may lie there: the one whose image line names the running executable is used, the others are left
// alone. No file, a damaged one or one made for another version of the port: no translation, and nothing is hooked.
// Files are made by devtools\addresses\make_addresses.py from the user's own executable.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "f4_extern_keys.h"

namespace f4ext {

struct Signature { uint32_t rva; std::vector<uint8_t> bytes; };
struct State {
    bool steam = false, ok = false;   // ok: the addresses can be used, as they are (steam) or through the file
    std::string game, note;           // what the file calls the game; what the search found, for the log
    enum : uint32_t { kSlots = 2048 };
    uint32_t key[kSlots] = {}, value[kSlots] = {}; uint32_t count = 0;
    std::vector<Signature> signatures;
    static uint32_t Slot(uint32_t k) { return (k * 2654435761u) >> 21; }
    void Put(uint32_t k, uint32_t v) { uint32_t i = Slot(k); while (key[i] && key[i] != k) i = (i + 1) % kSlots; if (!key[i]) ++count; key[i] = k; value[i] = v; }
    uint32_t Find(uint32_t k) const { for (uint32_t i = Slot(k); key[i]; i = (i + 1) % kSlots) if (key[i] == k) return value[i]; return 0; }
};

inline const IMAGE_NT_HEADERS* Headers(HMODULE module)
{
    const char* const b = reinterpret_cast<const char*>(module); if (!b) return nullptr;
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(b); if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(b + dos->e_lfanew); return nt->Signature == IMAGE_NT_SIGNATURE ? nt : nullptr;
}

// 0: for another executable. 1: read into `to`. -1: for this executable, but not usable (why: to.note)
inline int ReadFileInto(const std::wstring& path, const IMAGE_NT_HEADERS* nt, State& to)
{
    FILE* f = nullptr; if (_wfopen_s(&f, path.c_str(), L"rt") || !f) return 0;
    char line[512]; unsigned format = 0, stamp = 0, sum = 0, size = 0, keys = 0; unsigned long long hash = 0; bool image = false, end = false, bad = false; std::string game;
    std::vector<std::pair<uint32_t, uint32_t>> pairs; std::vector<Signature> signatures; int number = 0, badLine = 0;
    while (!end && fgets(line, sizeof line, f)) {
        ++number; line[strcspn(line, "\r\n")] = 0; if (!line[0] || line[0] == '#') continue;
        unsigned a = 0, b = 0; int at = 0;
        if (number == 1 || !format) { if (sscanf_s(line, "f4rt-addresses %u", &format) != 1 || format != 1) { fclose(f); return 0; } }
        else if (!strncmp(line, "game ", 5)) game = line + 5;
        else if (!strncmp(line, "image ", 6)) {
            if (sscanf_s(line, "image %x %x %x", &stamp, &sum, &size) != 3 || stamp != nt->FileHeader.TimeDateStamp || sum != nt->OptionalHeader.CheckSum || size != nt->OptionalHeader.SizeOfImage) { fclose(f); return 0; }
            image = true;
        }
        else if (!image) { fclose(f); return 0; }
        else if (!strncmp(line, "keys ", 5)) { if (sscanf_s(line, "keys %u %llx", &keys, &hash) != 2) bad = true; }
        else if (line[0] == 'a' && sscanf_s(line, "a %x %x", &a, &b) == 2 && a && b && b < size) pairs.push_back({ a, b });
        else if (line[0] == 's' && sscanf_s(line, "s %x %n", &a, &at) == 1 && at) {
            Signature s; s.rva = a; const char* p = line + at; unsigned v = 0;
            while (p[0] && p[1] && sscanf_s(p, "%2x", &v) == 1) { s.bytes.push_back(static_cast<uint8_t>(v)); p += 2; }
            if (*p || s.bytes.empty()) bad = true; else signatures.push_back(std::move(s));
        }
        else if (!strcmp(line, "end")) end = true;
        else bad = true;
        if (bad) { badLine = number; break; }
    }
    fclose(f); if (!image) return 0;
    char why[200] = "";
    if (bad) sprintf_s(why, "line %d cannot be read", badLine);
    else if (!end) sprintf_s(why, "it is cut off (no line 'end')");
    else if (keys != kKeyCount || hash != kKeyHash || pairs.size() != kKeyCount) sprintf_s(why, "it was made for another version of this mod (%zu addresses, %u wanted): make it again", pairs.size(), kKeyCount);
    if (why[0]) { to.note = why; return -1; }
    for (const auto& p : pairs) to.Put(p.first, p.second);
    if (to.count != kKeyCount) { to.note = "an address stands in it twice"; return -1; }
    to.signatures = std::move(signatures); to.game = game; return 1;
}

inline const State& Get()
{
    static const State* const state = []() -> const State* {
        State* s = new State; const HMODULE module = GetModuleHandleA(nullptr); const IMAGE_NT_HEADERS* const nt = Headers(module); if (!nt) return s;
        if (nt->FileHeader.TimeDateStamp == 0x6A727FCCu && nt->OptionalHeader.CheckSum == 0x034C8BF9u && nt->OptionalHeader.SizeOfImage == 0x425A000u) { s->steam = s->ok = true; s->game = "Steam 1.11.240.0"; s->note = "built in"; return s; }
        wchar_t exe[MAX_PATH] = {}; const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH); wchar_t* const slash = n && n < MAX_PATH ? wcsrchr(exe, L'\\') : nullptr; if (!slash) return s;
        slash[1] = 0; const std::wstring dir = std::wstring(exe) + L"f4rt_addresses\\"; WIN32_FIND_DATAW found; int files = 0; std::string refused;
        const HANDLE h = FindFirstFileW((dir + L"*.txt").c_str(), &found);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                ++files; char name[MAX_PATH] = ""; WideCharToMultiByte(CP_UTF8, 0, found.cFileName, -1, name, sizeof name, nullptr, nullptr);
                State* const t = new State; const int r = ReadFileInto(dir + found.cFileName, nt, *t);
                if (r > 0) { t->ok = true; t->note = std::string("f4rt_addresses\\") + name; FindClose(h); delete s; return t; }
                if (r < 0) refused += std::string(refused.empty() ? "" : "; ") + name + ": " + t->note;
                delete t;
            } while (FindNextFileW(h, &found));
            FindClose(h);
        }
        char text[200]; sprintf_s(text, "no usable address file for this executable (image %08X %08X %08X; %d file(s) in f4rt_addresses)", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.CheckSum, nt->OptionalHeader.SizeOfImage, files);
        s->note = text; if (!refused.empty()) s->note += "; refused: " + refused;
        return s;
    }();
    return *state;
}

// The address here of a place named by its Steam address; 0 when it is not known.
inline size_t Map(size_t steam) { const State& s = Get(); return s.steam ? steam : s.ok ? s.Find(static_cast<uint32_t>(steam)) : 0; }

// The bytes a file gives for a place, or null (Steam, or none given: the port's own are right then).
inline const std::vector<uint8_t>* Bytes(size_t steam) { for (const Signature& s : Get().signatures) if (s.rva == steam) return &s.bytes; return nullptr; }

} // namespace f4ext
