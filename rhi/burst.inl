// "burst NAME N [X Y W H]" in the F4RHI_CONSOLE list (a diagnostic; nothing runs unless the word is given). Part of f4rhi.cpp.
// N consecutive presented frames (at most 96) of a rectangle of the back buffer, copied by the GPU into textures of their own
// and written only when the last has been taken, so that the series does not change the pace of what it shows:
//   f4rhi_shots\NAME.burst   text line "burst W H N", then N times W x H RGBA8
//   f4rhi_shots\NAME.csv     one row a frame for every part of an actor (the player left out) or of a placed object within
//                            1200 units of the camera that moves: how old its registration is, whether it is in the top-level
//                            structure, how far the transform the rays use is from the object's own of that moment, its
//                            structure's version; one row a frame for every light of the lamp pass, with its owner.
// The word "shotlist" of the picture's frame number: column "present" (g_presentIndex) and "scene" (scene.frame).
#include <string>
struct BurstState { char name[64] = ""; int want = 0, taken = 0; UINT x = 0, y = 0, w = 1280, h = 960; UINT64 fromPresent = 0; std::vector<ComPtr<ID3D11Texture2D>> tex; std::string csv; bool armed = false; };
static BurstState g_burst;
struct BurstOwner { UINT ref, base; int type; char root[32]; };
static bool BurstFindOwner(const void* object, BurstOwner* o)   // up the parents to the first fade node whose user data is a reference (as LightFactsRead)
{
    __try {
        const char* p = static_cast<const char*>(object);
        for (int depth = 0; p && depth < 48; ++depth) {
            if ((*(const UINT64*)(p + 0x108) >> 14) & 1) { const char* r = *(const char* const*)(p + 0x110); if (r) { o->ref = *(const UINT*)(r + 0x14); o->type = *(const unsigned char*)(r + 0x1a); const char* b = *(const char* const*)(r + 0xe0); o->base = b ? *(const UINT*)(b + 0x14) : 0; return true; } }
            p = *(const char* const*)(p + 0x28);
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static bool BurstOn() { return g_burst.armed; }
static void BurstAsk(const char* args)   // main thread, the console list
{
    BurstState& b = g_burst; char name[64] = ""; int n = 0; UINT x = 0, y = 0, w = 0, h = 0;
    if (sscanf_s(args, "%63s %d %u %u %u %u", name, (unsigned)sizeof name, &n, &x, &y, &w, &h) < 2 || n < 1) { Log("console: burst NAME N [X Y W H]"); return; }
    strcpy_s(b.name, name); b.want = n > 96 ? 96 : n; b.taken = 0; b.x = x; b.y = y; b.w = w ? w : 1280; b.h = h ? h : 960; b.tex.clear(); b.fromPresent = g_presentIndex;
    b.csv = "kind,present,scene,ref,base,reftype,geometry,name,age,intop,version,built,stale,stalemove,px,py,pz,m0,m1,m2,m4,m5,m6,m8,m9,m10,vertices,radius,a,b,c\n"; b.csv.reserve(8u << 20); b.armed = true;
}
static void BurstFrame(ID3D11Texture2D* bb)   // frame thread, at the present
{
    BurstState& b = g_burst; if (!b.armed || !bb) return;
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d); ComPtr<ID3D11Device> device; bb->GetDevice(&device); ComPtr<ID3D11DeviceContext> cx; if (device) device->GetImmediateContext(&cx);
    if (!cx || (d.Format != DXGI_FORMAT_R8G8B8A8_UNORM && d.Format != DXGI_FORMAT_R10G10B10A2_UNORM && d.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) || b.x + b.w > d.Width || b.y + b.h > d.Height) { Log("burst %s: not taken (back buffer %u x %u, format %d)", b.name, d.Width, d.Height, (int)d.Format); b.armed = false; return; }
    if (b.tex.empty()) {   // all made before the first is taken
        D3D11_TEXTURE2D_DESC s = {}; s.Width = b.w; s.Height = b.h; s.MipLevels = s.ArraySize = 1; s.Format = d.Format; s.SampleDesc.Count = 1; s.Usage = D3D11_USAGE_STAGING; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (int k = 0; k < b.want; ++k) { ComPtr<ID3D11Texture2D> t; if (FAILED(device->CreateTexture2D(&s, nullptr, &t))) break; b.tex.push_back(t); }
        b.want = (int)b.tex.size(); b.fromPresent = g_presentIndex + 8; if (!b.want) { b.armed = false; Log("burst %s: no memory", b.name); } return; }
    if (g_presentIndex < b.fromPresent) return;
    const D3D11_BOX box = { b.x, b.y, 0, b.x + b.w, b.y + b.h, 1 }; cx->CopySubresourceRegion(b.tex[b.taken].Get(), 0, 0, 0, 0, bb, 0, &box);
    { char row[160]; snprintf(row, sizeof row, "P,%llu,%llu,0,0,0,0,picture %d,%.3f\n", (unsigned long long)g_presentIndex, (unsigned long long)scene.frame, b.taken, NowMs()); b.csv += row; }
    if (++b.taken < b.want) return;
    b.armed = false; char path[MAX_PATH]; CreateDirectoryA("f4rhi_shots", nullptr);
    snprintf(path, sizeof path, "f4rhi_shots\\%s.csv", b.name); FILE* f = nullptr; if (!fopen_s(&f, path, "wb") && f) { fwrite(b.csv.data(), 1, b.csv.size(), f); fclose(f); }
    snprintf(path, sizeof path, "f4rhi_shots\\%s.burst", b.name); f = nullptr; int wrote = 0;
    if (!fopen_s(&f, path, "wb") && f) { D3D11_TEXTURE2D_DESC td; b.tex[0]->GetDesc(&td); fprintf(f, td.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? "burst %u %u %d hdr10\n" : "burst %u %u %d\n", b.w, b.h, b.want);   // (hdr10: four bytes a pixel as well, 10 bits a channel, PQ, BT.2020)
        for (auto& t : b.tex) { D3D11_MAPPED_SUBRESOURCE m; if (FAILED(cx->Map(t.Get(), 0, D3D11_MAP_READ, 0, &m))) break; if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {   // HDR output: the game's gamma-encoded signal, 1 = paper white; written as eight bits, what is brighter clips
                static std::vector<unsigned char> to8; if (to8.empty()) { to8.resize(65536); for (UINT i = 0; i < 65536; ++i) { const UINT e = i >> 10 & 31; const float v = i & 0x8000 ? 0.f : e == 0 ? (i & 1023) * 5.9604645e-8f : e == 31 ? 65504.f : ldexpf((float)(1024 + (i & 1023)), (int)e - 25); to8[i] = v > 0 ? (unsigned char)(v >= 1 ? 255 : v * 255 + 0.5f) : 0; } }
                std::vector<unsigned char> row((size_t)b.w * 4, 255); for (UINT y = 0; y < b.h; ++y) { const unsigned short* s = reinterpret_cast<const unsigned short*>(static_cast<const char*>(m.pData) + (size_t)m.RowPitch * y); for (UINT x = 0; x < b.w; ++x) for (int k = 0; k < 3; ++k) row[x * 4 + k] = to8[s[x * 4 + k]]; fwrite(row.data(), 4, b.w, f); } }
            else for (UINT y = 0; y < b.h; ++y) fwrite(static_cast<const char*>(m.pData) + (size_t)m.RowPitch * y, 4, b.w, f); cx->Unmap(t.Get(), 0); ++wrote; }
        fclose(f); }
    Log("burst %s: %d of %d consecutive frames written (%u x %u at %u, %u)", b.name, wrote, b.want, b.w, b.h, b.x, b.y); b.tex.clear(); b.csv.clear();
}
static bool BurstNear(const float* p) { const float d[3] = { p[0] - g_cameraPos[0], p[1] - g_cameraPos[1], p[2] - g_cameraPos[2] }; return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 1200.f * 1200.f; }
static void BurstRow(char kind, const void* g0, const BurstOwner& o, UINT64 age, int inTop, UINT64 version, UINT64 built, float stale, float move, const float* xf, UINT vertices, float radius, float a, float b2, float c)
{
    char name[48] = ""; ReadName(static_cast<const char*>(g0), name, sizeof name); for (char* s = name; *s; ++s) if (*s == ',') *s = ';'; static const float zero[16] = {}; const float* m = xf ? xf : zero; char row[700];
    snprintf(row, sizeof row, "%c,%llu,%llu,%08x,%08x,%02x,%p,%s,%llu,%d,%llu,%llu,%.5f,%.4f,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%u,%.1f,%.4f,%.4f,%.4f\n", kind, (unsigned long long)g_presentIndex, (unsigned long long)scene.frame, o.ref, o.base, o.type, g0, name,
        (unsigned long long)age, inTop, (unsigned long long)version, (unsigned long long)built, stale, move, m[12], m[13], m[14], m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], vertices, radius, a, b2, c); g_burst.csv += row;
}
static void BurstInstances()   // frame thread, the instance table held, after the walk that put the instances into the top-level structure
{
    if (!g_burst.armed) return; LifeRead life; UINT count = 0;
    for (auto& e : scene.instances) { if ((++count & 255) == 0) life.Breath(); const SceneInstance& i = e.second; if (!BurstNear(i.xf + 12) || LifeDead(e.first)) continue;
        BurstOwner o = {}; if (!BurstFindOwner(e.first, &o) || o.ref == 0x14 || (o.type != 0x41 && o.type != 0x40)) continue;
        float now[16]; if (!ReadWorldTransform(e.first, now)) continue; float worst = 0, move = 0; for (int k = 0; k < 11; ++k) if ((k & 3) != 3) worst = (std::max)(worst, fabsf(now[k] - i.xf[k])); for (int k = 12; k < 15; ++k) move = (std::max)(move, fabsf(now[k] - i.xf[k]));
        if (o.type == 0x40 && worst < 1e-5f && move < 1e-3f) continue;
        const bool depth = !(scene.depthWritersOnly && !i.glass && !i.caster && !(i.hints & (3u << 25)) && !(i.depthHintAt && scene.frame + 1 - i.depthHintAt <= 8)); const bool mesh = scene.blas.find(i.key) != scene.blas.end();
        BurstRow('I', e.first, o, scene.frame - i.lastSeen, depth && mesh, i.caster, i.tile, worst, move, i.xf, i.key.vertices, i.radius, i.alphaRef, i.glass ? 1.f : 0.f, i.emissive[0] + i.emissive[1] + i.emissive[2]); }
}
static void BurstSkinned(const void* geometry, const SkinnedEntry& e, int inTop)   // frame thread, the skinned table held
{
    if (!g_burst.armed || e.world.empty() || !BurstNear(e.world.data()) || LifeDead(geometry)) return;
    BurstOwner o = {}; if (!BurstFindOwner(geometry, &o) || o.ref == 0x14) return;
    float xf[16] = {}; memcpy(xf + 12, e.world.data(), 12); { const auto ago = [](UINT64 at) { return at == ~0ull ? -99.f : (float)((long long)scene.frame - (long long)at); }; xf[0] = (float)(e.hints >> 25 & 3); xf[1] = ago(e.claimed); xf[2] = ago(e.fed); xf[4] = ago(e.depthHintAt); xf[5] = ago(e.looked); }   /* hints 25 and 26; frames since the claim, the feed's own claim, the depth hint, the feed's look */ float sum = 0; for (size_t k = 0; k < e.world.size(); k += 37) sum += fabsf(e.world[k] - e.world[k % 3]);
    BurstRow('S', geometry, o, scene.frame - e.lastSeen, inTop, e.version, e.builtVersion, 0, 0, xf, (UINT)(e.world.size() / 3), sum, (float)e.updates, (float)(GameFrame() - e.poseFrame), 0);
}
static void BurstLights(const void* const* keys, const rtp::Light* lights, const unsigned char* cls, UINT n, const float* posAdjust)   // frame thread, the lamp pass's list as it goes to the shader
{
    if (!g_burst.armed) return;
    for (UINT k = 0; k < n; ++k) { const rtp::Light& l = lights[k]; float xf[16] = {}; for (int r = 0; r < 3; ++r) xf[12 + r] = l.pos[r] + posAdjust[r]; xf[0] = l.axis[0]; xf[1] = l.axis[1]; xf[2] = l.axis[2]; xf[4] = l.color[0]; xf[5] = l.color[1]; xf[6] = l.color[2]; xf[8] = l.cosOuter; xf[9] = l.exponent;
        const void* ni = nullptr; __try { ni = *(const void* const*)(static_cast<const char*>(keys[k]) + 0xb8); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        BurstOwner o = {}; if (ni) BurstFindOwner(ni, &o); BurstRow('L', ni ? ni : keys[k], o, k, cls[k], l.flags & 0xffff, 0, 0, 0, xf, 0, l.radius, (float)(l.flags >> rtp::LIGHT_SKIP_SHIFT & 63) * 4, l.color[0] + l.color[1] + l.color[2], 0); }
}
