// Shared pieces of the offline lighting tests (included by one .cpp each): report, reading declared signatures and
// bindings out of shader bytecode, a Direct3D 11 device on the NVIDIA adapter, compiling the replacement sources,
// running a pixel shader over a synthetic G-buffer, comparing pictures, variants.tsv, PNG writing.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
typedef std::vector<uint8_t> Bytes;

static FILE* g_report = nullptr;
static int g_failures = 0;
static void Say(const char* format, ...)
{
    char text[2048];
    va_list a; va_start(a, format); vsnprintf(text, sizeof text, format, a); va_end(a);
    printf("%s\n", text);
    if (g_report) { fprintf(g_report, "%s\n", text); fflush(g_report); }
}
static void Check(bool ok, const char* format, ...)
{
    char text[2048];
    va_list a; va_start(a, format); vsnprintf(text, sizeof text, format, a); va_end(a);
    Say("%s  %s", ok ? "pass" : "FAIL", text);
    if (!ok) ++g_failures;
}
static bool ReadFile(const std::string& path, Bytes& out)
{
    FILE* f = fopen(path.c_str(), "rb"); if (!f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    out.resize(n); size_t got = n ? fread(out.data(), 1, n, f) : 0; fclose(f); return got == (size_t)n;
}
static std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }
static std::vector<std::string> Split(const std::string& s, char by)
{
    std::vector<std::string> out; size_t at = 0;
    for (;;) { size_t e = s.find(by, at); out.push_back(s.substr(at, e == std::string::npos ? e : e - at)); if (e == std::string::npos) break; at = e + 1; }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// What a DXBC container declares: signatures and bindings, read from the ISGN / OSGN chunks and the declarations at
// the head of the code chunk (the game's shaders carry no reflection chunk).
// ---------------------------------------------------------------------------------------------------------------------
struct SigElement { std::string name; uint32_t index, systemValue, componentType, reg; uint8_t mask; };
struct Declared
{
    std::vector<SigElement> in, out;
    std::map<uint32_t, uint32_t> cb;         // slot -> rows
    std::map<uint32_t, uint32_t> sampler;    // slot -> mode
    std::map<uint32_t, uint32_t> srv, uav;   // slot -> kind (opcode << 16 | dimension or stride)
    uint32_t threads[3] = { 0, 0, 0 };
    bool ok = false;
};
static uint32_t U32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void ReadSignature(const uint8_t* chunk, uint32_t size, std::vector<SigElement>& out)
{
    if (size < 8) return;
    uint32_t count = U32(chunk);
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint8_t* e = chunk + 8 + i * 24;
        SigElement s; s.name = reinterpret_cast<const char*>(chunk + U32(e));
        for (auto& c : s.name) c = (char)toupper((unsigned char)c);
        s.index = U32(e + 4); s.systemValue = U32(e + 8); s.componentType = U32(e + 12); s.reg = U32(e + 16); s.mask = e[20];
        out.push_back(s);
    }
}
static Declared ReadDeclared(const Bytes& blob)
{
    Declared d;
    if (blob.size() < 32 || memcmp(blob.data(), "DXBC", 4)) return d;
    uint32_t chunks = U32(blob.data() + 28);
    for (uint32_t c = 0; c < chunks; ++c)
    {
        uint32_t at = U32(blob.data() + 32 + 4 * c);
        const uint8_t* p = blob.data() + at; uint32_t size = U32(p + 4); const uint8_t* body = p + 8;
        if (!memcmp(p, "ISGN", 4)) ReadSignature(body, size, d.in);
        else if (!memcmp(p, "OSGN", 4)) ReadSignature(body, size, d.out);
        else if (!memcmp(p, "SHEX", 4) || !memcmp(p, "SHDR", 4))
        {
            uint32_t words = U32(body + 4);
            const uint32_t* t = reinterpret_cast<const uint32_t*>(body);
            for (uint32_t i = 2; i < words;)
            {
                uint32_t token = t[i], opcode = token & 0x7ff;
                uint32_t length = opcode == 53 ? t[i + 1] : (token >> 24) & 0x7f;
                if (!length) break;
                bool binding = opcode == 88 || opcode == 89 || opcode == 90 || (opcode >= 156 && opcode <= 158) || opcode == 161 || opcode == 162;
                if (binding)
                {
                    uint32_t o = i + 1; uint32_t operand = t[o++];
                    if (operand & 0x80000000u) ++o;
                    uint32_t dims = (operand >> 20) & 3; uint32_t reg = dims > 0 ? t[o] : 0, second = dims > 1 ? t[o + 1] : 0; o += dims;
                    if (opcode == 89) d.cb[reg] = second;
                    else if (opcode == 90) d.sampler[reg] = (token >> 11) & 0xf;
                    else if (opcode == 88) d.srv[reg] = (88u << 16) | ((token >> 11) & 0x1f);
                    else if (opcode == 162) d.srv[reg] = (162u << 16) | t[o];
                    else if (opcode == 161) d.srv[reg] = (161u << 16);
                    else if (opcode == 156) d.uav[reg] = (156u << 16) | ((token >> 11) & 0x1f);
                    else if (opcode == 158) d.uav[reg] = (158u << 16) | t[o];
                    else d.uav[reg] = (157u << 16);
                }
                else if (opcode == 155) { d.threads[0] = t[i + 1]; d.threads[1] = t[i + 2]; d.threads[2] = t[i + 3]; }
                i += length;
            }
            d.ok = true;
        }
    }
    return d;
}
static std::string Compatible(const Declared& original, const Declared& mine, bool composite = false)
{
    std::string why;
    auto sig = [&](const std::vector<SigElement>& a, const std::vector<SigElement>& b, const char* which) {
        if (a.size() != b.size()) { why += std::string(which) + " signature: element count differs; "; return; }
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].name != b[i].name || a[i].index != b[i].index || a[i].reg != b[i].reg || a[i].mask != b[i].mask ||
                a[i].componentType != b[i].componentType || a[i].systemValue != b[i].systemValue)
                why += std::string(which) + " signature: element " + std::to_string(i) + " (" + a[i].name + " / " + b[i].name + ") differs; ";
    };
    sig(original.in, mine.in, "input"); sig(original.out, mine.out, "output");
    for (auto& c : mine.cb) { auto f = original.cb.find(c.first); if (f == original.cb.end() && (c.first == 11 && c.second <= 4 || composite && c.first == 12)) continue;   /* b11: the module's own row (N11_SetTuning); no pixel shader of the game's declares it, unbound it reads 0 */ if (f == original.cb.end()) why += "cb" + std::to_string(c.first) + " not in the original; "; else if (c.second > f->second) why += "cb" + std::to_string(c.first) + " larger than the original's; "; }
    for (auto& s : mine.sampler) { auto f = original.sampler.find(s.first); if (f == original.sampler.end() && composite && (s.first <= 3 || s.first == 7)) continue; if (f == original.sampler.end()) why += "s" + std::to_string(s.first) + " not in the original; "; else if (f->second != s.second) why += "s" + std::to_string(s.first) + " mode differs; "; }
    for (auto& s : mine.srv) { auto f = original.srv.find(s.first); if (f == original.srv.end() && composite && (s.first <= 3 || s.first == 7)) continue;   /* BSDFCompositeShader::SetupTechnique (0x1428766f0) binds these for every technique */ if (f == original.srv.end()) why += "t" + std::to_string(s.first) + " not in the original; "; else if (f->second != s.second) why += "t" + std::to_string(s.first) + " kind differs; "; }
    for (auto& s : mine.uav) { auto f = original.uav.find(s.first); if (f == original.uav.end()) why += "u" + std::to_string(s.first) + " not in the original; "; else if (f->second != s.second) why += "u" + std::to_string(s.first) + " kind differs; "; }
    if (memcmp(original.threads, mine.threads, sizeof mine.threads)) why += "thread group differs; ";
    return why;
}
static std::string Describe(const Declared& d)
{
    std::string s;
    for (auto& c : d.cb) s += "b" + std::to_string(c.first) + "[" + std::to_string(c.second) + "] ";
    for (auto& c : d.sampler) s += "s" + std::to_string(c.first) + " ";
    for (auto& c : d.srv) s += "t" + std::to_string(c.first) + " ";
    for (auto& c : d.uav) s += "u" + std::to_string(c.first) + " ";
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
// Direct3D 11
// ---------------------------------------------------------------------------------------------------------------------
static ComPtr<ID3D11Device> g_device;
static ComPtr<ID3D11DeviceContext> g_context;
static ComPtr<ID3D11VertexShader> g_vs;
static std::string g_lighting, g_shaders, g_out;

static bool CreateDevice()
{
    ComPtr<IDXGIFactory1> factory; if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> pick;
    for (UINT i = 0;; ++i)
    {
        ComPtr<IDXGIAdapter1> a; if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
        if (wcsstr(d.Description, L"NVIDIA")) { pick = a; Say("adapter %u: %ls", i, d.Description); break; }
    }
    if (!pick) { Say("no adapter whose name contains NVIDIA"); return false; }
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0, got;
    return SUCCEEDED(D3D11CreateDevice(pick.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &g_device, &got, &g_context));
}

// #include "x" and "../x" from either rhi\lighting or rhi\lighting\test; files generated from game data (the shadow
// filter offsets of the parity builds) from the output folder under .local
struct Includer : ID3DInclude
{
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* bytes) override
    {
        std::string n = name; if (n.rfind("../", 0) == 0) n = n.substr(3);
        Bytes b; if (!ReadFile(g_lighting + "\\" + n, b) && !ReadFile(g_lighting + "\\test\\" + n, b) && !ReadFile(g_out + "\\" + n, b)) return E_FAIL;
        uint8_t* copy = new uint8_t[b.size() + 1]; memcpy(copy, b.data(), b.size()); *data = copy; *bytes = (UINT)b.size(); return S_OK;
    }
    HRESULT __stdcall Close(LPCVOID data) override { delete[] static_cast<const uint8_t*>(data); return S_OK; }
};
static bool Compile(const std::string& file, const std::string& defines, const char* target, Bytes& out)
{
    std::vector<std::string> names = Split(defines, ';'); std::vector<std::string> values(names.size(), "1");
    std::vector<D3D_SHADER_MACRO> macros;
    for (size_t i = 0; i < names.size(); ++i)
    {
        if (names[i].empty()) continue;
        size_t eq = names[i].find('='); if (eq != std::string::npos) { values[i] = names[i].substr(eq + 1); names[i] = names[i].substr(0, eq); }
    }
    for (size_t i = 0; i < names.size(); ++i) if (!names[i].empty()) macros.push_back({ names[i].c_str(), values[i].c_str() });
    macros.push_back({ nullptr, nullptr });
    ComPtr<ID3DBlob> code, errors; Includer includer;
    HRESULT hr = D3DCompileFromFile(Wide(file).c_str(), macros.data(), &includer, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(hr)) { Say("compile %s [%s] failed: %s", file.c_str(), defines.c_str(), errors ? (const char*)errors->GetBufferPointer() : "?"); return false; }
    out.assign((uint8_t*)code->GetBufferPointer(), (uint8_t*)code->GetBufferPointer() + code->GetBufferSize());
    return true;
}

struct Tex
{
    ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11RenderTargetView> rtv; ComPtr<ID3D11UnorderedAccessView> uav;
    UINT w = 0, h = 0;
};
static Tex MakeTex(UINT w, UINT h, const float* rgba, bool target, bool unordered = false)
{
    Tex t; t.w = w; t.h = h;
    D3D11_TEXTURE2D_DESC d = {}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (target ? D3D11_BIND_RENDER_TARGET : 0) | (unordered ? D3D11_BIND_UNORDERED_ACCESS : 0);
    D3D11_SUBRESOURCE_DATA init = { rgba, w * 16, 0 };
    g_device->CreateTexture2D(&d, rgba ? &init : nullptr, &t.tex);
    g_device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    if (target) g_device->CreateRenderTargetView(t.tex.Get(), nullptr, &t.rtv);
    if (unordered) g_device->CreateUnorderedAccessView(t.tex.Get(), nullptr, &t.uav);
    return t;
}
static std::vector<float> ReadBack(const Tex& t)
{
    D3D11_TEXTURE2D_DESC d; t.tex->GetDesc(&d); d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging; g_device->CreateTexture2D(&d, nullptr, &staging);
    g_context->CopyResource(staging.Get(), t.tex.Get());
    D3D11_MAPPED_SUBRESOURCE m; std::vector<float> out((size_t)t.w * t.h * 4);
    if (SUCCEEDED(g_context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
    {
        for (UINT y = 0; y < t.h; ++y) memcpy(&out[(size_t)y * t.w * 4], (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)t.w * 16);
        g_context->Unmap(staging.Get(), 0);
    }
    return out;
}
static ComPtr<ID3D11Buffer> MakeCb(const void* data, UINT bytes)
{
    D3D11_BUFFER_DESC d = {}; d.ByteWidth = (bytes + 15) & ~15u; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER; d.Usage = D3D11_USAGE_DEFAULT;
    std::vector<uint8_t> padded(d.ByteWidth); memcpy(padded.data(), data, bytes);
    D3D11_SUBRESOURCE_DATA init = { padded.data(), 0, 0 }; ComPtr<ID3D11Buffer> b; g_device->CreateBuffer(&d, &init, &b); return b;
}
static ComPtr<ID3D11ShaderResourceView> MakeStructured(const void* data, UINT count, UINT stride)
{
    D3D11_BUFFER_DESC d = {}; d.ByteWidth = count * stride; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.StructureByteStride = stride;
    D3D11_SUBRESOURCE_DATA init = { data, 0, 0 }; ComPtr<ID3D11Buffer> b; g_device->CreateBuffer(&d, &init, &b);
    ComPtr<ID3D11ShaderResourceView> v; g_device->CreateShaderResourceView(b.Get(), nullptr, &v); return v;
}

// ---------------------------------------------------------------------------------------------------------------------
// The scene the light shaders see: G-buffer textures and constants.
// ---------------------------------------------------------------------------------------------------------------------
struct Camera
{
    float sx, sy, A, B;      // projection: clip = (sx x, sy y, A z + B, z); view space looks down +z
    void Set(float fovY, float aspect, float zn, float zf) { sy = 1.0f / tanf(fovY * 0.5f); sx = sy / aspect; A = zf / (zf - zn); B = -zn * zf / (zf - zn); }
    void InverseRows(float* rows) const      // four rows of 4, for dp4(row, (ndc.x, ndc.y, z, 1))
    {
        memset(rows, 0, 64); rows[0] = 1 / sx; rows[5] = 1 / sy; rows[11] = 1; rows[14] = 1 / B; rows[15] = -A / B;
    }
    float NdcDepth(float z) const { return A + B / z; }
};
struct Scene
{
    UINT w = 0, h = 0;
    std::vector<float> albedo, normal, material, depth;    // rgba each
    std::vector<uint8_t> covered;
    Tex tAlbedo, tNormal, tMaterial, tDepth, tProjected;
    ComPtr<ID3D11ShaderResourceView> shadow;               // shadow map array, bound as t4 and t5 (optional)
    float cb2[28 * 4] = {}, cb12[48 * 4] = {};
    Camera world, firstPerson;
    void Upload()
    {
        tAlbedo = MakeTex(w, h, albedo.data(), false); tNormal = MakeTex(w, h, normal.data(), false);
        tMaterial = MakeTex(w, h, material.data(), false); tDepth = MakeTex(w, h, depth.data(), false);
    }
    void SetPixel(UINT x, UINT y, const float* P, const float* N, const float* alb, const float* mat, bool first)
    {
        size_t i = ((size_t)y * w + x) * 4;
        float nz = std::min(N[2], 0.999999f), s = 1.0f / sqrtf(8.0f * (1.0f - nz));
        normal[i] = N[0] * s + 0.5f; normal[i + 1] = N[1] * s + 0.5f; normal[i + 2] = 0; normal[i + 3] = 0;
        memcpy(&albedo[i], alb, 16); memcpy(&material[i], mat, 16);
        // the shaders undo: z = d * 100 (first person, d <= 0.01) or z = d * 1.01 - 0.01
        float d = first ? firstPerson.NdcDepth(P[2]) / 100.0f : (world.NdcDepth(P[2]) + 0.01f) / 1.01f;
        depth[i] = d; depth[i + 1] = depth[i + 2] = depth[i + 3] = 0; covered[(size_t)y * w + x] = 1;
    }
    void Init(UINT width, UINT height, float fovY)
    {
        w = width; h = height; size_t n = (size_t)w * h * 4;
        albedo.assign(n, 0); normal.assign(n, 0.5f); material.assign(n, 0); depth.assign(n, 1.0f); covered.assign((size_t)w * h, 0);
        world.Set(fovY, (float)w / h, 10.0f, 30000.0f); firstPerson.Set(fovY, (float)w / h, 1.0f, 2000.0f);
        world.InverseRows(&cb12[20 * 4]); firstPerson.InverseRows(&cb12[24 * 4]);
        float hairScale[4] = { 0.6f, 60.0f, 0.4f, 6.0f }, hairShift[4] = { 0.12f, -0.2f, 0, 0 };
        memcpy(&cb12[28 * 4], hairScale, 16); memcpy(&cb12[29 * 4], hairShift, 16);
        SetRatio(1.0f);
    }
    void SetRatio(float r)
    {
        cb2[0] = 1.0f / (r * w); cb2[1] = 1.0f / (r * h); cb2[22 * 4] = cb2[22 * 4 + 1] = r; cb2[27 * 4] = cb2[27 * 4 + 1] = r;
    }
    // view-space direction of the ray through a pixel centre (z = 1)
    void Ray(UINT x, UINT y, float* d) const { d[0] = ((x + 0.5f) / w * 2 - 1) / world.sx; d[1] = ((1 - (y + 0.5f) / h) * 2 - 1) / world.sy; d[2] = 1; }
    void Row(int row, float a, float b, float c, float d) { cb2[row * 4] = a; cb2[row * 4 + 1] = b; cb2[row * 4 + 2] = c; cb2[row * 4 + 3] = d; }
};

static ComPtr<ID3D11SamplerState> g_point, g_linear;
static ComPtr<ID3D11SamplerState> g_compare;               // s5 of the shaders with shadow maps (optional)
struct Picture { std::vector<float> diffuse, specular; };

static bool RunPs(const Bytes& code, Scene& s, Picture& out, ID3D11ShaderResourceView* extra = nullptr)
{
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(g_device->CreatePixelShader(code.data(), code.size(), nullptr, &ps))) { Say("CreatePixelShader failed"); return false; }
    Tex a = MakeTex(s.w, s.h, nullptr, true), b = MakeTex(s.w, s.h, nullptr, true);
    const float clear[4] = { -1, -1, -1, -1 };
    g_context->ClearRenderTargetView(a.rtv.Get(), clear); g_context->ClearRenderTargetView(b.rtv.Get(), clear);
    ComPtr<ID3D11Buffer> cb2 = MakeCb(s.cb2, sizeof s.cb2), cb12 = MakeCb(s.cb12, sizeof s.cb12);
    ID3D11Buffer* cbs2[1] = { cb2.Get() }; ID3D11Buffer* cbs12[1] = { cb12.Get() };
    g_context->PSSetConstantBuffers(2, 1, cbs2); g_context->PSSetConstantBuffers(12, 1, cbs12);
    ID3D11ShaderResourceView* srvs[10] = { s.tAlbedo.srv.Get(), s.tNormal.srv.Get(), s.tMaterial.srv.Get(), s.tDepth.srv.Get(), s.shadow.Get(), s.shadow.Get(), nullptr, s.tProjected.srv.Get(), nullptr, extra };
    g_context->PSSetShaderResources(0, 10, srvs);
    ID3D11SamplerState* samplers[8] = { g_point.Get(), g_point.Get(), g_point.Get(), g_point.Get(), g_point.Get(), g_compare ? g_compare.Get() : g_point.Get(), g_point.Get(), g_linear.Get() };
    g_context->PSSetSamplers(0, 8, samplers);
    ID3D11RenderTargetView* rtvs[2] = { a.rtv.Get(), b.rtv.Get() };
    g_context->OMSetRenderTargets(2, rtvs, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)s.w, (float)s.h, 0, 1 }; g_context->RSSetViewports(1, &vp);
    g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); g_context->IASetInputLayout(nullptr);
    g_context->VSSetShader(g_vs.Get(), nullptr, 0); g_context->PSSetShader(ps.Get(), nullptr, 0);
    g_context->Draw(3, 0);
    ID3D11RenderTargetView* none[2] = { nullptr, nullptr }; g_context->OMSetRenderTargets(2, none, nullptr);
    out.diffuse = ReadBack(a); out.specular = ReadBack(b);
    return true;
}

struct Difference { size_t count = 0, over1 = 0, over5 = 0, nanMismatch = 0; double worst = 0; float worstA = 0, worstB = 0; };
static void Compare(const std::vector<float>& a, const std::vector<float>& b, Difference& d)
{
    for (size_t i = 0; i < a.size(); ++i)
    {
        ++d.count;
        bool na = !(a[i] == a[i]) || std::isinf(a[i]), nb = !(b[i] == b[i]) || std::isinf(b[i]);
        if (na || nb) { if (na != nb) ++d.nanMismatch; continue; }
        double e = fabs((double)a[i] - b[i]) / (1e-4 + std::max(fabs(a[i]), fabs(b[i])));
        if (e > 0.01) ++d.over1;
        if (e > 0.05) ++d.over5;
        if (e > d.worst) { d.worst = e; d.worstA = a[i]; d.worstB = b[i]; }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Variants and the game's bytecode
// ---------------------------------------------------------------------------------------------------------------------
struct Variant { std::string name, stage, family, source, defines; std::vector<uint32_t> ids; Bytes original; };
static std::vector<Variant> g_variants;

static bool LoadVariants()
{
    Bytes text; if (!ReadFile(g_lighting + "\\variants.tsv", text)) { Say("variants.tsv not found"); return false; }
    for (auto& line : Split(std::string(text.begin(), text.end()), '\n'))
    {
        if (line.empty() || line[0] == '#') continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto f = Split(line, '\t'); if (f.size() < 5) continue;
        Variant v; v.name = f[0]; v.stage = f[1]; v.family = f[2]; v.source = f[4]; v.defines = f.size() > 5 ? f[5] : "";
        for (auto& id : Split(f[3], ',')) v.ids.push_back((uint32_t)strtoul(id.c_str(), nullptr, 0));
        char name[128]; snprintf(name, sizeof name, "\\%s_%s_%x.dxbc", v.family.c_str(), v.stage.c_str(), v.ids[0]);
        if (!ReadFile(g_shaders + name, v.original)) { Say("missing %s%s", g_shaders.c_str(), name); return false; }
        // the other ids must be the same bytes
        for (size_t i = 1; i < v.ids.size(); ++i)
        {
            snprintf(name, sizeof name, "\\%s_%s_%x.dxbc", v.family.c_str(), v.stage.c_str(), v.ids[i]);
            Bytes other; if (!ReadFile(g_shaders + name, other) || other != v.original) { Say("id 0x%x is not the same bytecode as 0x%x", v.ids[i], v.ids[0]); return false; }
        }
        g_variants.push_back(v);
    }
    return !g_variants.empty();
}
static const Variant* Find(const char* name) { for (auto& v : g_variants) if (v.name == name) return &v; return nullptr; }
static bool Build(const Variant& v, int model, Bytes& out, const char* more = "")
{
    std::string defines = v.defines + ";DF_MODEL=" + std::to_string(model) + more;
    return Compile(g_lighting + "\\" + v.source, defines, v.stage == "cs" ? "cs_5_0" : "ps_5_0", out);
}

// A random G-buffer (every pixel its own position, normal, albedo, material; some hair and other material ids) and
// the light constants shared by the tests.
static void RandomScene(Scene& s, UINT w, UINT h, uint32_t seed, float maxGloss)
{
    s.Init(w, h, 1.2f);
    std::mt19937 rng(seed); std::uniform_real_distribution<float> u(0.0f, 1.0f);
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x)
    {
        float d[3]; s.Ray(x, y, d);
        bool first = u(rng) < 0.1f;
        float z = first ? 5.0f + 60.0f * u(rng) : 60.0f + 900.0f * u(rng);
        float P[3] = { d[0] * z, d[1] * z, z };
        // a normal mostly facing the viewer (view direction is -P), sometimes facing away
        float V[3] = { -P[0], -P[1], -P[2] }; float len = sqrtf(V[0] * V[0] + V[1] * V[1] + V[2] * V[2]); for (float& c : V) c /= len;
        float N[3];
        for (;;)
        {
            float a = u(rng) * 2 - 1, b = u(rng) * 2 - 1, c = u(rng) * 2 - 1, l = a * a + b * b + c * c;
            if (l < 0.01f || l > 1) continue;
            l = sqrtf(l); N[0] = a / l; N[1] = b / l; N[2] = c / l;
            float nv = N[0] * V[0] + N[1] * V[1] + N[2] * V[2];
            if (nv < 0.02f && u(rng) < 0.92f) continue;
            if (N[2] > 0.98f) continue;         // the encoding's pole
            break;
        }
        float alb[4] = { u(rng), u(rng), u(rng), u(rng) < 0.5f ? 0.0f : u(rng) };
        float kind = u(rng);
        float mat[4] = { u(rng) * maxGloss, u(rng), u(rng) < 0.6f ? 0.0f : u(rng) * 0.05f, 1.0f };
        if (kind < 0.12f)
        {   // hair: a direction in xyz, id 1
            float a = u(rng) * 2 - 1, b = u(rng) * 2 - 1, c = u(rng) * 2 - 1, l = sqrtf(a * a + b * b + c * c) + 1e-6f;
            mat[0] = a / l; mat[1] = b / l; mat[2] = c / l; mat[3] = 1.0f / 255.0f;
        }
        else if (kind < 0.2f) mat[3] = (float)(2 + (int)(u(rng) * 4)) / 255.0f;
        s.SetPixel(x, y, P, N, alb, mat, first);
    }
    s.Upload();
    std::vector<float> gobo(64 * 64 * 4); for (float& c : gobo) c = u(rng);
    s.tProjected = MakeTex(64, 64, gobo.data(), false);
    s.Row(2, 1.2f, 0.9f, 0.7f, 0);                        // colour
    s.Row(3, 0.05f, 0.9f, 1.7f, 0);                       // attenuation
    float ax[3] = { 0.1f, -0.35f, 0.93f }; float al = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
    s.Row(5, ax[0] / al, ax[1] / al, ax[2] / al, 0.55f);   // spot axis, cos outer
    s.Row(6, 0.08f, 0.10f, -0.05f, 0.40f); s.Row(7, 0.05f, 0.12f, -0.02f, 0.36f); s.Row(8, 0.02f, 0.14f, 0.03f, 0.45f);   // ambient cube
    s.Row(11, 0.004f, 0.0005f, -0.0008f, -0.3f); s.Row(12, -0.0004f, 0.0042f, 0.0006f, -0.6f); s.Row(13, 0.0009f, -0.0003f, 0.004f, -1.3f); s.Row(14, 0.0002f, 0.0001f, 0.0011f, 0.35f);
    s.Row(20, 1.6f, 0.5f, 0.5f, 0);                       // spot exponent
    s.cb12[30 * 4 + 1] = 0.3f;                            // rain
}
static void LightRows(Scene& s, bool sun)
{
    if (sun) { float L[3] = { 0.35f, 0.55f, -0.76f }; float l = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]); s.Row(1, L[0] / l, L[1] / l, L[2] / l, 0); }
    else s.Row(1, 40.0f, 90.0f, 330.0f, 800.0f);
}
// ---------------------------------------------------------------------------------------------------------------------
// PNG
// ---------------------------------------------------------------------------------------------------------------------
static uint32_t Crc(const uint8_t* p, size_t n, uint32_t crc = 0)
{
    static uint32_t table[256]; static bool made = false;
    if (!made) { for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1; table[i] = c; } made = true; }
    crc = ~crc; for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8); return ~crc;
}
static void WritePng(const std::string& path, UINT w, UINT h, const std::vector<uint8_t>& rgb)
{
    std::vector<uint8_t> raw; raw.reserve((size_t)h * (w * 3 + 1));
    for (UINT y = 0; y < h; ++y) { raw.push_back(0); raw.insert(raw.end(), rgb.begin() + (size_t)y * w * 3, rgb.begin() + (size_t)(y + 1) * w * 3); }
    std::vector<uint8_t> z = { 0x78, 0x01 };
    uint32_t a = 1, b = 0;
    for (size_t at = 0; at < raw.size();)
    {
        size_t n = std::min<size_t>(65535, raw.size() - at); bool last = at + n == raw.size();
        z.push_back(last ? 1 : 0); z.push_back(n & 0xff); z.push_back((uint8_t)(n >> 8)); z.push_back(~n & 0xff); z.push_back((uint8_t)((~n >> 8) & 0xff));
        z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
        for (size_t i = 0; i < n; ++i) { a = (a + raw[at + i]) % 65521; b = (b + a) % 65521; }
        at += n;
    }
    uint32_t adler = (b << 16) | a; for (int i = 3; i >= 0; --i) z.push_back((uint8_t)(adler >> (i * 8)));
    FILE* f = fopen(path.c_str(), "wb"); if (!f) { Say("cannot write %s", path.c_str()); return; }
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        uint8_t len[4] = { (uint8_t)(data.size() >> 24), (uint8_t)(data.size() >> 16), (uint8_t)(data.size() >> 8), (uint8_t)data.size() };
        fwrite(len, 1, 4, f); std::vector<uint8_t> body(type, type + 4); body.insert(body.end(), data.begin(), data.end());
        fwrite(body.data(), 1, body.size(), f); uint32_t c = Crc(body.data(), body.size());
        uint8_t cb[4] = { (uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c }; fwrite(cb, 1, 4, f);
    };
    const uint8_t magic[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 }; fwrite(magic, 1, 8, f);
    std::vector<uint8_t> head = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 2, 0, 0, 0 };
    chunk("IHDR", head); chunk("IDAT", z); chunk("IEND", {});
    fclose(f);
}
