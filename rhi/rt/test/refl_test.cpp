// Standalone test of the ray-traced reflections in rhi\rt\ (rt_reflect.*; check R12): no game, no window.
// A scene on the NVIDIA adapter: a floor whose left half is as smooth as the game's materials get (gloss 1) and whose
// right half is glossy (gloss 0.6), a checkered back wall with a smooth panel on it, three boxes (one glowing, one that
// can move), a rough strip of floor, and behind the camera, where the picture never shows it, a yellow wall under a
// lamp. The test's shaders (refl_test.hlsl) draw the G-buffer the game would hand over, in the game's conventions,
// into the top-left `scale` of full-size targets with a jittered projection when asked, and the lit picture that is
// next frame's "last frame's lit colour". The pass's output is compared with a reference computed another way.
// Then GPU time per pass at the size given. Exit code 0 when every check passes.
// Build: rhi\rt\test\build_refl.ps1. Run: rhi\out\rt\refl_test.exe [output folder] [-size W H] [-time]
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <vector>
#include <string>
#include <map>
#include <algorithm>
#include <functional>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include "../rt_reflect.h"
#include "refl_test_gbuffer_cs.h"
#include "refl_test_gmaterial_cs.h"
#include "refl_test_composite_cs.h"
#include "refl_test_reference_cs.h"

using Microsoft::WRL::ComPtr;
static UINT W = 1920, H = 1080;   // the "game's" target size
static float gScale = 1;          // the share of it rendered into
static UINT RW() { return (std::max)(1u, (UINT)std::floor(W * gScale)); }
static UINT RH() { return (std::max)(1u, (UINT)std::floor(H * gScale)); }
static const float kPi = 3.14159265f;

// ---- small maths -----------------------------------------------------------------------------------------------------
struct V3 { float x, y, z; };
static V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
static float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static V3 Norm(V3 a) { float l = std::sqrt(Dot(a, a)); return a * (1 / l); }
static void Mul4(const double* a, const double* b, double* o) { for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) { double s = 0; for (int k = 0; k < 4; ++k) s += a[r * 4 + k] * b[k * 4 + c]; o[r * 4 + c] = s; } }
static bool Invert4(const double* m, double* out)
{
    double a[4][8];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 8; ++c) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int i = 0; i < 4; ++i) {
        int p = i; for (int r = i + 1; r < 4; ++r) if (std::fabs(a[r][i]) > std::fabs(a[p][i])) p = r;
        if (std::fabs(a[p][i]) < 1e-12) return false;
        for (int c = 0; c < 8; ++c) std::swap(a[i][c], a[p][c]);
        double d = a[i][i]; for (int c = 0; c < 8; ++c) a[i][c] /= d;
        for (int r = 0; r < 4; ++r) if (r != i) { double f = a[r][i]; for (int c = 0; c < 8; ++c) a[r][c] -= f * a[i][c]; }
    }
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) out[r * 4 + c] = a[r][c + 4];
    return true;
}
static unsigned short ToHalf(float f)
{
    UINT x; memcpy(&x, &f, 4); UINT sign = (x >> 16) & 0x8000; int e = (int)((x >> 23) & 0xff) - 127 + 15; UINT m = x & 0x7fffff;
    if (e <= 0) { if (e < -10) return (unsigned short)sign; m = (m | 0x800000) >> (1 - e); return (unsigned short)(sign | ((m + 0x1000) >> 13)); }
    if (e >= 31) return (unsigned short)(sign | 0x7c00);
    return (unsigned short)(sign | (e << 10) | ((m + 0x1000) >> 13));
}
static float FromHalf(unsigned short h)
{
    UINT s = (h & 0x8000u) << 16, e = (h >> 10) & 31, m = h & 1023, x;
    if (e == 0) { if (!m) x = s; else { e = 1; while (!(m & 1024)) { m <<= 1; --e; } m &= 1023; x = s | ((e + 112) << 23) | (m << 13); } }
    else if (e == 31) x = s | 0x7f800000 | (m << 13);
    else x = s | ((e + 112) << 23) | (m << 13);
    float f; memcpy(&f, &x, 4); return f;
}
static UINT OctEncode(V3 n)
{
    float l = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z); float x = n.x / l, y = n.y / l;
    if (n.z < 0) { float ox = (1 - std::fabs(y)) * (x >= 0 ? 1.f : -1.f), oy = (1 - std::fabs(x)) * (y >= 0 ? 1.f : -1.f); x = ox; y = oy; }
    UINT a = (UINT)std::lround((x * 0.5f + 0.5f) * 65535), b = (UINT)std::lround((y * 0.5f + 0.5f) * 65535);
    return a | (b << 16);
}

// ---- pictures --------------------------------------------------------------------------------------------------------
struct Img { int w = 0, h = 0; std::vector<float> p; float* at(int x, int y) { return &p[((size_t)y * w + x) * 4]; } const float* at(int x, int y) const { return &p[((size_t)y * w + x) * 4]; } };
static UINT Crc(const unsigned char* d, size_t n, UINT c = 0)
{
    static UINT t[256]; if (!t[1]) for (UINT i = 0; i < 256; ++i) { UINT k = i; for (int j = 0; j < 8; ++j) k = (k & 1) ? 0xedb88320u ^ (k >> 1) : k >> 1; t[i] = k; }
    c = ~c; for (size_t i = 0; i < n; ++i) c = t[(c ^ d[i]) & 255] ^ (c >> 8); return ~c;
}
// A PNG without compression, v^(1/2.2), of the top-left w x h of the picture, `shrink` x `shrink` pixels averaged into one.
static void SavePng(const std::string& path, const Img& im, int w, int h, int shrink, float gain = 1)
{
    w /= shrink; h /= shrink; std::vector<unsigned char> raw((size_t)h * (w * 3 + 1));
    for (int y = 0; y < h; ++y) { unsigned char* row = &raw[(size_t)y * (w * 3 + 1)]; *row++ = 0;
        for (int x = 0; x < w; ++x) { float c[3] = {};
            for (int j = 0; j < shrink; ++j) for (int i = 0; i < shrink; ++i) { const float* s = im.at(x * shrink + i, y * shrink + j); for (int k = 0; k < 3; ++k) c[k] += s[k]; }
            for (int k = 0; k < 3; ++k) { float v = c[k] / (shrink * shrink) * gain; v = v <= 0 ? 0 : std::pow(v > 1 ? 1 : v, 1 / 2.2f); *row++ = (unsigned char)(v * 255 + 0.5f); } } }
    std::vector<unsigned char> z; z.push_back(0x78); z.push_back(0x01);
    UINT a = 1, b = 0; for (unsigned char v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t at = 0; at < raw.size();) { size_t n = std::min<size_t>(65535, raw.size() - at); z.push_back(at + n == raw.size()); z.push_back(n & 255); z.push_back((unsigned char)(n >> 8)); z.push_back(~n & 255); z.push_back((unsigned char)((~n >> 8) & 255)); z.insert(z.end(), raw.begin() + at, raw.begin() + at + n); at += n; }
    UINT adler = (b << 16) | a; for (int i = 3; i >= 0; --i) z.push_back((unsigned char)(adler >> (i * 8)));
    FILE* f = fopen(path.c_str(), "wb"); if (!f) { printf("cannot write %s\n", path.c_str()); return; }
    auto chunk = [&](const char* type, const unsigned char* d, size_t n) { unsigned char len[4] = { (unsigned char)(n >> 24), (unsigned char)(n >> 16), (unsigned char)(n >> 8), (unsigned char)n }; fwrite(len, 1, 4, f);
        std::vector<unsigned char> t(type, type + 4); if (n) t.insert(t.end(), d, d + n); fwrite(t.data(), 1, t.size(), f); UINT c = Crc(t.data(), t.size()); unsigned char cb[4] = { (unsigned char)(c >> 24), (unsigned char)(c >> 16), (unsigned char)(c >> 8), (unsigned char)c }; fwrite(cb, 1, 4, f); };
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 }; fwrite(sig, 1, 8, f);
    unsigned char hd[13] = { (unsigned char)(w >> 24), (unsigned char)(w >> 16), (unsigned char)(w >> 8), (unsigned char)w, (unsigned char)(h >> 24), (unsigned char)(h >> 16), (unsigned char)(h >> 8), (unsigned char)h, 8, 2, 0, 0, 0 };
    chunk("IHDR", hd, 13); chunk("IDAT", z.data(), z.size()); chunk("IEND", nullptr, 0); fclose(f);
}

// ---- Direct3D 12 -----------------------------------------------------------------------------------------------------
static ComPtr<ID3D12Device5> dev; static ComPtr<ID3D12CommandQueue> queue; static ComPtr<ID3D12CommandAllocator> alloc; static ComPtr<ID3D12GraphicsCommandList4> list;
static ComPtr<ID3D12Fence> fence; static UINT64 fenceValue = 0; static HANDLE fenceEvent;
static void Check(HRESULT hr, const char* what) { if (FAILED(hr)) { printf("FAILED: %s (0x%08lx)\n", what, hr); if (dev) printf("  device removed reason 0x%08lx\n", dev->GetDeviceRemovedReason()); exit(2); } }
static void Run()
{
    Check(list->Close(), "list Close"); ID3D12CommandList* l[] = { list.Get() }; queue->ExecuteCommandLists(1, l);
    queue->Signal(fence.Get(), ++fenceValue); fence->SetEventOnCompletion(fenceValue, fenceEvent); WaitForSingleObject(fenceEvent, INFINITE);
    Check(dev->GetDeviceRemovedReason(), "device lost"); alloc->Reset(); list->Reset(alloc.Get(), nullptr);
}
static ComPtr<ID3D12Resource> Buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = heap; D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = size; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags; ComPtr<ID3D12Resource> r;
    Check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)), "buffer"); return r;
}
static ComPtr<ID3D12Resource> Upload(const void* data, size_t size, void** keepMapped = nullptr)
{
    ComPtr<ID3D12Resource> r = Buffer(size ? size : 16, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ); void* p = nullptr;
    Check(r->Map(0, nullptr, &p), "map"); if (size) memcpy(p, data, size); if (keepMapped) *keepMapped = p; else r->Unmap(0, nullptr); return r;
}
static ComPtr<ID3D12Resource> Texture(UINT w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, UINT16 layers = 1)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = layers; d.MipLevels = 1; d.Format = f;
    d.SampleDesc.Count = 1; d.Flags = flags; ComPtr<ID3D12Resource> r;
    Check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)), "texture"); return r;
}
static void Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    D3D12_RESOURCE_BARRIER x = {}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource = r; x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    x.Transition.StateBefore = a; x.Transition.StateAfter = b; list->ResourceBarrier(1, &x);
}
const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
// A texture (in the kRead state) back to the CPU as RGBA floats. Runs the command list.
static Img ReadBack(ID3D12Resource* tex)
{
    D3D12_RESOURCE_DESC d = tex->GetDesc(); D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp; UINT64 total = 0; dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
    ComPtr<ID3D12Resource> rb = Buffer(total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    Transition(tex, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {}; src.pResource = tex; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.pResource = rb.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Transition(tex, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead); Run();
    Img im; im.w = (int)d.Width; im.h = (int)d.Height; im.p.assign((size_t)im.w * im.h * 4, 0.0f);
    unsigned char* p = nullptr; Check(rb->Map(0, nullptr, reinterpret_cast<void**>(&p)), "map readback");
    for (int y = 0; y < im.h; ++y) { const unsigned char* row = p + fp.Offset + (size_t)y * fp.Footprint.RowPitch;
        for (int x = 0; x < im.w; ++x) { float* o = im.at(x, y);
            if (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) { const unsigned short* s = (const unsigned short*)row + x * 4; for (int k = 0; k < 4; ++k) o[k] = FromHalf(s[k]); }
            else if (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM) { const unsigned char* s = row + x * 4; for (int k = 0; k < 4; ++k) o[k] = s[k] / 255.0f; }
            else if (d.Format == DXGI_FORMAT_R16_FLOAT) o[0] = FromHalf(((const unsigned short*)row)[x]);
            else if (d.Format == DXGI_FORMAT_R32_FLOAT) o[0] = ((const float*)row)[x]; } }
    rb->Unmap(0, nullptr); return im;
}

// ---- the scene -------------------------------------------------------------------------------------------------------
struct Object { std::vector<V3> v; std::vector<unsigned short> idx; rtp::Instance inst; V3 offset = { 0, 0, 0 }; bool on = true; ComPtr<ID3D12Resource> vb, ib, blas; };
static std::vector<Object> objects; static std::vector<UINT> triAttr;
static ComPtr<ID3D12Resource> instanceDescs, tlas, tlasScratch, instBuffer, attrBuffer, lightBuffer, gridBuffer; static D3D12_RAYTRACING_INSTANCE_DESC* descAt;
static std::vector<ComPtr<ID3D12Resource>> keep; static UINT tlasFor = 0;
static std::vector<UINT> gridData; static rtp::Constants gridConstants; static UINT lightsSet = 0;
enum { I_MIRROR, I_GLOSSY, I_WALL, I_PANEL, I_RED, I_GLOW, I_BLUE, I_YELLOW, I_ROUGH, I_BODY, I_ROOF, I_DARK, I_LAMP, I_COUNT };   // (the last four are off but in checks 13 and 14)   // instance indices
static const V3 kToSun = Norm({ -0.5f, -0.3f, 0.81f });

static void Quad(Object& o, V3 a, V3 b, V3 c, V3 d, V3 facing)   // wound so that its normal points along `facing`
{
    unsigned short base = (unsigned short)o.v.size(); o.v.insert(o.v.end(), { a, b, c, d });
    bool flip = Dot(Cross(b - a, c - a), facing) < 0;
    const unsigned short i[6] = { 0, 1, 2, 0, 2, 3 }, j[6] = { 0, 2, 1, 0, 3, 2 }; for (int k = 0; k < 6; ++k) o.idx.push_back(base + (flip ? j[k] : i[k]));
}
static void Box(Object& o, V3 c, V3 e)   // centre and half extents
{
    V3 ax = { e.x, 0, 0 }, ay = { 0, e.y, 0 }, az = { 0, 0, e.z };
    for (int s = -1; s <= 1; s += 2) { float f = (float)s;
        Quad(o, c + ax * f - ay - az, c + ax * f + ay - az, c + ax * f + ay + az, c + ax * f - ay + az, ax * f);
        Quad(o, c + ay * f - az - ax, c + ay * f + az - ax, c + ay * f + az + ax, c + ay * f - az + ax, ay * f);
        Quad(o, c + az * f - ax - ay, c + az * f + ax - ay, c + az * f + ax + ay, c + az * f - ax + ay, az * f); }
}
// gloss and strength travel in the instance record's unused fields (refl_test.hlsl)
static Object& Add(float r, float g, float b, float gloss, float strength)
{
    objects.emplace_back(); Object& o = objects.back(); o.inst = {}; o.inst.tex = ~0u; o.inst.attrBase = ~0u;
    o.inst.albedo[0] = r; o.inst.albedo[1] = g; o.inst.albedo[2] = b; o.inst.thin = gloss; o.inst.alphaRef = strength; return o;
}
static void BuildBlas(Object& o)
{
    o.inst.attrBase = (UINT)triAttr.size();
    for (size_t t = 0; t + 2 < o.idx.size(); t += 3) triAttr.push_back(OctEncode(Norm(Cross(o.v[o.idx[t + 1]] - o.v[o.idx[t]], o.v[o.idx[t + 2]] - o.v[o.idx[t]]))));
    o.vb = Upload(o.v.data(), o.v.size() * sizeof(V3)); o.ib = Upload(o.idx.data(), o.idx.size() * 2);
    D3D12_RAYTRACING_GEOMETRY_DESC geo = {}; geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geo.Triangles.VertexBuffer.StartAddress = o.vb->GetGPUVirtualAddress(); geo.Triangles.VertexBuffer.StrideInBytes = 12; geo.Triangles.VertexCount = (UINT)o.v.size(); geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geo.Triangles.IndexBuffer = o.ib->GetGPUVirtualAddress(); geo.Triangles.IndexCount = (UINT)o.idx.size(); geo.Triangles.IndexFormat = DXGI_FORMAT_R16_UINT;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {}; in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    in.NumDescs = 1; in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; in.pGeometryDescs = &geo;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {}; dev->GetRaytracingAccelerationStructurePrebuildInfo(&in, &info);
    o.blas = Buffer(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    ComPtr<ID3D12Resource> scratch = Buffer(info.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS); keep.push_back(scratch);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC b = {}; b.Inputs = in; b.DestAccelerationStructureData = o.blas->GetGPUVirtualAddress(); b.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&b, 0, nullptr);
}
// clutter: this many more small boxes scattered beyond and around the scene, each its own instance (the timing part:
// a game scene has thousands of instances, the nine above say nothing about traversal)
static void BuildScene(UINT clutter)
{
    { Object& o = Add(0.04f, 0.04f, 0.04f, 1.0f, 1.0f); Quad(o, { -400, -400, 0 }, { 0, -400, 0 }, { 0, 400, 0 }, { -400, 400, 0 }, { 0, 0, 1 }); }               // the smooth half of the floor
    { Object& o = Add(0.25f, 0.25f, 0.28f, 0.6f, 1.0f); Quad(o, { 0, -400, 0 }, { 400, -400, 0 }, { 400, 400, 0 }, { 0, 400, 0 }, { 0, 0, 1 }); }                 // the glossy half
    { Object& o = Add(0.6f, 0.6f, 0.6f, 0.0f, 0.2f); Quad(o, { -400, 400, 0 }, { 400, 400, 0 }, { 400, 400, 400 }, { -400, 400, 400 }, { 0, -1, 0 }); o.inst.uvRect[2] = 50; o.inst.uvRect[3] = 0.5f; }   // back wall, checkered
    { Object& o = Add(0.03f, 0.03f, 0.03f, 1.0f, 1.0f); Quad(o, { -150, 398, 100 }, { 150, 398, 100 }, { 150, 398, 300 }, { -150, 398, 300 }, { 0, -1, 0 }); }     // the smooth panel on it
    { Object& o = Add(0.7f, 0.08f, 0.06f, 0.1f, 0.2f); Box(o, { -200, 100, 40 }, { 40, 40, 40 }); }                                                               // red box on the smooth floor
    { Object& o = Add(0.1f, 0.1f, 0.1f, 0.1f, 0.2f); Box(o, { 200, 150, 30 }, { 30, 30, 30 }); o.inst.emissive[0] = 1; o.inst.emissive[1] = 6; o.inst.emissive[2] = 2; }   // glowing box on the glossy floor
    { Object& o = Add(0.1f, 0.2f, 0.7f, 0.1f, 0.2f); Box(o, { 0, 250, 100 }, { 30, 30, 100 }); }                                                                  // blue tall box, the one that moves
    { Object& o = Add(0.8f, 0.7f, 0.1f, 0.0f, 0.2f); Quad(o, { -400, -700, 0 }, { 400, -700, 0 }, { 400, -700, 500 }, { -400, -700, 500 }, { 0, 1, 0 }); }         // yellow wall behind the camera
    { Object& o = Add(0.4f, 0.4f, 0.4f, 0.1f, 0.5f); Quad(o, { -400, -400, 1 }, { 400, -400, 1 }, { 400, -330, 1 }, { -400, -330, 1 }, { 0, 0, 1 }); }             // rough strip of floor
    // check 13's car: a matt body 90 units high with a glossy, strong roof on it, and beside it a dark wall so tall that most of it is above the picture
    { Object& o = Add(0.3f, 0.3f, 0.3f, 0.1f, 0.2f); Box(o, { 150, -150, 45 }, { 90, 45, 45 }); o.on = false; }
    { Object& o = Add(0.05f, 0.05f, 0.06f, 0.9f, 1.0f); Quad(o, { 60, -195, 90.5f }, { 240, -195, 90.5f }, { 240, -105, 90.5f }, { 60, -105, 90.5f }, { 0, 0, 1 }); o.on = false; }
    { Object& o = Add(0.02f, 0.02f, 0.02f, 0.0f, 0.2f); Box(o, { 225, 60, 400 }, { 75, 8, 400 }); o.on = false; }
    // check 14's lamp: small, bright and warm, over the glossy half of the floor
    { Object& o = Add(0, 0, 0, 0.0f, 0.0f); Box(o, { 220, 60, 200 }, { 5, 5, 5 }); o.inst.emissive[0] = 16; o.inst.emissive[1] = 8; o.inst.emissive[2] = 2; o.on = false; }
    for (Object& o : objects) BuildBlas(o);
    if (clutter) {
        unsigned seed = 4242; auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
        Object proto = Add(0.5f, 0.5f, 0.5f, 0.1f, 0.2f); objects.pop_back(); Box(proto, { 0, 0, 0 }, { 12, 12, 12 }); BuildBlas(proto);
        for (UINT i = 0; i < clutter; ++i) { Object o = proto; o.v.clear(); o.idx.clear(); o.inst.albedo[0] = rnd(); o.inst.albedo[1] = rnd(); o.inst.albedo[2] = rnd();
            float a = rnd() * 6.2831853f, r = 450 + rnd() * 6000; o.offset = { std::cos(a) * r, std::sin(a) * r + 400, 12 + rnd() * rnd() * 900 }; objects.push_back(o); }
    }
    Run();
    std::vector<rtp::Instance> inst; for (Object& o : objects) inst.push_back(o.inst);
    instBuffer = Upload(inst.data(), inst.size() * sizeof(rtp::Instance));
    attrBuffer = Upload(triAttr.data(), triAttr.size() * 4);
    // one lamp, in front of the yellow wall
    rtp::Light l = {}; l.pos[0] = 0; l.pos[1] = -620; l.pos[2] = 250; l.radius = 700; l.color[0] = l.color[1] = l.color[2] = 3; l.atten[1] = 1; l.atten[2] = 1; l.axis[0] = 1;
    lightBuffer = Upload(&l, sizeof l); lightsSet = 1;
    const float centre[3] = { 0, 0, 100 }; rtp::BuildLightGrid(&l, 1, centre, 8000, gridConstants, gridData);
    gridBuffer = Upload(gridData.data(), gridData.size() * 4);
    instanceDescs = Buffer(objects.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    Check(instanceDescs->Map(0, nullptr, reinterpret_cast<void**>(&descAt)), "map instances");
}
// Records the top-level structure's build, with the blue box moved by `shift`.
static void BuildTlas(V3 shift)
{
    for (size_t i = 0; i < objects.size(); ++i) {
        D3D12_RAYTRACING_INSTANCE_DESC d = {}; d.Transform[0][0] = d.Transform[1][1] = d.Transform[2][2] = 1;
        V3 t = objects[i].offset; if (i == I_BLUE) t = t + shift; d.Transform[0][3] = t.x; d.Transform[1][3] = t.y; d.Transform[2][3] = t.z;
        d.InstanceMask = objects[i].on ? rtp::MASK_OPAQUE : 0; d.InstanceID = (UINT)i; d.AccelerationStructure = objects[i].blas->GetGPUVirtualAddress();
        memcpy(&descAt[i], &d, sizeof d);
    }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {}; in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL; in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    in.NumDescs = (UINT)objects.size(); in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; in.InstanceDescs = instanceDescs->GetGPUVirtualAddress();
    if (!tlas) { D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {}; dev->GetRaytracingAccelerationStructurePrebuildInfo(&in, &info);
        tlas = Buffer(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        tlasScratch = Buffer(info.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS); }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC b = {}; b.Inputs = in; b.DestAccelerationStructureData = tlas->GetGPUVirtualAddress(); b.ScratchAccelerationStructureData = tlasScratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&b, 0, nullptr);
    D3D12_RESOURCE_BARRIER u = {}; u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; u.UAV.pResource = tlas.Get(); list->ResourceBarrier(1, &u);
}
// The sky of refl_test.hlsl (TestSky), for the cube map.
static V3 TestSky(V3 d)
{
    float up = (std::min)(1.0f, (std::max)(0.0f, d.z)), s = std::sqrt(up);
    V3 c = { 0.85f + (0.15f - 0.85f) * s, 0.80f + (0.35f - 0.80f) * s, 0.70f + (0.90f - 0.70f) * s };
    float k = std::pow((std::max)(0.0f, Dot(d, Norm({ -0.3f, 0.9f, 0.3f }))), 6.0f);
    return c + V3{ 1.6f, 0.9f, 0.3f } * k;
}
static ComPtr<ID3D12Resource> MakeSkyCube()
{
    const UINT N = 128; ComPtr<ID3D12Resource> t = Texture(N, N, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, 6);
    D3D12_RESOURCE_DESC d = t->GetDesc(); D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[6]; UINT64 total = 0; dev->GetCopyableFootprints(&d, 0, 6, 0, fp, nullptr, nullptr, &total);
    std::vector<unsigned char> data((size_t)total);
    for (UINT f = 0; f < 6; ++f) for (UINT y = 0; y < N; ++y) for (UINT x = 0; x < N; ++x) {
        float u = 2 * (x + 0.5f) / N - 1, v = 2 * (y + 0.5f) / N - 1; V3 dir;
        switch (f) { case 0: dir = { 1, -v, -u }; break; case 1: dir = { -1, -v, u }; break; case 2: dir = { u, 1, v }; break; case 3: dir = { u, -1, -v }; break; case 4: dir = { u, -v, 1 }; break; default: dir = { -u, -v, -1 }; }
        V3 c = TestSky(Norm(dir)); unsigned short* o = (unsigned short*)(&data[(size_t)fp[f].Offset + (size_t)y * fp[f].Footprint.RowPitch]) + x * 4;
        o[0] = ToHalf(c.x); o[1] = ToHalf(c.y); o[2] = ToHalf(c.z); o[3] = ToHalf(1); }
    ComPtr<ID3D12Resource> up = Upload(data.data(), data.size()); keep.push_back(up);
    for (UINT f = 0; f < 6; ++f) { D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {}; dst.pResource = t.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = f;
        src.pResource = up.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = fp[f]; list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); }
    Transition(t.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead); return t;
}

// ---- the camera and a frame ------------------------------------------------------------------------------------------
static const float kNear = 5, kFar = 20000, kDepthMin = 0.01f;
struct Camera { V3 eye = { 0, -520, 180 }, target = { 0, 150, 40 }; double fov = 55; float jitter[2] = { 0, 0 };   // jitter: the projection's offset in NDC units, as the game's
    double worldToClip[16], unjittered[16], clipToWorld[16]; float viewToWorld[16];
    void Update() {
        V3 f = Norm(target - eye), r = Norm(Cross(f, { 0, 0, 1 })), u = Cross(r, f);
        double view[16] = { r.x, r.y, r.z, -Dot(r, eye), u.x, u.y, u.z, -Dot(u, eye), f.x, f.y, f.z, -Dot(f, eye), 0, 0, 0, 1 };
        double t = std::tan(fov * kPi / 180 / 2), a = (double)RW() / RH();
        double proj[16] = { 1 / (a * t), 0, 0, 0, 0, 1 / t, 0, 0, 0, 0, kFar / (kFar - kNear), -kFar * kNear / (kFar - kNear), 0, 0, 1, 0 };
        Mul4(proj, view, unjittered); proj[2] = jitter[0]; proj[6] = jitter[1]; Mul4(proj, view, worldToClip); Invert4(worldToClip, clipToWorld);
        const float m[16] = { r.x, u.x, f.x, 0, r.y, u.y, f.y, 0, r.z, u.z, f.z, 0, 0, 0, 0, 1 }; memcpy(viewToWorld, m, sizeof m);
    } };
static float Halton(UINT i, UINT b) { float f = 1, r = 0; while (i) { f /= b; r += f * (i % b); i /= b; } return r; }
// The game's jitter: Halton (2, 3) over 8 frames, (h * 2 - 1) / size in clip space.
static void GameJitter(Camera& c, UINT frame) { c.jitter[0] = (Halton(frame % 8 + 1, 2) * 2 - 1) / RW(); c.jitter[1] = (Halton(frame % 8 + 1, 3) * 2 - 1) / RH(); }

static rtp::Reflections refl, reflFull;   // half resolution (the default), and one ray a pixel
static rtp::Reflections reflLite;         // the cheap profile (F4RHI_RTREFLECT=lite): one ray for 4 x 4 pixels
// The cheap profile's settings as rt_reflect_game.inl sets them (shipped), or with the long rays and the sky of the other
// instances so that the same references apply.
static void LiteSettings(bool shipped) { rtp::ReflectSettings& s = reflLite.settings; s.ratio = 4; s.pick = true; s.wideMoments = !getenv("REFL_NARROW");   // (REFL_NARROW=1: the two-number moments of the other profiles, to compare; check 11c then fails by design)
    s.missKeep = shipped; s.rayLength = shipped ? 4096.0f : 16384.0f; s.maxDist = shipped ? 8192.0f : 0.0f; s.glossMin = shipped ? 0.4f : 0.3f; s.water = true; s.ground = true; s.shadedKeep = shipped ? 0.5f : 1.0f; }   // (ground: check 13 switches it)   // (water: only where a frame brings water triangles, gWater)
static std::vector<float> gWater;         // the water surfaces handed to every frame (nine floats a triangle; empty: none)
static ComPtr<ID3D12Resource> gDepth, gNormal, gMotion, gMaterial, gColor[2], gPart, skyCube; static UINT colorAt = 0; static bool colorValid = false;
static ComPtr<ID3D12PipelineState> psoGbuffer, psoMaterial, psoComposite, psoReference;
static ComPtr<ID3D12QueryHeap> queryHeap; static ComPtr<ID3D12Resource> queryBuffer; static UINT queryCount = 0; static std::vector<std::string> queryNames; static bool timing = false;
static std::map<std::string, double> passMs; static std::vector<std::string> passOrder; static int timedFrames = 0;
static UINT frameIndex = 0;

struct Opt { bool reuse = true, cube = true, sun = true; V3 shift = { 0, 0, 0 }, shiftWas = { 0, 0, 0 }; int jitterSign = 1; int mode = 0; float dim = 1; };   // jitterSign: -1 hands the pass the jitter with the wrong sign
static rtp::ReflectFrame MakeFrame(const Camera& cam, const Camera& prev, const Opt& o)
{
    rtp::ReflectFrame rf; rtp::Frame& f = rf.scene; f.depth = gDepth.Get(); f.normal = gNormal.Get(); f.motion = gMotion.Get();
    f.tlas = tlas->GetGPUVirtualAddress(); f.instances = instBuffer->GetGPUVirtualAddress(); f.triAttr = attrBuffer->GetGPUVirtualAddress(); f.lights = lightBuffer->GetGPUVirtualAddress(); f.lightGrid = gridBuffer->GetGPUVirtualAddress();
    rtp::Constants& c = f.c;
    for (int i = 0; i < 16; ++i) { c.clipToWorld[i] = (float)cam.clipToWorld[i]; c.worldToPrevClip[i] = (float)prev.unjittered[i]; c.viewToWorld[i] = cam.viewToWorld[i]; }
    memcpy(c.cameraPos, &cam.eye, 12); memcpy(c.prevCameraPos, &prev.eye, 12); c.depthMin = kDepthMin; c.frame = frameIndex;
    memcpy(c.toSun, &kToSun, 12); c.sunTanRadius = 0.005f; c.sunColor[0] = 3.0f; c.sunColor[1] = 2.8f; c.sunColor[2] = 2.5f; c.flags = o.sun ? rtp::FLAG_SUN : 0;
    const float ambT[4] = { 0.25f, 0.32f, 0.45f, 1 }, ambZ[4] = { 0.10f, 0.12f, 0.15f, 0 }; memcpy(c.ambT, ambT, 16);
    for (int i = 0; i < 3; ++i) { c.ambT[i] *= o.dim; } memcpy(c.ambZ, ambZ, 16);
    c.size[0] = (float)RW(); c.size[1] = (float)RH(); c.invSize[0] = 1.0f / RW(); c.invSize[1] = 1.0f / RH();
    c.shadowSpp = 1; c.lightCount = lightsSet; c.rayBias = 1.0f; c.shadowRayLength = 1e5f; c.tableTex = ~0u; c.biasGrow = 0.002f; c.biasMax = 4; c.lightEven = 0.25f;
    memcpy(c.gridMin, gridConstants.gridMin, sizeof c.gridMin); c.gridInvCell = gridConstants.gridInvCell; memcpy(c.gridDim, gridConstants.gridDim, sizeof c.gridDim);
    c.giSpp = I_BLUE; c.ambX[3] = o.shift.x - o.shiftWas.x; c.ambY[3] = o.shift.y - o.shiftWas.y; c.ambZ[3] = o.shift.z - o.shiftWas.z;   // (refl_test.hlsl: the moving box's motion vectors)
    rf.material = gMaterial.Get(); rf.prevColor = o.reuse && colorValid ? gColor[colorAt ^ 1].Get() : nullptr; rf.skyCube = o.cube ? skyCube.Get() : nullptr;
    rf.scale[0] = rf.scale[1] = gScale;
    if (!gWater.empty()) { rf.water = gWater.data(); rf.waterTriangles = (UINT)(gWater.size() / 9); }
    for (int i = 0; i < 2; ++i) { rf.jitter[i] = cam.jitter[i] * o.jitterSign; rf.prevJitter[i] = prev.jitter[i] * o.jitterSign; }
    return rf;
}
static void Gbuffer(rtp::Reflections& R, const rtp::ReflectFrame& rf)
{
    ID3D12Resource* g[3] = { gDepth.Get(), gNormal.Get(), gMotion.Get() }; ID3D12Resource* m[3] = { gMaterial.Get() }; ID3D12Resource* none[6] = {};
    for (ID3D12Resource* r : g) Transition(r, kRead, kWrite); Transition(gMaterial.Get(), kRead, kWrite);
    UINT nf[2]; memcpy(&nf[0], &kNear, 4); memcpy(&nf[1], &kFar, 4);
    bool wasTiming = timing; timing = false;
    R.Custom(list.Get(), rf, psoGbuffer.Get(), "(test) g-buffer", RW(), RH(), none, g, nf[0], nf[1], false);
    R.Custom(list.Get(), rf, psoMaterial.Get(), "(test) material", RW(), RH(), none, m, nf[0], nf[1], false);
    timing = wasTiming;
    for (ID3D12Resource* r : g) Transition(r, kWrite, kRead); Transition(gMaterial.Get(), kWrite, kRead);
}
// One frame: the scene, the G-buffer, the pass, the lit picture (which is the next frame's "last frame").
static void Frame(rtp::Reflections& R, const Camera& cam, const Camera& prev, const Opt& o)
{
    BuildTlas(o.shift);
    Opt truth = o; truth.jitterSign = 1;
    Gbuffer(R, MakeFrame(cam, prev, truth));
    const rtp::ReflectFrame rf = MakeFrame(cam, prev, o);
    if (timing && queryCount == 0) { list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.clear(); }
    R.Run(list.Get(), rf);
    bool wasTiming = timing; timing = false;
    { ID3D12Resource* in[6] = { nullptr, nullptr, R.Result() }; ID3D12Resource* out[3] = { gColor[colorAt].Get() };
      Transition(out[0], kRead, kWrite); R.Custom(list.Get(), MakeFrame(cam, prev, truth), psoComposite.Get(), "(test) composite", RW(), RH(), in, out, (UINT)o.mode, 0, true); Transition(out[0], kWrite, kRead); }
    if (wasTiming) list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, queryCount, queryBuffer.Get(), 0);
    Run(); colorAt ^= 1; colorValid = true; ++frameIndex;
    if (wasTiming) {
        UINT64 freq = 0; queue->GetTimestampFrequency(&freq); UINT64* t = nullptr; Check(queryBuffer->Map(0, nullptr, reinterpret_cast<void**>(&t)), "map queries");
        for (UINT i = 1; i < queryCount; ++i) { const std::string& n = queryNames[i - 1]; if (!passMs.count(n)) passOrder.push_back(n); passMs[n] += (double)(t[i] - t[i - 1]) * 1000.0 / (double)freq; }
        queryBuffer->Unmap(0, nullptr); ++timedFrames; queryCount = 0; timing = true;
    }
}
static ID3D12Resource* LastColor() { return gColor[colorAt ^ 1].Get(); }
// The reference for a camera (drawn without jitter): rgb the lobe's mean radiance, a = what the mirror direction meets
// (0 nothing traced, 1 sky, 2 + instance). bits: 1 hits show the picture's colours, 2 misses return the ambient.
// Also leaves the G-buffer of that camera in the targets (`material` gets the material target: z = instance / 255).
static Img Reference(const Camera& camIn, const Opt& o, UINT rays, UINT bits, Img* material = nullptr)
{
    Camera cam = camIn; cam.jitter[0] = cam.jitter[1] = 0; cam.Update();
    BuildTlas(o.shift); Opt still = o; still.shiftWas = o.shift; still.jitterSign = 1; const rtp::ReflectFrame rf = MakeFrame(cam, cam, still);
    Gbuffer(refl, rf);
    ID3D12Resource* none[6] = {}; ID3D12Resource* out[3] = { gPart.Get() }; Img sum;
    for (UINT done = 0; done < rays; done += 64) {   // 64 rays a dispatch, each dispatch with its own seeds
        rtp::ReflectFrame f = rf; f.scene.c.frame = 1000 + done;
        Transition(gPart.Get(), kRead, kWrite); refl.Custom(list.Get(), f, psoReference.Get(), "(test) reference", RW(), RH(), none, out, 64 | (done << 8), bits, true); Transition(gPart.Get(), kWrite, kRead);
        Img part = ReadBack(gPart.Get());
        if (sum.p.empty()) sum = part; else for (size_t i = 0; i < part.p.size(); i += 4) for (int k = 0; k < 3; ++k) sum.p[i + k] += part.p[i + k];
    }
    const float n = (float)((rays + 63) / 64); for (size_t i = 0; i < sum.p.size(); i += 4) for (int k = 0; k < 3; ++k) sum.p[i + k] /= n;
    if (material) *material = ReadBack(gMaterial.Get());
    return sum;
}

// ---- checks ----------------------------------------------------------------------------------------------------------
static int failures = 0;
static void Expect(bool ok, const char* fmt, ...)
{
    char text[600]; va_list a; va_start(a, fmt); vsnprintf(text, sizeof text, fmt, a); va_end(a);
    printf("%s  %s\n", ok ? "pass" : "FAIL", text); if (!ok) ++failures;
}
static float Lum(const float* p) { return 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]; }
static int InstOf(const Img& material, int x, int y) { return (int)(material.at(x, y)[2] * 255 + 0.5f); }
static int CodeOf(const Img& ref, int x, int y) { return (int)(ref.at(x, y)[3] + 0.5f); }   // 0 untraced, 1 sky, 2 + instance
typedef std::function<bool(int, int)> Mask;
struct Stat { double err = 0, ref = 0, mean[3] = {}, refMean[3] = {}; long n = 0; double Rel() const { return ref > 0 ? err / ref : 0; } };
// sum |a - ref| / sum ref over rgb, and the means, over the rendered rectangle's pixels the mask takes (inset: pixels
// nearer than this to a pixel the mask does not take are left out, for comparisons that are not about edges)
static Stat Compare(const Img& a, const Img& ref, const Mask& mask, int inset = 0)
{
    Stat s; const int w = (int)RW(), h = (int)RH();
    for (int y = inset; y < h - inset; ++y) for (int x = inset; x < w - inset; ++x) {
        if (!mask(x, y)) continue;
        if (inset && !(mask(x - inset, y) && mask(x + inset, y) && mask(x, y - inset) && mask(x, y + inset) && mask(x - inset, y - inset) && mask(x + inset, y + inset) && mask(x - inset, y + inset) && mask(x + inset, y - inset))) continue;
        const float* p = a.at(x, y); const float* r = ref.at(x, y);
        for (int k = 0; k < 3; ++k) { s.err += std::fabs(p[k] - r[k]); s.ref += r[k]; s.mean[k] += p[k]; s.refMean[k] += r[k]; } ++s.n;
    }
    if (s.n) for (int k = 0; k < 3; ++k) { s.mean[k] /= s.n; s.refMean[k] /= s.n; }
    return s;
}
// standard deviation of luma over mean luma, over the mask (how much detail a picture has there)
static double Contrast(const Img& a, const Mask& mask)
{
    double m1 = 0, m2 = 0; long n = 0; const int w = (int)RW(), h = (int)RH();
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) if (mask(x, y)) { double l = Lum(a.at(x, y)); m1 += l; m2 += l * l; ++n; }
    if (!n) return 0; m1 /= n; m2 /= n; return m1 > 0 ? std::sqrt((std::max)(0.0, m2 - m1 * m1)) / m1 : 0;
}
static void Accumulate(Img& sum, const Img& a) { if (sum.p.empty()) { sum = a; return; } for (size_t i = 0; i < a.p.size(); ++i) sum.p[i] += a.p[i]; }
static void Scale(Img& a, float s) { for (float& v : a.p) v *= s; }
// The mean of n frames' results (a still view), after `warm` frames.
static Img MeanResult(rtp::Reflections& R, const Camera& cam, const Opt& o, int warm, int n, bool jitter = false)
{
    Img sum; Camera prev = cam, now = cam;
    for (int i = 0; i < warm + n; ++i) { if (jitter) { GameJitter(now, frameIndex); now.Update(); } Frame(R, now, prev, o); prev = now; if (i >= warm) Accumulate(sum, ReadBack(R.Result())); }
    Scale(sum, 1.0f / n); return sum;
}
// The result after n frames of a still view.
static Img Settle(rtp::Reflections& R, const Camera& cam, const Opt& o, int n, bool jitter = false)
{
    Camera prev = cam, now = cam;
    for (int i = 0; i < n; ++i) { if (jitter) { GameJitter(now, frameIndex); now.Update(); } Frame(R, now, prev, o); prev = now; }
    return ReadBack(R.Result());
}
static void Fresh(rtp::Reflections& R) { R.ResetHistory(); colorValid = false; }
// GPU time per pass over n frames (after 12 to warm up)
static void Time(rtp::Reflections& R, const Camera& cam, const Opt& o, int n)
{
    Camera now = cam, prev = cam;
    for (int i = 0; i < 12; ++i) { GameJitter(now, frameIndex); now.Update(); Frame(R, now, prev, o); prev = now; }
    passMs.clear(); passOrder.clear(); timedFrames = 0; timing = true;
    for (int i = 0; i < n; ++i) { GameJitter(now, frameIndex); now.Update(); Frame(R, now, prev, o); prev = now; }
    timing = false; for (auto& p : passMs) p.second /= timedFrames;
}
static double PrintTimes(const char* what, rtp::Reflections& R)
{
    double total = 0; Img raw = ReadBack(R.Raw()); long traced = 0; const UINT tw = R.TracedWidth(), th = R.TracedHeight();
    for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) if (raw.at((int)x, (int)y)[3] >= 0) ++traced;
    printf("    %s\n        rendered %ux%u of %ux%u, traced grid %ux%u, rays this frame %ld (%.1f %% of the grid, %.1f %% of the rendered pixels)\n", what, RW(), RH(), W, H, tw, th, traced, 100.0 * traced / ((double)tw * th), 100.0 * traced / ((double)RW() * RH()));
    for (const std::string& n : passOrder) { double ms = passMs[n]; printf("        %-20s %6.3f ms\n", n.c_str(), ms); total += ms; }
    printf("        the whole pass       %6.3f ms\n", total); return total;
}

int main(int argc, char** argv)
{
    std::string out = ".local\\refl_test"; bool timeOnly = false, warp = false, liteOnly = false;   // -warp: the software adapter (no graphics card touched; correctness only, its times mean nothing)
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-time")) timeOnly = true; else if (!strcmp(argv[i], "-warp")) warp = true; else if (!strcmp(argv[i], "-lite")) liteOnly = true;   /* -lite: check 11 alone */ else if (!strcmp(argv[i], "-size") && i + 2 < argc) { W = (UINT)atoi(argv[i + 1]); H = (UINT)atoi(argv[i + 2]); i += 2; } else out = argv[i]; }
    CreateDirectoryA(".local", nullptr); CreateDirectoryA(out.c_str(), nullptr); out += "\\"; setvbuf(stdout, nullptr, _IONBF, 0);
    {   // the adapter whose name contains "NVIDIA"
        ComPtr<IDXGIFactory6> factory; Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory"); ComPtr<IDXGIAdapter1> adapter, pick;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) { DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d); if (wcsstr(d.Description, warp ? L"Microsoft Basic Render" : L"NVIDIA")) { pick = adapter; printf("adapter: %ls\n", d.Description); break; } }
        if (!pick) { printf("FAILED: no adapter named %s\n", warp ? "Microsoft Basic Render Driver" : "NVIDIA"); return 2; }
        Check(D3D12CreateDevice(pick.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&dev)), "device");
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5 = {}; dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5);
        if (o5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) { printf("FAILED: no inline ray tracing (tier %d)\n", (int)o5.RaytracingTier); return 2; }
        D3D12_COMMAND_QUEUE_DESC q = {}; Check(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "queue");
        Check(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)), "allocator");
        Check(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
        Check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence"); fenceEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    refl.settings.ratio = 2; reflFull.settings.ratio = 1; LiteSettings(false);
    if (getenv("REFL_WIDE")) refl.settings.wideMoments = reflFull.settings.wideMoments = true;   // (REFL_WIDE=1: the other profiles with the four-number moments the cheap one has; check 4's history length then reads 19.8 of 24, under its bound of 20)
    if (!refl.Init(dev.Get(), W, H, 16) || !reflFull.Init(dev.Get(), W, H, 16) || !reflLite.Init(dev.Get(), W, H, 16)) { printf("FAILED: Reflections::Init: %s %s\n", refl.Error(), reflFull.Error()); return 2; }
    printf("target size %ux%u; the pass's own textures: %.0f MB at half resolution, %.0f MB at one ray a pixel\n", W, H, refl.TextureBytes() / 1048576.0, reflFull.TextureBytes() / 1048576.0);
    printf("    the cheap profile (one ray for 4 x 4): %.0f MB, of which the full-size result %.0f MB\n", reflLite.TextureBytes() / 1048576.0, W * H * 8.0 / 1048576.0);
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = refl.RootSignature();
        d.CS.pShaderBytecode = kReflTestGbufferCs; d.CS.BytecodeLength = sizeof kReflTestGbufferCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoGbuffer)), "g-buffer pipeline");
        d.CS.pShaderBytecode = kReflTestGmaterialCs; d.CS.BytecodeLength = sizeof kReflTestGmaterialCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoMaterial)), "material pipeline");
        d.CS.pShaderBytecode = kReflTestCompositeCs; d.CS.BytecodeLength = sizeof kReflTestCompositeCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoComposite)), "composite pipeline");
        d.CS.pShaderBytecode = kReflTestReferenceCs; d.CS.BytecodeLength = sizeof kReflTestReferenceCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoReference)), "reference pipeline");
        D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 64; Check(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&queryHeap)), "query heap");
        queryBuffer = Buffer(64 * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        auto mark = [](ID3D12GraphicsCommandList4* l, const char* name) { if (timing && queryCount && queryCount < 64) { l->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.push_back(name); } };
        refl.mark = mark; reflFull.mark = mark; reflLite.mark = mark;
    }
    const D3D12_RESOURCE_FLAGS ua = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    gDepth = Texture(W, H, DXGI_FORMAT_R32_FLOAT, ua, kRead); gNormal = Texture(W, H, DXGI_FORMAT_R16G16_UNORM, ua, kRead); gMotion = Texture(W, H, DXGI_FORMAT_R16G16_FLOAT, ua, kRead);
    gMaterial = Texture(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, ua, kRead); gPart = Texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);
    for (auto& c : gColor) c = Texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);
    BuildScene(timeOnly ? 20000 : 0); skyCube = MakeSkyCube(); Run();
    Camera cam; cam.Update();

    if (timeOnly) {
        printf("\nGPU time per pass, %ux%u targets, RTX 5090 (mean of 60 frames after 12; the scene: 9 objects + 20000 scattered boxes as instances)\n", W, H);
        Opt o; double t[4];
        gScale = 1; cam.Update(); Fresh(refl); Time(refl, cam, o, 60); t[0] = PrintTimes("native: every pixel rendered, half-resolution tracing (default settings)", refl);
        gScale = 2.0f / 3; cam.Update(); Fresh(refl); Time(refl, cam, o, 60); t[1] = PrintTimes("DLSS quality: 0.667 of each side rendered, half-resolution tracing (default settings)", refl);
        { Opt e = o; e.reuse = false; Fresh(refl); Time(refl, cam, e, 60); printf("        the same with every hit lit by the pass (no reuse of last frame's picture): reflect trace %.3f ms\n", passMs["reflect trace"]); }
        { refl.settings.denoise = false; Fresh(refl); Time(refl, cam, o, 60); double s = 0; for (auto& p : passMs) s += p.second; printf("        the same (with reuse) without the denoiser: the whole pass %.3f ms\n", s); refl.settings.denoise = true; }
        { refl.settings.glossMin = 0.7f; Fresh(refl); Time(refl, cam, o, 60); PrintTimes("DLSS quality, gloss threshold 0.7 (the glossy half of the floor no longer traced)", refl); refl.settings.glossMin = 0.3f; }
        Fresh(reflFull); Time(reflFull, cam, o, 60); t[2] = PrintTimes("DLSS quality, one ray a rendered pixel", reflFull);
        { reflFull.settings.denoise = false; reflFull.settings.rare = true; Camera down = cam; down.eye = { 0, -260, 260 }; down.target = { 0, 60, 0 }; down.Update();
          Fresh(reflFull); Time(reflFull, cam, o, 60); PrintTimes("DLSS quality, one ray a rendered pixel, raw with the rare light taken apart (as path tracing runs it)", reflFull);
          Fresh(reflFull); Time(reflFull, down, o, 60); PrintTimes("the same, looking down at the floor", reflFull); reflFull.settings.denoise = true; reflFull.settings.rare = false; }
        gScale = 1; cam.Update(); Fresh(reflFull); Time(reflFull, cam, o, 60); t[3] = PrintTimes("native, one ray a rendered pixel", reflFull);
        { Camera down = cam; down.eye = { 0, -260, 260 }; down.target = { 0, 60, 0 }; double w[2];
          gScale = 1; down.Update(); Fresh(refl); Time(refl, down, o, 60); w[0] = PrintTimes("native, looking down at the floor (every pixel a smooth or glossy surface), half-resolution tracing", refl);
          gScale = 2.0f / 3; down.Update(); Fresh(refl); Time(refl, down, o, 60); w[1] = PrintTimes("DLSS quality, looking down at the floor, half-resolution tracing", refl);
          printf("\nfloor filling the picture: native half %.3f ms, DLSS quality half %.3f ms", w[0], w[1]);
          // the ceiling: every surface traced whatever its gloss, in a view with no sky
          down.eye = { 0, -100, 200 }; down.target = { 0, 0, 0 }; refl.settings.glossMin = 0; refl.settings.strengthMin = 0;
          gScale = 1; down.Update(); Fresh(refl); Time(refl, down, o, 60); w[0] = PrintTimes("native, every pixel of the picture traced (gloss threshold 0, no sky in view), half-resolution tracing", refl);
          gScale = 2.0f / 3; down.Update(); Fresh(refl); Time(refl, down, o, 60); w[1] = PrintTimes("DLSS quality, every pixel traced, half-resolution tracing", refl);
          printf("\nevery pixel traced: native half %.3f ms, DLSS quality half %.3f ms", w[0], w[1]); refl.settings.glossMin = 0.3f; refl.settings.strengthMin = 0.02f; gScale = 1; }
        {   // the cheap profile as shipped, at the play configuration's size when run with -size 3840 2160 (2560x1440 rendered)
            LiteSettings(true); double l[4]; gScale = 2.0f / 3; cam.Update();
            Fresh(reflLite); Time(reflLite, cam, o, 60); l[0] = PrintTimes("LITE, DLSS quality: one ray for 4 x 4, gloss from 0.4, rays 4096 units, own filter on", reflLite);
            reflLite.settings.denoise = false; Fresh(reflLite); Time(reflLite, cam, o, 60); l[1] = PrintTimes("LITE, DLSS quality, without the own filter (raw trace + resolve)", reflLite); reflLite.settings.denoise = true;
            {   // water: a sheet over the whole floor and beyond, as two triangles and cut into the most the pass takes
                const float z = 1, x0 = -3000, x1 = 3000, y0 = -400, y1 = 6000; const float q[18] = { x0, y0, z, x1, y0, z, x1, y1, z, x0, y0, z, x1, y1, z, x0, y1, z };
                gWater.assign(q, q + 18); Fresh(reflLite); Time(reflLite, cam, o, 60); const double w2 = PrintTimes("LITE + WATER, DLSS quality: a sheet of water over the floor, 2 triangles", reflLite);
                gWater.clear(); const int strips = rtp::Reflections::kWaterTriangles / 2;
                for (int i = 0; i < strips; ++i) { const float a = y0 + (y1 - y0) * i / strips, b = y0 + (y1 - y0) * (i + 1) / strips; const float s[18] = { x0, a, z, x1, a, z, x1, b, z, x0, a, z, x1, b, z, x0, b, z }; gWater.insert(gWater.end(), s, s + 18); }
                Fresh(reflLite); Time(reflLite, cam, o, 60); const double w256 = PrintTimes("LITE + WATER, DLSS quality: the same sheet as 256 triangles (the most taken)", reflLite); gWater.clear();
                printf("\nwater: the whole pass with 2 triangles %.3f ms, with 256 triangles %.3f ms (without water %.3f ms)\n", w2, w256, l[0]);
            }
            Camera down = cam; down.eye = { 0, -260, 260 }; down.target = { 0, 60, 0 }; down.Update();
            Fresh(reflLite); Time(reflLite, down, o, 60); l[2] = PrintTimes("LITE, DLSS quality, looking down at the floor (every pixel smooth or glossy)", reflLite);
            down.eye = { 0, -100, 200 }; down.target = { 0, 0, 0 }; down.Update(); reflLite.settings.glossMin = 0; reflLite.settings.strengthMin = 0;
            Fresh(reflLite); Time(reflLite, down, o, 60); l[3] = PrintTimes("LITE, DLSS quality, every pixel of the picture traced (gloss threshold 0, no sky)", reflLite);
            reflLite.settings.strengthMin = 0.02f; LiteSettings(false); gScale = 1; cam.Update();
            printf("\nsummary, cheap profile at 0.667 of each side: test view %.3f ms (raw %.3f), floor filling the picture %.3f ms, every pixel traced %.3f ms (target: 0.5 ms)\n", l[0], l[1], l[2], l[3]);
        }
        printf("\nsummary: native half %.3f ms, DLSS quality half %.3f ms, DLSS quality full %.3f ms, native full %.3f ms (target: 1 ms)\n", t[0], t[1], t[2], t[3]);
        return 0;
    }

    Opt base; Img material;
    auto on = [&](int inst) { return Mask([&material, inst](int x, int y) { return InstOf(material, x, y) == inst; }); };

    // ---- 11. the cheap profile ------------------------------------------------------------------------------------------------
    printf("\n11. The cheap profile (F4RHI_RTREFLECT=lite): one ray for 4 x 4 rendered pixels, 0.667 of each side rendered, jittered\n");
    auto liteChecks = [&]() {
        const Opt plain = [&] { Opt p = base; p.reuse = false; return p; }();
        gScale = 2.0f / 3; Camera c = cam; c.Update(); LiteSettings(false);
        Img mat; Img ref = Reference(c, base, 256, 1, &mat);
        auto onS = [&](int inst) { return Mask([&mat, inst](int x, int y) { return InstOf(mat, x, y) == inst; }); };
        Mask glossy = [&](int x, int y) { int i = InstOf(mat, x, y); return i == I_MIRROR || i == I_GLOSSY || i == I_PANEL; };
        // a. what it shows, against the reference
        Fresh(reflLite); Img res = Settle(reflLite, c, base, 48, true);
        Stat m = Compare(res, ref, onS(I_MIRROR)), g = Compare(res, ref, onS(I_GLOSSY)), p = Compare(res, ref, onS(I_PANEL));
        long gl = 0, glOn = 0, ro = 0, roOn = 0; Fresh(reflLite); Img still = Settle(reflLite, c, base, 2);   // (unjittered, as the reference's G-buffer: the count is exact)
        for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { int i = InstOf(mat, x, y); bool a = still.at(x, y)[3] > 0; if (glossy(x, y)) { ++gl; glOn += a; } else if (i == I_ROUGH || i == I_WALL || i == I_RED) { ++ro; roOn += a; } }
        Expect(reflLite.TracedWidth() == (RW() + 3) / 4 && glOn > gl * 0.995 && roOn == 0, "traced grid %ux%u for %ux%u rendered; glossy pixels covered %ld of %ld; pixels under the threshold with a traced term %ld of %ld", reflLite.TracedWidth(), reflLite.TracedHeight(), RW(), RH(), glOn, gl, roOn, ro);
        Expect(m.Rel() < 0.25 && g.Rel() < 0.15 && p.Rel() < 0.25, "48 jittered frames against the unjittered reference: smooth floor %.4f, glossy floor %.4f, wall panel %.4f (sharp detail in a mirror is what a 4 x 4 grid gives up)", m.Rel(), g.Rel(), p.Rel());
        SavePng(out + "lite.png", res, RW(), RH(), 1); SavePng(out + "lite_reference.png", ref, RW(), RH(), 1);
        // b. how much the term changes from one frame to the next in a still, jittered view (what Ray Reconstruction is handed):
        //    mean |difference| / mean over the glossy surfaces, and the share of their pixels that change by more than a quarter of the mean
        struct Chg { double rel, pop; };
        auto change = [&](rtp::Reflections& R, const Opt& o, bool move) {
            Fresh(R); Camera prev = c, now = c; Img last; Chg out = { 0, 0 }; int pairs = 0;
            for (int i = 0; i < 44; ++i) { now = c; if (move) { now.eye.x += 3.0f * i; now.target.x += 1.5f * i; } GameJitter(now, frameIndex); now.Update(); Frame(R, now, prev, o); prev = now;
                if (i >= 35) { Img cur = ReadBack(R.Result()); if (i > 35) { Stat s = Compare(cur, last, glossy); double mean = s.ref / (3.0 * (s.n ? s.n : 1)); long pops = 0;
                    for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) if (glossy(x, y) && std::fabs(Lum(cur.at(x, y)) - Lum(last.at(x, y))) > 0.25 * mean) ++pops;
                    out.rel += s.Rel(); out.pop += (double)pops / (s.n ? s.n : 1); ++pairs; } last = cur; } }
            out.rel /= pairs; out.pop /= pairs; return out; };
        Chg lf = change(reflLite, base, false); reflLite.settings.denoise = false; Chg lr = change(reflLite, base, false); reflLite.settings.denoise = true;
        Chg hf = change(refl, base, false); refl.settings.denoise = false; Chg hr = change(refl, base, false); refl.settings.denoise = true;
        printf("      frame-to-frame change, still view (mean relative / share of pixels changing by over a quarter of the mean):\n");
        printf("        cheap profile, own filter on  %.4f / %.4f      cheap profile, raw trace  %.4f / %.4f\n", lf.rel, lf.pop, lr.rel, lr.pop);
        printf("        half resolution, own filter   %.4f / %.4f      half resolution, raw      %.4f / %.4f   (raw is what F4RHI_RTREFLECT=1 hands Ray Reconstruction)\n", hf.rel, hf.pop, hr.rel, hr.pop);
        Expect(lf.rel < 0.05 && lf.rel < 0.3 * lr.rel && lf.pop < 0.02, "the cheap profile's filtered term is steady: %.4f of the mean changes between frames (raw: %.4f), %.2f %% of pixels by over a quarter of the mean (raw: %.2f %%)", lf.rel, lr.rel, 100 * lf.pop, 100 * lr.pop);
        Chg lm = change(reflLite, base, true), hm = change(refl, base, true);
        printf("      the same with the camera moving 3 units a frame (the picture itself changes): cheap profile %.4f / %.4f, half resolution %.4f / %.4f\n", lm.rel, lm.pop, hm.rel, hm.pop);
        // c. a ray that meets nothing leaves the game's cube map its share (rays cut to 300 units, no reuse, no sky cube)
        { Opt cut = plain; cut.cube = false; reflLite.settings.missKeep = true; reflLite.settings.rayLength = 300;
          Fresh(reflLite); Img r = Settle(reflLite, c, cut, 40, true);
          double aSky = 0, lSky = 0, aBox = 0; long nSky = 0, nBox = 0;
          for (int y = 2; y < (int)RH() - 2; ++y) for (int x = 2; x < (int)RW() - 2; ++x) { if (InstOf(mat, x, y) != I_MIRROR) continue; const float* q = r.at(x, y);
              bool sky = true, box = true; for (int j = -2; j <= 2; j += 2) for (int i = -2; i <= 2; i += 2) { int cd = CodeOf(ref, x + i, y + j); sky = sky && cd == 1 && InstOf(mat, x + i, y + j) == I_MIRROR; box = box && cd == 2 + I_RED && InstOf(mat, x + i, y + j) == I_MIRROR; }
              if (sky) { aSky += q[3]; lSky += Lum(q); ++nSky; } if (box) { aBox += q[3]; ++nBox; } }
          Expect(nSky > 1000 && nBox > 200 && aSky / nSky < 0.1 && lSky / nSky < 0.01 && aBox / nBox > 0.9, "rays of 300 units: where the smooth floor mirrors sky the traced term replaces %.3f of the cube map and adds %.4f (%ld pixels); where it mirrors the red box standing on it, %.3f (%ld pixels)", aSky / nSky, lSky / nSky, nSky, aBox / nBox, nBox);
          SavePng(out + "lite_misskeep_alpha.png", r, RW(), RH(), 1);
          reflLite.settings.missKeep = false; reflLite.settings.rayLength = 16384; }
        // d. the distance limit
        { Fresh(reflLite); Settle(reflLite, c, base, 2, true); Img g0 = ReadBack(reflLite.Geo()); reflLite.settings.maxDist = 700;
          Fresh(reflLite); Settle(reflLite, c, base, 2, true); Img g1 = ReadBack(reflLite.Geo()); reflLite.settings.maxDist = 0;
          long n0 = 0, n1 = 0, far0 = 0; float far1 = 0; const UINT tw = reflLite.TracedWidth(), th = reflLite.TracedHeight();
          for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) { float a = g0.at((int)x, (int)y)[3], b = g1.at((int)x, (int)y)[3]; if (a > 0) { ++n0; far0 += a > 700; } if (b > 0) { ++n1; far1 = (std::max)(far1, b); } }
          Expect(far0 > 100 && n1 > 0 && n1 < n0 - far0 / 2 && far1 <= 700.5f, "limit of 700 units: %ld rays without it (%ld from further away), %ld with it (a block whose corner is too far may still hold a nearer pixel), the furthest from %.0f units", n0, far0, n1, far1); }
        gScale = 1; cam.Update();
    };
    // ---- 12. water ---------------------------------------------------------------------------------------------------------
    auto waterChecks = [&]() {
        printf("\n12. Water (F4RHI_RTREFLECT_WATER): a sheet of water one unit above the floor, NOT in the ray-tracing scene; 0.667 of each side rendered\n");
        gScale = 2.0f / 3; Camera c = cam; c.Update(); LiteSettings(false);
        Img mat; Img ref = Reference(c, base, 64, 1, &mat);
        const float z = 1.0f, quad[18] = { -400, -300, z, 400, -300, z, 400, 300, z, -400, -300, z, 400, 300, z, -400, 300, z };
        // does the camera's ray through a pixel's centre meet the sheet? (the boxes stand in it and hide it where they are)
        auto sheet = [&](int x, int y, double grow) { const double nx = (x + 0.5) / RW() * 2 - 1, ny = 1 - (y + 0.5) / RH() * 2; double v[4]; for (int i = 0; i < 4; ++i) v[i] = c.clipToWorld[i * 4] * nx + c.clipToWorld[i * 4 + 1] * ny + c.clipToWorld[i * 4 + 2] + c.clipToWorld[i * 4 + 3];
            const double d[3] = { v[0] / v[3] - c.eye.x, v[1] / v[3] - c.eye.y, v[2] / v[3] - c.eye.z }; if (d[2] >= 0) return false; const double t = (z - c.eye.z) / d[2], px = c.eye.x + d[0] * t, py = c.eye.y + d[1] * t;
            return px > -400 - grow && px < 400 + grow && py > -300 - grow && py < 300 + grow; };
        // a. no water handed over: nothing is marked; with it: marked pixels lie on the sheet, and not on what stands in front of it
        gWater.clear(); Fresh(reflLite); Img off = Settle(reflLite, c, base, 3);
        long negOff = 0; for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) negOff += off.at(x, y)[3] < 0;
        gWater.assign(quad, quad + 18); Fresh(reflLite); Img on = Settle(reflLite, c, base, 4);
        long neg = 0, outside = 0, onBox = 0, nNear = 0, nFar = 0; double shareNear = 0, shareFar = 0, shareMax = 0; Img show = on; int top = (int)RH(), bottom = 0;
        for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) if (on.at(x, y)[3] < 0) { top = (std::min)(top, y); bottom = (std::max)(bottom, y); }
        for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { const float* p = on.at(x, y); float* s = const_cast<float*>(show.at(x, y)); const int i = InstOf(mat, x, y);
            if (!(p[3] < 0)) { s[0] = s[1] = s[2] = 0; continue; }
            ++neg; outside += !sheet(x, y, 12.0); onBox += i == I_RED || i == I_BLUE || i == I_GLOW || i == I_WALL || i == I_PANEL; shareMax = (std::max)(shareMax, (double)-p[3]);
            if (y > bottom - (bottom - top) / 4) { shareNear += -p[3]; ++nNear; } else if (y < top + (bottom - top) / 4) { shareFar += -p[3]; ++nFar; }
            for (int k = 0; k < 3; ++k) s[k] = p[k] * -p[3]; }
        SavePng(out + "water.png", show, RW(), RH(), 1, 4);
        Expect(negOff == 0, "without water triangles no pixel is marked as water (%ld)", negOff);
        Expect(neg > 3000 && outside < neg / 200 + 1 && onBox < neg / 200 + 1, "with the sheet: %ld pixels marked as water; %ld of them off the sheet (by more than 12 units), %ld on a box or the wall standing in front of it", neg, outside, onBox);
        // b. what the water shows, against the reference of the smooth floor one unit under it (a mirror; only where the ray met something)
        { Mask m = [&](int x, int y) { return on.at(x, y)[3] < 0 && InstOf(mat, x, y) == I_MIRROR && CodeOf(ref, x, y) >= 2; }; Stat s = Compare(on, ref, m);
          double mw = 0, mr = 0; for (int k = 0; k < 3; ++k) { mw += s.mean[k]; mr += s.refMean[k]; }
          Expect(s.n > 1000 && s.Rel() < 0.5 && std::fabs(mw - mr) < 0.1 * mr, "the reflection in the water over the smooth floor against the floor's own reference: mean %.4f against %.4f; pixel by pixel %.4f over %ld pixels (the reference is of the floor's lobe and blurs the checkered wall; the water is a mirror, one ray for 4 x 4 pixels)", mw / 3, mr / 3, s.Rel(), s.n); }
        // c. the share follows Fresnel: more toward the horizon, never over the cap
        Expect(nNear > 100 && nFar > 100 && shareFar / nFar > 1.5 * shareNear / nNear && shareMax <= reflLite.settings.waterCap + 1e-3, "share of the water's colour replaced: %.4f in the nearest quarter of the water's rows, %.4f in the furthest, at most %.4f (cap %.2f)", shareNear / (nNear ? nNear : 1), shareFar / (nFar ? nFar : 1), shareMax, reflLite.settings.waterCap);
        // d. a still, jittered view: how much what is blended in (rgb x share) changes from frame to frame
        long flips = 0, both = 0;
        auto steady = [&](const Opt& o) { Fresh(reflLite); Camera prev = c, now = c; Img last; double diff = 0, sum = 0; flips = both = 0;
          for (int i = 0; i < 16; ++i) { now = c; GameJitter(now, frameIndex); now.Update(); Frame(reflLite, now, prev, o); prev = now;
              if (i >= 7) { Img cur = ReadBack(reflLite.Result()); if (i > 7) for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { const float* a = cur.at(x, y); const float* b = last.at(x, y); const bool wa = a[3] < 0, wb = b[3] < 0;
                  if (wa != wb) { ++flips; continue; } if (!wa) continue; ++both; for (int k = 0; k < 3; ++k) { diff += std::fabs(a[k] * a[3] - b[k] * b[3]); sum += 0.5 * (a[k] * -a[3] + b[k] * -b[3]); } } last = cur; } }
          return diff / (sum > 0 ? sum : 1); };
        { const double right = steady(base); const long f = flips, b = both; Opt wrong = base; wrong.jitterSign = -1; const double other = steady(wrong);
          Expect(b > 3000 && right < 0.1 && f < b / 20, "still jittered view: what is blended in changes by %.4f of its mean between frames; %ld of %ld water pixels a frame pair change sides (the depth buffer's edge moves with the jitter)", right, f / 8, b / 8);
          Expect(right < other, "the mirror ray stands still under the jitter: with the jitter's sign wrong the same change is %.4f", other); }
        gWater.clear(); gScale = 1; cam.Update();
    };
    // ---- 13. ground ---------------------------------------------------------------------------------------------------------
    auto groundChecks = [&]() {
        printf("\n13. Surfaces facing up left to the game (F4RHI_RTREFLECT_GROUND=0, the cheap profile's default), 0.58 of each side rendered (DLSS balanced), the profile as shipped\n");
        gScale = 0.58f; LiteSettings(true);
        struct View { const char* name; V3 eye, target; } views[3] = { { "the test view", cam.eye, cam.target }, { "low and close (eye 30 units over the floor)", { -60, -250, 30 }, { 0, 150, 20 } }, { "far (3,000 units off)", { -2400, -1800, 700 }, { 0, 100, 40 } } };
        for (const View& vw : views) {
            Camera c = cam; c.eye = vw.eye; c.target = vw.target; c.Update(); Img mat; Reference(c, base, 64, 1, &mat);
            long n[2][2] = {}, on[2][2] = {}, dark[2] = {}, rays[2] = {};   // [ground traced?][0 floor, 1 wall panel]; dark: floor pixels whose cube map is mostly replaced by next to nothing
            for (int g = 0; g < 2; ++g) {
                reflLite.settings.ground = g != 0; Fresh(reflLite); Img r = Settle(reflLite, c, base, 24, true); Img geo = ReadBack(reflLite.Geo());
                for (UINT y = 0; y < reflLite.TracedHeight(); ++y) for (UINT x = 0; x < reflLite.TracedWidth(); ++x) rays[g] += geo.at((int)x, (int)y)[3] > 0;
                for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { const int i = InstOf(mat, x, y); const int k = i == I_MIRROR || i == I_GLOSSY ? 0 : i == I_PANEL ? 1 : -1; if (k < 0) continue;
                    const float* q = r.at(x, y); ++n[g][k]; on[g][k] += q[3] > 0; if (k == 0 && q[3] > 0.5f && Lum(q) < 0.05f) ++dark[g]; }
            }
            Expect(RW() == (UINT)std::floor(W * 0.58f) && reflLite.TracedWidth() == (RW() + 3) / 4 && n[0][0] > 300 && on[0][0] <= n[0][0] / 200 && dark[0] == 0 && (n[0][1] == 0 || on[0][1] > n[0][1] * 0.9) && on[1][0] > 300 && rays[0] < rays[1],
                "%s, %ux%u rendered, grid %ux%u: floor pixels with a traced term %ld of %ld (traced: %ld), wall panel %ld of %ld; rays %ld (traced: %ld); floor pixels that lose over half their cube map for a reflection darker than 0.05: 0 (traced: %ld)",
                vw.name, RW(), RH(), reflLite.TracedWidth(), reflLite.TracedHeight(), on[0][0], n[0][0], on[1][0], on[0][1], n[0][1], rays[0], rays[1], dark[1]);
        }
        // the top of an object is not ground: a car's roof (glossy, strong) beside a dark wall, the floor around it
        { objects[I_BODY].on = objects[I_ROOF].on = objects[I_DARK].on = true; reflLite.settings.ground = false;
          long roof[2] = {}, roofOn[2] = {}, floor[2] = {}, floorOn[2] = {}, dark[2] = {}; double cov[2] = {}; long covN[2] = {};
          for (int view = 0; view < 2; ++view) {   // 0: the test view (what the roof mirrors is in the picture); 1: from above (the roof mirrors sky and the wall's upper part, both outside the picture)
              Camera c = cam; if (view) { c.eye = { 150, -250, 260 }; c.target = { 150, -150, 90 }; } c.Update(); Img mat; Reference(c, base, 64, 1, &mat);
              for (int old = 0; old < (view ? 2 : 1); ++old) { reflLite.settings.shadedKeep = old ? 1.0f : 0.5f; Fresh(reflLite); Img r = Settle(reflLite, c, base, 24, true);
                  for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { const int i = InstOf(mat, x, y); const float* q = r.at(x, y);
                      if (i == I_ROOF) { if (!old) { ++roof[view]; roofOn[view] += q[3] > 0; } if (view && Lum(q) < 0.05f && q[3] > 0) { if (q[3] > 0.6f) ++dark[old]; cov[old] += q[3]; ++covN[old]; } }
                      else if (!old && (i == I_MIRROR || i == I_GLOSSY)) { ++floor[view]; floorOn[view] += q[3] > 0; } } } }
          objects[I_BODY].on = objects[I_ROOF].on = objects[I_DARK].on = false; reflLite.settings.shadedKeep = 0.5f;
          Expect(roof[0] > 50 && roofOn[0] > roof[0] * 0.9 && floor[0] > 300 && floorOn[0] <= floor[0] / 200, "a car roof (gloss 0.9, strength 1, 90 units up) in the test view: %ld of %ld roof pixels have a traced term; of the floor around it %ld of %ld", roofOn[0], roof[0], floorOn[0], floor[0]);
          Expect(roof[1] > 300 && roofOn[1] > roof[1] / 5 && floorOn[1] <= floor[1] / 200 && dark[0] == 0 && dark[1] > 20 && covN[0] > 20 && cov[0] / covN[0] < 0.55,
              "the roof from above, mirroring sky and a dark wall outside the picture: %ld of %ld roof pixels have a traced term (the rest mirror sky: the cube map stays), floor %ld of %ld; where the reflection is darker than 0.05 it takes %.2f of the cube map's place on average and over 0.6 at %ld pixels (hits lit by the pass taking it all, as before: %.2f, %ld pixels)",
              roofOn[1], roof[1], floorOn[1], floor[1], covN[0] ? cov[0] / covN[0] : 0.0, dark[0], covN[1] ? cov[1] / covN[1] : 0.0, dark[1]); }
        // a number that is not one in last frame's picture and at a hit lit by the pass: the glowing box gives off infinity
        { Camera c = cam; c.Update(); reflLite.settings.ground = true; LiteSettings(false);
          std::vector<rtp::Instance> inst; for (Object& o : objects) inst.push_back(o.inst); inst[I_GLOW].emissive[1] = std::numeric_limits<float>::infinity();
          ComPtr<ID3D12Resource> good = instBuffer; instBuffer = Upload(inst.data(), inst.size() * sizeof(rtp::Instance));
          long bad[2] = {}, gone[2] = {}; int k = 0;
          for (bool reuse : { true, false }) { Opt o = base; o.reuse = reuse; Fresh(reflLite); Img r = Settle(reflLite, c, o, 12, true);
              for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { const float* q = r.at(x, y); bool fin = true; for (int j = 0; j < 4; ++j) fin = fin && std::isfinite(q[j]); bad[k] += !fin; gone[k] += fin && q[3] > 0.5f && !(Lum(q) > 0); } ++k; }
          instBuffer = good; Fresh(reflLite);
          Expect(bad[0] == 0 && bad[1] == 0, "a box that gives off infinity, mirrored in the floor: result pixels that are not numbers %ld (hits from last frame's picture) and %ld (hits lit by the pass); pixels that replace the cube map with exactly nothing %ld and %ld", bad[0], bad[1], gone[0], gone[1]); }
        reflLite.settings.ground = true; LiteSettings(false); gScale = 1; cam.Update();
    };
    // ---- 14. rare light -----------------------------------------------------------------------------------------------------
    // A dark room (no sun, a thousandth of the ambient) with one small lamp over the glossy floor: a ray in some hundreds meets it.
    auto rareChecks = [&]() {
        printf("\n14. Rare light (ReflectSettings::rare), the raw trace handed over: a dark room with one small lamp over the glossy floor, still view, jittered\n");
        gScale = 1; cam.Update(); Opt dark = base; dark.reuse = false; dark.cube = false; dark.sun = false; dark.dim = 0.001f;
        const bool glow = objects[I_GLOW].on; objects[I_GLOW].on = false; objects[I_LAMP].on = true; const UINT lamps = lightsSet; lightsSet = 0;
        Img mat; Reference(cam, dark, 64, 0, &mat);
        // ... and once as the game runs it under Ray Reconstruction (ReflectSettings::rawOut): the textures of the pass's own filter are not made, the hit distance goes out too
        rtp::Reflections handed; handed.settings = reflFull.settings; handed.settings.denoise = false; handed.settings.rawOut = true; handed.settings.limit = 0;   // (as rt_reflect_game.inl sets it for a ray a pixel)
        if (!handed.Init(dev.Get(), W, H, 16)) { Expect(false, "Reflections::Init with rawOut: %s", handed.Error()); return; }
        for (rtp::Reflections* R : { &reflFull, &refl, &handed }) {
            const UINT at = frameIndex; const char* name = R == &reflFull ? "one ray a pixel" : R == &handed ? "one ray a pixel, handed over (rawOut)" : "half resolution"; const bool was = R->settings.denoise; R->settings.denoise = false;
            const Mask floor = [&](int x, int y) { return InstOf(mat, x, y) == I_GLOSSY; };
            R->settings.rare = false; Fresh(*R); Img raw = MeanResult(*R, cam, dark, 0, 256, true), raw1 = ReadBack(R->Result());
            R->settings.rare = true;  Fresh(*R); Img early = Settle(*R, cam, dark, 4, true); Img even = MeanResult(*R, cam, dark, 160, 128, true), even1 = ReadBack(R->Result());
            const Stat s = Compare(even, raw, floor, 8); double off = 0; for (int k = 0; k < 3; ++k) off = (std::max)(off, std::fabs(s.mean[k] / s.refMean[k] - 1));
            // dots: pixels over ten times what this surface shows there on average (the mean of 9 x 9 pixels of the settled picture)
            long dots[3] = {}, n = 0; double err1 = 0, err0 = 0, sum1 = 0;
            for (int y = 8; y < (int)RH() - 8; ++y) for (int x = 8; x < (int)RW() - 8; ++x) { if (!floor(x, y) || !floor(x - 8, y - 8) || !floor(x + 8, y + 8) || !floor(x - 8, y + 8) || !floor(x + 8, y - 8)) continue;
                double m = 0; for (int j = -4; j <= 4; ++j) for (int i = -4; i <= 4; ++i) m += Lum(even.at(x + i, y + j)); m /= 81; ++n;
                dots[0] += Lum(raw1.at(x, y)) > 10 * m; dots[1] += Lum(even1.at(x, y)) > 10 * m; dots[2] += Lum(early.at(x, y)) > 10 * m; err1 += std::fabs(Lum(even1.at(x, y)) - m); err0 += std::fabs(Lum(raw1.at(x, y)) - m); sum1 += m; }
            Expect(s.n > 20000 && off < 0.03, "%s: the light is the same: mean %.5f %.5f %.5f with it taken apart, %.5f %.5f %.5f raw (largest difference of a colour %.2f %%)", name, s.mean[0], s.mean[1], s.mean[2], s.refMean[0], s.refMean[1], s.refMean[2], 100 * off);
            Expect(dots[0] > 200 && dots[1] <= dots[0] / 200 && dots[2] <= dots[0] / 200, "    pixels over ten times their surroundings in one frame, of %ld: %ld raw, %ld with it, %ld four frames after a cut", n, dots[0], dots[1], dots[2]);
            Expect(err1 < 0.6 * err0, "    one frame against its surroundings' mean over 128 frames: %.3f of it, raw %.3f (what is left is the ordinary noise of one ray, which is the model's to take out)", err1 / sum1, err0 / sum1);
            if (R == &handed) {
                const Img hit = ReadBack(R->HitDistance()); long with = 0, bad = 0, all = 0; for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { if (!floor(x, y)) continue; const float t = hit.at(x, y)[0]; ++all; with += t > 0; bad += !(t >= 0 && t <= 65504); }
                Expect(with > 0.98 * all && !bad, "    the hit distance: %ld of %ld floor pixels have one, %ld not a distance", with, all, bad); R->settings.rare = false; Fresh(*R); frameIndex = at; continue; }   // (the frame numbers the checks behind this one get: as without it)
            SavePng(out + (R == &reflFull ? "rare_raw.png" : "rare_raw_half.png"), raw1, RW(), RH(), 4); SavePng(out + (R == &reflFull ? "rare_on.png" : "rare_on_half.png"), even1, RW(), RH(), 4);
            // the pass's own denoiser behind it (no Ray Reconstruction): there a rare sample is a dot over several pixels for as long as the history, so: over twice the surroundings
            R->settings.denoise = true; long two[2] = {}, m2 = 0; Img own[2], mean[2];
            for (int k = 0; k < 2; ++k) { R->settings.rare = k != 0; Fresh(*R); mean[k] = MeanResult(*R, cam, dark, 160, 128, true); own[k] = ReadBack(R->Result()); }
            const Stat t = Compare(mean[1], raw, floor, 8), t0 = Compare(mean[0], raw, floor, 8); double offOwn = 0, off0 = 0; for (int k = 0; k < 3; ++k) { offOwn = (std::max)(offOwn, std::fabs(t.mean[k] / t.refMean[k] - 1)); off0 = (std::max)(off0, std::fabs(t0.mean[k] / t0.refMean[k] - 1)); }
            for (int y = 8; y < (int)RH() - 8; ++y) for (int x = 8; x < (int)RW() - 8; ++x) { if (!floor(x, y) || !floor(x - 8, y - 8) || !floor(x + 8, y + 8) || !floor(x - 8, y + 8) || !floor(x + 8, y - 8)) continue;
                double m = 0; for (int j = -4; j <= 4; ++j) for (int i = -4; i <= 4; ++i) m += Lum(even.at(x + i, y + j)); m /= 81; ++m2; for (int k = 0; k < 2; ++k) two[k] += Lum(own[k].at(x, y)) > 2 * m; }
            Expect(two[1] * 20 < two[0] && offOwn < 0.06, "    with the pass's own denoiser: pixels over twice their surroundings, of %ld: %ld without it, %ld with it; the mean light off by %.2f %% of the raw trace's (without it %.2f %%)", m2, two[0], two[1], 100 * offOwn, 100 * off0);
            R->settings.rare = false; R->settings.denoise = was; Fresh(*R);
        }
        objects[I_GLOW].on = glow; objects[I_LAMP].on = false; lightsSet = lamps;
    };
    if (getenv("REFL_RARE_ONLY")) { rareChecks(); printf("\n%s (%d failed; check 14 alone)\n", failures ? "FAILED" : "all checks passed", failures); return failures ? 1 : 0; }
    rareChecks();
    if (liteOnly) { liteChecks(); waterChecks(); groundChecks(); printf("\n%s (%d failed; the cheap profile's checks alone). Pictures in %s\n", failures ? "FAILED" : "all checks passed", failures, out.c_str()); return failures ? 1 : 0; }

    // ---- 1. the estimator: raw rays against the reference (no reuse, no denoiser, sky from the cube map) ----------------
    printf("\n1. One ray a traced pixel, averaged over 64 frames, against 256 rays a pixel drawn another way (hits lit by the pass, sky from the cube map)\n");
    Opt plain = base; plain.reuse = false;
    Img refFlat = Reference(cam, plain, 256, 0, &material);
    {
        auto meets = [&](int inst, int code) { return Mask([&, inst, code](int x, int y) { return InstOf(material, x, y) == inst && CodeOf(refFlat, x, y) == code; }); };
        refl.settings.denoise = false; reflFull.settings.denoise = false;
        Fresh(reflFull); Img full = MeanResult(reflFull, cam, plain, 0, 64);
        Fresh(refl); Img half = MeanResult(refl, cam, plain, 0, 64);
        Fresh(refl); Img one = Settle(refl, cam, plain, 1);
        refl.settings.denoise = true; reflFull.settings.denoise = true;
        const int insts[3] = { I_MIRROR, I_GLOSSY, I_PANEL }; const char* names[3] = { "smooth floor (gloss 1)", "glossy floor (gloss 0.6)", "smooth wall panel" };
        for (int i = 0; i < 3; ++i) {
            Stat f = Compare(full, refFlat, on(insts[i])), h = Compare(half, refFlat, on(insts[i])), hi = Compare(half, refFlat, on(insts[i]), 3), o1 = Compare(one, refFlat, on(insts[i]));
            double bias = 0; for (int k = 0; k < 3; ++k) bias = (std::max)(bias, std::fabs(f.mean[k] - f.refMean[k]) / (f.refMean[k] + 1e-6));
            Expect(f.n > 2000 && f.Rel() < 0.05 && bias < 0.01, "%s, one ray a pixel: relative error %.4f over %ld pixels (what 64 rays leave of the noise); mean %.3f %.3f %.3f, reference %.3f %.3f %.3f", names[i], f.Rel(), f.n, f.mean[0], f.mean[1], f.mean[2], f.refMean[0], f.refMean[1], f.refMean[2]);
            Expect(h.Rel() < 0.08 && hi.Rel() < 0.05, "%s, half resolution: relative error %.4f (away from the surface's edges %.4f); a single frame's raw rays: %.3f", names[i], h.Rel(), hi.Rel(), o1.Rel());
        }
        Stat sky = Compare(full, refFlat, meets(I_MIRROR, 1), 2);
        Expect(sky.n > 1000 && sky.Rel() < 0.02, "sky in the smooth floor (cube map lookup): relative error %.4f over %ld pixels", sky.Rel(), sky.n);
        SavePng(out + "reference_256.png", refFlat, RW(), RH(), 1); SavePng(out + "raw_1_ray.png", one, RW(), RH(), 1); SavePng(out + "raw_mean_64.png", half, RW(), RH(), 1);
    }

    // ---- 2. coverage: what is traced ------------------------------------------------------------------------------------
    printf("\n2. What is traced\n");
    {
        Fresh(refl); Img res = Settle(refl, cam, plain, 2); Img raw = ReadBack(refl.Raw());
        long rough = 0, roughOn = 0, glossy = 0, glossyOn = 0, traced = 0; const UINT tw = refl.TracedWidth(), th = refl.TracedHeight();
        for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { int i = InstOf(material, x, y); bool a = res.at(x, y)[3] > 0;
            if (i == I_ROUGH || i == I_WALL || i == I_RED) { ++rough; roughOn += a; } if (i == I_MIRROR || i == I_GLOSSY || i == I_PANEL) { ++glossy; glossyOn += a; } }
        for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) if (raw.at((int)x, (int)y)[3] >= 0) ++traced;
        Expect(roughOn == 0 && rough > 10000, "surfaces under the gloss threshold (rough strip, wall, red box: %ld pixels) get no traced reflection: %ld with one", rough, roughOn);
        Expect(glossyOn > glossy * 0.995, "surfaces over it are covered: %ld of %ld pixels", glossyOn, glossy);
        refl.settings.glossMin = 0.7f; Fresh(refl); Settle(refl, cam, plain, 2); Img raw2 = ReadBack(refl.Raw()); long traced2 = 0; refl.settings.glossMin = 0.3f;
        for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) if (raw2.at((int)x, (int)y)[3] >= 0) ++traced2;
        Expect(traced2 < traced * 0.8 && traced2 > 0, "rays a frame: %ld of %u traced pixels at gloss threshold 0.3, %ld at 0.7 (the glossy floor drops out)", traced, tw * th, traced2);
    }

    // ---- 3. no self-intersection ----------------------------------------------------------------------------------------
    printf("\n3. Self-intersection\n");
    {
        refl.settings.denoise = false;
        for (int view = 0; view < 2; ++view) {
            Camera c = cam; if (view) { c.eye = { 30, -390, 14 }; c.target = { 0, 300, 20 }; c.Update(); }   // the second view skims the floor
            Img mat; Img ref = Reference(c, plain, 64, 0, &mat);
            Fresh(refl); Settle(refl, c, plain, 1); Img raw = ReadBack(refl.Raw()); const UINT tw = refl.TracedWidth(), th = refl.TracedHeight();
            long traced = 0, nearHits = 0, hits = 0, skyPix = 0; double lumSum = 0, lumRef = 0;
            auto open = [&](int fx, int fy) { for (int j = -6; j <= 6; j += 2) for (int i = -6; i <= 6; i += 2) { int qx = fx + i, qy = fy + j; if (qx < 0 || qy < 0 || qx >= (int)RW() || qy >= (int)RH() || InstOf(mat, qx, qy) != I_MIRROR || CodeOf(ref, qx, qy) != 1) return false; } return true; };
            for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) { const float* p = raw.at((int)x, (int)y); if (p[3] < 0) continue; ++traced;
                int fx = (int)x * 2, fy = (int)y * 2; if (open(fx, fy)) { ++skyPix; hits += p[3] > 0; nearHits += p[3] > 0 && p[3] < 4.0f; lumSum += Lum(p); lumRef += Lum(ref.at(fx, fy)); } }
            Expect(traced > 20000 && skyPix > 300 && nearHits == 0, "%s: %ld rays, %ld of them from smooth floor that mirrors open sky with nothing standing near: %ld stopped within 4 units of their start", view ? "skimming the floor (eye 14 units up)" : "the test view", traced, skyPix, nearHits);
            Expect(std::fabs(lumSum / lumRef - 1) < 0.02, "    their mean brightness over the reference's: %.4f (%ld of them hit something further off: the lobe's tail, as %.1f%% of the reference's rays do)", lumSum / lumRef, hits, 100.0 * hits / skyPix);
        }
        refl.settings.denoise = true;
    }

    // ---- 4. the denoiser ------------------------------------------------------------------------------------------------
    printf("\n4. Accumulation and filter, still view, hits lit by the pass (48 frames)\n");
    {
        Fresh(refl); Img den = Settle(refl, cam, plain, 48); Img hist = ReadBack(refl.History());
        Stat m = Compare(den, refFlat, on(I_MIRROR)), g = Compare(den, refFlat, on(I_GLOSSY)), p = Compare(den, refFlat, on(I_PANEL)), gi = Compare(den, refFlat, on(I_GLOSSY), 3);
        refl.settings.denoise = false; Fresh(refl); Img one = Settle(refl, cam, plain, 1); refl.settings.denoise = true;
        Stat g1 = Compare(one, refFlat, on(I_GLOSSY)), m1 = Compare(one, refFlat, on(I_MIRROR));
        Expect(g.Rel() < 0.10 && g.Rel() < g1.Rel() * 0.5, "glossy floor: relative error %.4f denoised (%.4f away from edges) against %.4f for one frame's raw rays", g.Rel(), gi.Rel(), g1.Rel());
        Expect(m.Rel() < 0.08, "smooth floor: %.4f denoised, %.4f raw (the filter must not blur what is already sharp)", m.Rel(), m1.Rel());
        Expect(p.Rel() < 0.08, "smooth wall panel: %.4f", p.Rel());
        Fresh(refl); Img first = Settle(refl, cam, plain, 1); Stat gf = Compare(first, refFlat, on(I_GLOSSY));
        printf("      first frame (no history, filter alone): glossy floor %.4f\n", gf.Rel());
        Img a = Settle(refl, cam, plain, 47), b = Settle(refl, cam, plain, 1); Stat st = Compare(a, b, on(I_GLOSSY));
        Expect(st.Rel() < 0.03, "frame-to-frame change of the denoised glossy floor, still view: %.4f", st.Rel());
        double len = 0; long n = 0; const UINT tw = refl.TracedWidth(), th = refl.TracedHeight();
        for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) if (InstOf(material, (int)x * 2, (int)y * 2) == I_GLOSSY) { len += hist.at((int)x, (int)y)[3]; ++n; }
        Expect(n > 0 && len / n > 20, "history on the glossy floor after 48 still frames: %.1f frames of 24", n ? len / n : 0.0);
        SavePng(out + "denoised.png", den, RW(), RH(), 1);
    }

    // ---- 5. last frame's lit colour at hits the camera sees ----------------------------------------------------------------
    printf("\n5. Hits the camera sees take last frame's lit colour; the others are lit by the pass\n");
    Img refDetail = Reference(cam, base, 256, 1, &material);
    {
        auto meets = [&](int inst, int code) { return Mask([&, inst, code](int x, int y) { return InstOf(material, x, y) == inst && CodeOf(refDetail, x, y) == code; }); };
        Fresh(reflFull); Img reuse = Settle(reflFull, cam, base, 40); Img geo = ReadBack(reflFull.Geo());
        Fresh(reflFull); Img lit = Settle(reflFull, cam, plain, 40);
        Mask wallInFloor = meets(I_MIRROR, 2 + I_WALL);
        Stat r = Compare(reuse, refDetail, wallInFloor, 2), l = Compare(lit, refDetail, wallInFloor, 2);
        double cRef = Contrast(refDetail, wallInFloor), cReuse = Contrast(reuse, wallInFloor), cLit = Contrast(lit, wallInFloor);
        Expect(r.n > 3000 && r.Rel() < 0.10, "the checkered wall mirrored in the smooth floor, with reuse: relative error %.4f against the picture's own colours (%ld pixels)", r.Rel(), r.n);
        Expect(std::fabs(cReuse - cRef) < 0.1 * cRef && l.Rel() > 2 * r.Rel(), "    its checker pattern (spread of luma over mean): reference %.3f, with reuse %.3f, lit by the pass %.3f (one colour a texture: error %.4f)", cRef, cReuse, cLit, l.Rel());
        // where each ray's colour came from (geo.b = alpha + 2 x source)
        long src[4] = {}, yellow = 0, yellowLit = 0, wall = 0, wallScreen = 0;
        for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) { const float* gq = geo.at(x, y); if (gq[3] <= 0) continue; int s = (int)(gq[2] * 0.5f); if (s < 0 || s > 3) continue; ++src[s];
            if (InstOf(material, x, y) == I_PANEL && CodeOf(refDetail, x, y) == 2 + I_YELLOW) { ++yellow; yellowLit += s == 1; }
            if (wallInFloor(x, y)) { ++wall; wallScreen += s == 0; } }
        Expect(wall > 0 && wallScreen > wall * 0.8, "    pixels of the floor whose mirror direction meets the wall, whose ray took last frame's colour: %ld of %ld (the rest: the lobe's tail went elsewhere, or a box hides that part of the wall)", wallScreen, wall);
        Mask yellowInPanel = meets(I_PANEL, 2 + I_YELLOW); Stat y = Compare(reuse, refDetail, yellowInPanel, 2);
        long yellowScreen = 0; for (int yy = 0; yy < (int)RH(); ++yy) for (int x = 0; x < (int)RW(); ++x) if (InstOf(material, x, yy) == I_PANEL && CodeOf(refDetail, x, yy) == 2 + I_YELLOW && geo.at(x, yy)[3] > 0 && (int)(geo.at(x, yy)[2] * 0.5f) == 0) ++yellowScreen;
        Expect(yellow > 2000 && yellowLit > yellow * 0.8 && yellowScreen < yellow * 0.03, "the yellow wall behind the camera, never in the picture, shows in the wall panel: %ld panel pixels mirror it, %ld of them lit by the pass, %ld took the picture (the floor, in the lobe's tail), the rest sky", yellow, yellowLit, yellowScreen);
        Expect(y.Rel() < 0.08 && y.mean[0] > 2 * y.mean[2] && y.mean[1] > 2 * y.mean[2] && y.mean[0] > 0.05, "    its colour there: %.3f %.3f %.3f (reference %.3f %.3f %.3f), relative error %.4f", y.mean[0], y.mean[1], y.mean[2], y.refMean[0], y.refMean[1], y.refMean[2], y.Rel());
        printf("      sources over all rays: last frame's picture %ld, lit by the pass %ld, sky from the picture %ld, sky from the cube map %ld\n", src[0], src[1], src[2], src[3]);
        // the same at half resolution with the denoiser: the configuration the game runs
        Fresh(refl); Img game = Settle(refl, cam, base, 48); Stat gm = Compare(game, refDetail, on(I_MIRROR)), gg = Compare(game, refDetail, on(I_GLOSSY)), gw = Compare(game, refDetail, wallInFloor, 2);
        Expect(gm.Rel() < 0.12 && gg.Rel() < 0.10, "default settings (half resolution, reuse, denoiser), 48 frames: smooth floor %.4f, glossy floor %.4f, the wall in the smooth floor %.4f (checker %.3f of %.3f)", gm.Rel(), gg.Rel(), gw.Rel(), Contrast(game, wallInFloor), cRef);
        SavePng(out + "reuse_full_res.png", reuse, RW(), RH(), 1); SavePng(out + "lit_by_pass_full_res.png", lit, RW(), RH(), 1); SavePng(out + "reference_detail.png", refDetail, RW(), RH(), 1);
        SavePng(out + "default_settings.png", game, RW(), RH(), 1); SavePng(out + "final.png", ReadBack(LastColor()), RW(), RH(), 1);
        refl.settings.debug = 2; Img dbg = Settle(refl, cam, base, 2); refl.settings.debug = 0; SavePng(out + "debug_sources.png", dbg, RW(), RH(), 1);
        Opt alone = base; alone.mode = 1; Fresh(refl); Settle(refl, cam, alone, 2); SavePng(out + "final_without_reflections.png", ReadBack(LastColor()), RW(), RH(), 1);
    }

    // ---- 6. the sky ----------------------------------------------------------------------------------------------------------
    printf("\n6. Misses\n");
    {
        Fresh(reflFull); Img res = Settle(reflFull, cam, base, 40); Img geo = ReadBack(reflFull.Geo());
        Opt noCube = base; noCube.cube = false; Fresh(reflFull); Img resNo = Settle(reflFull, cam, noCube, 40);
        Opt amb = plain; amb.cube = false; Fresh(reflFull); Img resAmb = Settle(reflFull, cam, amb, 40);
        Img refAmb = Reference(cam, plain, 128, 2, &material);
        Mask skyAll = [&](int x, int y) { return InstOf(material, x, y) == I_MIRROR && CodeOf(refDetail, x, y) == 1; };
        Mask skyScreen = [&](int x, int y) { return skyAll(x, y) && (int)(geo.at(x, y)[2] * 0.5f) == 2; };
        Stat s = Compare(res, refDetail, skyScreen), sNo = Compare(resNo, refDetail, skyScreen), a = Compare(resAmb, refAmb, skyAll, 2), cost = Compare(refAmb, refDetail, skyAll);
        long all = 0, scr = 0; for (int y = 0; y < (int)RH(); ++y) for (int x = 0; x < (int)RW(); ++x) if (skyAll(x, y)) { ++all; scr += skyScreen(x, y); }
        Expect(s.n > 300 && s.Rel() < 0.05, "sky taken from last frame's picture where it is in the picture, from the cube map elsewhere: relative error %.4f against the sky itself over %ld pixels (%ld of the %ld floor pixels that mirror sky found it on screen)", s.Rel(), s.n, scr, all);
        printf("      the same pixels without a cube map (the rays that leave the picture get the ambient): %.4f\n", sNo.Rel());
        Expect(a.Rel() < 0.03, "sky off screen without a cube map = the game's directional ambient: relative error %.4f against a reference with that ambient", a.Rel());
        printf("      what that fallback costs here: the ambient differs from the test's sky by %.3f (relative) where the floor mirrors sky\n", cost.Rel());
    }

    // ---- 7. a moving camera -------------------------------------------------------------------------------------------------
    printf("\n7. Camera moving sideways 6 units a frame for 40 frames, default settings\n");
    {
        Img res[2], hist[2]; Camera last; Img mat;
        for (int v = 0; v < 2; ++v) {
            refl.settings.virtualAlpha = v ? 0.0f : 0.2f; Fresh(refl); Camera prev = cam, now = cam; Settle(refl, cam, base, 8);
            for (int i = 1; i <= 40; ++i) { now = cam; now.eye.x += 6.0f * i; now.target.x += 3.0f * i; now.Update(); Frame(refl, now, prev, base); prev = now; }
            res[v] = ReadBack(refl.Result()); hist[v] = ReadBack(refl.History()); last = now;
        }
        refl.settings.virtualAlpha = 0.2f;
        Img ref = Reference(last, base, 256, 1, &mat);
        auto onM = [&](int inst) { return Mask([&mat, inst](int x, int y) { return InstOf(mat, x, y) == inst; }); };
        Stat m0 = Compare(res[0], ref, onM(I_MIRROR)), m1 = Compare(res[1], ref, onM(I_MIRROR)), g0 = Compare(res[0], ref, onM(I_GLOSSY)), p0 = Compare(res[0], ref, onM(I_PANEL)), p1 = Compare(res[1], ref, onM(I_PANEL));
        double len[2] = {}; long n = 0; const UINT tw = refl.TracedWidth(), th = refl.TracedHeight();
        for (UINT y = 0; y < th; ++y) for (UINT x = 0; x < tw; ++x) if (InstOf(mat, (int)x * 2, (int)y * 2) == I_GLOSSY) { len[0] += hist[0].at((int)x, (int)y)[3]; len[1] += hist[1].at((int)x, (int)y)[3]; ++n; }
        Expect(m0.Rel() < 0.15 && g0.Rel() < 0.12 && p0.Rel() < 0.15, "at the last frame against a reference there: smooth floor %.4f, glossy floor %.4f, wall panel %.4f", m0.Rel(), g0.Rel(), p0.Rel());
        Expect(m0.Rel() <= m1.Rel() * 1.02 && p0.Rel() <= p1.Rel() * 1.02, "    history looked up at the reflected point's image against at the surface's: smooth floor %.4f / %.4f, wall panel %.4f / %.4f", m0.Rel(), m1.Rel(), p0.Rel(), p1.Rel());
        Expect(n > 0 && len[0] / n > 12, "    history kept on the glossy floor while moving: %.1f frames of 24", n ? len[0] / n : 0.0);
        SavePng(out + "moving_camera.png", res[0], RW(), RH(), 1); SavePng(out + "moving_camera_reference.png", ref, RW(), RH(), 1);
    }

    // ---- 8. a moving object -------------------------------------------------------------------------------------------------
    printf("\n8. The blue box jumps 150 units sideways\n");
    {
        Fresh(refl); Settle(refl, cam, base, 32);
        Opt moved = base; moved.shift = { 150, 0, 0 }; Img mat; Img refNew = Reference(cam, moved, 128, 1, &mat);
        Mask was = [&](int x, int y) { int i = InstOf(material, x, y); return (i == I_MIRROR || i == I_GLOSSY) && CodeOf(refDetail, x, y) == 2 + I_BLUE && CodeOf(refNew, x, y) != 2 + I_BLUE && CodeOf(refNew, x, y) != 2 + I_PANEL && InstOf(mat, x, y) == i; };   // (not where the panel shows now: the pass gives it its own reflection, through last frame's picture, and the reference does not)
        Stat before = Compare(ReadBack(refl.Result()), refNew, was);
        Opt jump = moved; jump.shiftWas = { 0, 0, 0 }; Frame(refl, cam, cam, jump); Stat f1 = Compare(ReadBack(refl.Result()), refNew, was);
        Opt rest = moved; rest.shiftWas = moved.shift; Frame(refl, cam, cam, rest); Stat f2 = Compare(ReadBack(refl.Result()), refNew, was); for (int i = 0; i < 6; ++i) Frame(refl, cam, cam, rest); Stat f8 = Compare(ReadBack(refl.Result()), refNew, was);
        for (int i = 0; i < 16; ++i) Frame(refl, cam, cam, rest); Img r24 = ReadBack(refl.Result()); Stat f24 = Compare(r24, refNew, was);
        SavePng(out + "moved_box_24.png", r24, RW(), RH(), 1); SavePng(out + "moved_box_reference.png", refNew, RW(), RH(), 1);
        Expect(before.n > 500 && f8.Rel() < 0.25 * before.Rel() + 0.05, "where the floor mirrored the box and no longer does (%ld pixels): relative error before the jump %.3f, one frame after %.3f (last frame's picture still shows the box there), two after %.3f, eight after %.3f, 24 after %.3f", before.n, before.Rel(), f1.Rel(), f2.Rel(), f8.Rel(), f24.Rel());
    }

    // ---- 9. render scale 0.667 with the game's jitter ---------------------------------------------------------------------------
    printf("\n9. The game renders into 0.667 of each side of its targets, jittered (DLSS quality)\n");
    {
        Fresh(refl); Settle(refl, cam, base, 2); Img before = ReadBack(refl.Result());   // every pixel of the full-size result written once
        gScale = 2.0f / 3; Camera c = cam; c.Update();
        Img mat; Img ref = Reference(c, base, 256, 1, &mat); Img refF = Reference(c, plain, 256, 0);
        auto onS = [&](int inst) { return Mask([&mat, inst](int x, int y) { return InstOf(mat, x, y) == inst; }); };
        Mask wallInFloor = [&](int x, int y) { return InstOf(mat, x, y) == I_MIRROR && CodeOf(ref, x, y) == 2 + I_WALL; };
        Fresh(refl); Img res = Settle(refl, c, base, 48, true); Img full = ReadBack(refl.Result());
        Stat m = Compare(res, ref, onS(I_MIRROR)), g = Compare(res, ref, onS(I_GLOSSY)), p = Compare(res, ref, onS(I_PANEL));
        Expect(refl.TracedWidth() == (RW() + 1) / 2 && m.n > 20000, "rendered %ux%u of %ux%u, traced grid %ux%u", RW(), RH(), W, H, refl.TracedWidth(), refl.TracedHeight());
        Expect(m.Rel() < 0.12 && g.Rel() < 0.10 && p.Rel() < 0.12, "default settings, 48 jittered frames, against an unjittered reference: smooth floor %.4f, glossy floor %.4f, wall panel %.4f", m.Rel(), g.Rel(), p.Rel());
        long outside = 0, changed = 0; for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) if (x >= (int)RW() || y >= (int)RH()) { ++outside; const float* a = full.at(x, y); const float* b = before.at(x, y); if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2] || a[3] != b[3]) ++changed; }
        Expect(changed == 0, "nothing is written outside the rendered rectangle: %ld of %ld pixels there changed", changed, outside);
        // the un-jitter: raw rays (one a pixel, no denoiser) averaged over two jitter cycles, once with the jitter the
        // frames were drawn with and once with its sign flipped
        // (with the lobe narrowed to a true mirror, so that a pixel's shift shows)
        reflFull.settings.denoise = false; Stat e[2]; const float cap = refl.settings.alphaCap; refl.settings.alphaCap = reflFull.settings.alphaCap = 0.002f;
        Img refSharp = Reference(c, base, 64, 1);
        { Fresh(reflFull); Img r = MeanResult(reflFull, c, base, 8, 16, false); printf("      (the same view without jitter: %.4f)\n", Compare(r, refSharp, wallInFloor, 2).Rel()); }
        for (int wrong = 0; wrong < 2; ++wrong) { Opt o = base; o.jitterSign = wrong ? -1 : 1; Fresh(reflFull); Img r = MeanResult(reflFull, c, o, 8, 16, true); e[wrong] = Compare(r, refSharp, wallInFloor, 2); }
        reflFull.settings.denoise = true; refl.settings.alphaCap = reflFull.settings.alphaCap = cap;
        Expect(e[0].Rel() < 0.10 && e[0].Rel() < 0.9 * e[1].Rel(), "the checkered wall in the floor as a true mirror, through last frame's jittered picture: relative error %.4f with the jitter taken out, %.4f with its sign wrong", e[0].Rel(), e[1].Rel());
        // the same without reuse: only the G-buffer's own reads are in play
        refl.settings.denoise = false; Fresh(refl); Img raw = MeanResult(refl, c, plain, 0, 64, true); refl.settings.denoise = true;
        Stat rm = Compare(raw, refF, onS(I_MIRROR), 3), rg = Compare(raw, refF, onS(I_GLOSSY), 3);
        Expect(rm.Rel() < 0.05 && rg.Rel() < 0.05, "raw rays averaged over 64 jittered frames, hits lit by the pass, away from edges: smooth floor %.4f, glossy floor %.4f", rm.Rel(), rg.Rel());
        SavePng(out + "scale_0667.png", res, RW(), RH(), 1); SavePng(out + "scale_0667_reference.png", ref, RW(), RH(), 1);
        gScale = 1; cam.Update();
    }

    // ---- 10. the weighted result the game adds to its specular light ------------------------------------------------------------
    printf("\n10. The result weighted in the resolve pass (what f4rhi.dll adds to the specular light target)\n");
    {
        Opt alone = base; alone.mode = 2; const UINT at = frameIndex;   // the same frame numbers twice: the same rays
        Fresh(refl); Settle(refl, cam, alone, 12); Img want = ReadBack(LastColor());   // the test's composite: radiance x coverage x ReflWeight, from the unweighted result
        frameIndex = at; refl.settings.weight = 1; Fresh(refl); Img got = Settle(refl, cam, alone, 12); refl.settings.weight = 0;
        Mask glossy = [&](int x, int y) { int i = InstOf(material, x, y); return i == I_MIRROR || i == I_GLOSSY || i == I_PANEL; };
        Stat w = Compare(got, want, glossy);
        Expect(w.n > 100000 && w.Rel() < 0.01, "weight for the game's lighting: relative difference %.5f from the composite's own weighting over %ld pixels (mean added light %.3f %.3f %.3f)", w.Rel(), w.n, w.mean[0], w.mean[1], w.mean[2]);
    }

    liteChecks();
    waterChecks();
    groundChecks();

    printf("\n%s (%d failed). Pictures in %s\n", failures ? "FAILED" : "all checks passed", failures, out.c_str());
    return failures ? 1 : 0;
}
