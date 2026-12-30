// See rt_reflect.h. Shader headers (kRtRefl...Cs arrays) come from the build scripts (dxc, cs_6_5) in rhi\out\rt\.
#include "rt_reflect.h"
#include <d3dcompiler.h>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include "rt_refl_trace_cs.h"
#include "rt_refl_trace_lean_cs.h"
#include "rt_refl_temporal_cs.h"
#include "rt_refl_atrous_cs.h"
#include "rt_refl_resolve_cs.h"
#include "rt_refl_water_cs.h"

using Microsoft::WRL::ComPtr;
namespace rtp {

namespace {
struct ReflCb {                    // rt_reflect.hlsl: ReflCb
    float worldToClip[16];
    float texSize[2], scale[2];
    float jitter[2], prevJitter[2];
    UINT  ratio, flags, debug, historyMax;
    float glossMin, glossFade, strengthMin, alphaCap;
    float rayLength, clampLuma, hitAmbient, blurPixels;
    float clampK, sigma, pixelAngle, virtualAlpha;
    float lobeBlur, skyMips, farScreen, envGain;
    float maxDist, maxDistFade, groundZ, shadedKeep;
    UINT  waterCount; float waterReach, waterGain, waterMaxDist;
    float waterMin[3], waterCap;
    float waterMax[3]; UINT sparse;
    float limit; UINT rareHistory; float rareBlur, pad3;
};
static_assert(sizeof(ReflCb) == 256, "ReflCb must match rt_reflect.hlsl");
enum { P_TRACE, P_TEMPORAL, P_ATROUS, P_RESOLVE, P_WATER, P_TRACE_LEAN, P_COUNT };
enum : UINT { REFL_REUSE = 1, REFL_SKYCUBE = 2, REFL_ENVONLY = 4, REFL_NOVIRTUAL = 8, REFL_W_VANILLA = 16, REFL_W_GGX = 32, REFL_ENVMAP = 64, REFL_MISSKEEP = 128, REFL_PICK = 256, REFL_W_ENVSCALE = 512, REFL_SOFTGATE = 4096, REFL_STEADY = 8192, REFL_METAL = 16384, REFL_RAWOUT = 32768, REFL_WATER = 1024, REFL_NOGROUND = 2048 };
enum { kCbSlots = 64, kCbHalf = 768, kCbSize = 2 * kCbHalf };   // a slot: RtCb, then ReflCb (768 as rt_passes.cpp's slot: rtp::Constants is 576 bytes since the merge with w3-rtscale and w3-lights)
static_assert(sizeof(Constants) <= kCbHalf, "the constants no longer fit their half of a slot");
const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

bool Invert4(const float* m, double* out)
{
    double a[4][8];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 8; ++c) a[r][c] = c < 4 ? (double)m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int i = 0; i < 4; ++i) {
        int p = i; for (int r = i + 1; r < 4; ++r) if (std::fabs(a[r][i]) > std::fabs(a[p][i])) p = r;
        if (std::fabs(a[p][i]) < 1e-30) return false;
        for (int c = 0; c < 8; ++c) std::swap(a[i][c], a[p][c]);
        const double d = a[i][i]; for (int c = 0; c < 8; ++c) a[i][c] /= d;
        for (int r = 0; r < 4; ++r) if (r != i) { const double f = a[r][i]; for (int c = 0; c < 8; ++c) a[r][c] -= f * a[i][c]; }
    }
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) out[r * 4 + c] = a[r][c + 4];
    return true;
}
DXGI_FORMAT ReadFormat(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return f;
    }
}
}

bool Reflections::MakeTex(Tex& t, UINT w, UINT h, DXGI_FORMAT f)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f;
    d.SampleDesc.Count = 1; d.Flags = f == DXGI_FORMAT_R8_UNORM ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    t.state = f == DXGI_FORMAT_R8_UNORM ? D3D12_RESOURCE_STATE_COPY_DEST : kRead;
    bytes_ += (UINT64)w * h * (f == DXGI_FORMAT_R8_UNORM ? 1 : f == DXGI_FORMAT_R16_FLOAT ? 2 : f == DXGI_FORMAT_R16G16_FLOAT ? 4 : 8);
    return SUCCEEDED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, t.state, nullptr, IID_PPV_ARGS(&t.r)));
}
void Reflections::Use(ID3D12GraphicsCommandList4* list, Tex& t, D3D12_RESOURCE_STATES s)
{
    if (t.state == s) return;
    D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = t.r.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; b.Transition.StateBefore = t.state; b.Transition.StateAfter = s;
    list->ResourceBarrier(1, &b); t.state = s;
}

bool Reflections::Init(ID3D12Device5* device, UINT width, UINT height, UINT maxMaterialTextures)
{
    device_ = device; w_ = width; h_ = height; maxTex_ = maxMaterialTextures; bytes_ = 0;
    ratioMade_ = settings.ratio == 1 ? 1u : settings.ratio == 4 ? 4u : 2u; const UINT tw = (width + ratioMade_ - 1) / ratioMade_, th = (height + ratioMade_ - 1) / ratioMade_;
    inc_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    root_.Reset(); heap_.Reset(); cb_.Reset(); dummy_.Reset(); blueUpload_.Reset(); waterBuf_.Reset(); waterAt_ = nullptr; waterMade_ = waterBound_ = false; waterNow_ = 0; cbAt_ = nullptr; blueSent_ = false; reset_ = true; pass_ = cur_ = 0;
    for (auto& p : pso_) p.Reset();
    for (Tex* t : { &blue_, &raw_, &geo_[0], &geo_[1], &hist_[0], &hist_[1], &mom_[0], &mom_[1], &filt_[0], &filt_[1], &result_, &hit_, &wraw_, &wgeo_, &rare_, &rareHist_[0], &rareHist_[1], &rareMom_[0], &rareMom_[1], &rareFilt_[0], &rareFilt_[1] }) t->r.Reset();
    rawMade_ = settings.rawOut;

    // the layout rt_common.hlsli declares (as rtp::Passes'), and this pass's own: constants b3, textures t20..t23
    D3D12_DESCRIPTOR_RANGE pass[3] = {}, mat = {};
    pass[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; pass[0].NumDescriptors = 10; pass[0].BaseShaderRegister = 4; pass[0].OffsetInDescriptorsFromTableStart = 0;
    pass[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; pass[1].NumDescriptors = 6; pass[1].BaseShaderRegister = 20; pass[1].OffsetInDescriptorsFromTableStart = 10;
    pass[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; pass[2].NumDescriptors = kUavs; pass[2].BaseShaderRegister = 0; pass[2].OffsetInDescriptorsFromTableStart = kSrvs;
    mat.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; mat.NumDescriptors = maxTex_; mat.BaseShaderRegister = 0; mat.RegisterSpace = 1;
    D3D12_ROOT_PARAMETER p[12] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[1].Constants.ShaderRegister = 1; p[1].Constants.Num32BitValues = 4;
    for (int i = 0; i < 4; ++i) { p[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[2 + i].Descriptor.ShaderRegister = i; }
    p[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[6].DescriptorTable.NumDescriptorRanges = 3; p[6].DescriptorTable.pDescriptorRanges = pass;
    p[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[7].DescriptorTable.NumDescriptorRanges = 1; p[7].DescriptorTable.pDescriptorRanges = &mat;
    p[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[8].Descriptor.ShaderRegister = 14;
    p[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[9].Descriptor.ShaderRegister = 3;
    p[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[10].Descriptor.ShaderRegister = 26;   // t_waterTris
    p[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[11].Descriptor.ShaderRegister = 9;      // u9 the walls close to the lamps (Frame::lampNear)
    D3D12_STATIC_SAMPLER_DESC s = {}; s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; s.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rd = {}; rd.NumParameters = 12; rd.pParameters = p; rd.NumStaticSamplers = 1; rd.pStaticSamplers = &s;
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) { error_ = "root signature"; return false; }

    static const struct { const unsigned char* code; size_t size; } shaders[P_COUNT] = {
        { kRtReflTraceCs, sizeof kRtReflTraceCs }, { kRtReflTemporalCs, sizeof kRtReflTemporalCs }, { kRtReflAtrousCs, sizeof kRtReflAtrousCs }, { kRtReflResolveCs, sizeof kRtReflResolveCs }, { kRtReflWaterCs, sizeof kRtReflWaterCs }, { kRtReflTraceLeanCs, sizeof kRtReflTraceLeanCs } };
    static_assert(P_COUNT == sizeof pso_ / sizeof pso_[0], "rt_reflect.h: pso_");
    for (int i = 0; i < P_COUNT; ++i) {
        if (i == P_WATER && !settings.water) continue;
        D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = root_.Get(); d.CS.pShaderBytecode = shaders[i].code; d.CS.BytecodeLength = shaders[i].size;
        if (FAILED(device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso_[i])))) { error_ = "pipeline state"; return false; }
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = kFrameSets * kPasses * kSlots + maxTex_; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) { error_ = "descriptor heap"; return false; }
    for (UINT i = 0; i < maxTex_; ++i) SetMaterialTexture(i, nullptr);

    D3D12_HEAP_PROPERTIES up = {}; up.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd = {}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = kCbSlots * kCbSize; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&cb_))) ||
        FAILED(cb_->Map(0, nullptr, reinterpret_cast<void**>(&cbAt_)))) { error_ = "constant buffer"; return false; }
    bd.Width = 64 * 256; void* at = nullptr;
    if (FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&blueUpload_))) ||
        FAILED(blueUpload_->Map(0, nullptr, &at))) { error_ = "upload buffer"; return false; }
    { static unsigned char noise[4096]; static bool made = false; if (!made) { MakeBlueNoise(noise); made = true; }
      memset(at, 0, 64 * 256); for (int y = 0; y < 64; ++y) memcpy((unsigned char*)at + y * 256, noise + y * 64, 64); }
    bd.Width = 4096;
    if (FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&dummy_)))) { error_ = "dummy buffer"; return false; }
    { void* z = nullptr; if (SUCCEEDED(dummy_->Map(0, nullptr, &z))) { memset(z, 0, 4096); dummy_->Unmap(0, nullptr); } }

    // the moments: two numbers as they always were, or four (settings.wideMoments: the cheap profile keeps the share of rays that met something in the fourth)
    const DXGI_FORMAT F = DXGI_FORMAT_R16G16B16A16_FLOAT, M = settings.wideMoments || settings.missKeep ? F : DXGI_FORMAT_R16G16_FLOAT;
    bool ok = MakeTex(blue_, 64, 64, DXGI_FORMAT_R8_UNORM) && MakeTex(raw_, tw, th, F) && MakeTex(result_, w_, h_, F);
    if (rawMade_) ok = ok && MakeTex(geo_[0], tw, th, F) && MakeTex(hit_, w_, h_, DXGI_FORMAT_R16_FLOAT);   // (one geometry texture: nothing looks back)
    else for (int i = 0; i < 2 && ok; ++i) ok = MakeTex(geo_[i], tw, th, F) && MakeTex(hist_[i], tw, th, F) && MakeTex(mom_[i], tw, th, M) && MakeTex(filt_[i], tw, th, F);
    if (!ok) { error_ = "textures"; return false; }
    if (settings.water) {   // the water pass's two textures on the traced grid, and its triangles: one stretch of the buffer a frame in flight
        bd.Width = (UINT64)kFrameSets * kWaterTriangles * 36;
        if (!MakeTex(wraw_, tw, th, F) || !MakeTex(wgeo_, tw, th, F) ||
            FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&waterBuf_))) ||
            FAILED(waterBuf_->Map(0, nullptr, reinterpret_cast<void**>(&waterAt_)))) { error_ = "water textures"; return false; }
        waterMade_ = true;
    }
    return true;
}

void Reflections::SetMaterialTexture(UINT index, ID3D12Resource* texture, DXGI_FORMAT format)
{
    if (index >= maxTex_ || !heap_) return;
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap_->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)(kFrameSets * kPasses * kSlots + index) * inc_;
    D3D12_SHADER_RESOURCE_VIEW_DESC v = {}; v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; v.Texture2D.MipLevels = (UINT)-1;
    v.Format = texture ? (format ? format : texture->GetDesc().Format) : DXGI_FORMAT_R8G8B8A8_UNORM;
    device_->CreateShaderResourceView(texture, &v, h);
}

// The heap, the root signature and everything that stays the same for the frame's dispatches.
void Reflections::Bind(ID3D12GraphicsCommandList4* list)
{
    ID3D12DescriptorHeap* heaps[] = { heap_.Get() }; list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    const D3D12_GPU_VIRTUAL_ADDRESS cb = cb_->GetGPUVirtualAddress() + (UINT64)cbSlot_ * kCbSize, none = dummy_->GetGPUVirtualAddress(); const Frame& f = frame_.scene;
    list->SetComputeRootConstantBufferView(0, cb); list->SetComputeRootConstantBufferView(9, cb + kCbHalf);
    list->SetComputeRootShaderResourceView(2, f.tlas);
    list->SetComputeRootShaderResourceView(3, f.instances ? f.instances : none);
    list->SetComputeRootShaderResourceView(4, f.triAttr ? f.triAttr : none);
    list->SetComputeRootShaderResourceView(5, f.lights ? f.lights : none);
    list->SetComputeRootShaderResourceView(8, f.lightGrid ? f.lightGrid : none);
    if (f.lampNear) list->SetComputeRootUnorderedAccessView(11, f.lampNear);
    list->SetComputeRootShaderResourceView(10, waterNow_ ? waterBuf_->GetGPUVirtualAddress() + (UINT64)(cur_ % kFrameSets) * kWaterTriangles * 36 : none);
    D3D12_GPU_DESCRIPTOR_HANDLE mat = heap_->GetGPUDescriptorHandleForHeapStart(); mat.ptr += (UINT64)kFrameSets * kPasses * kSlots * inc_;
    list->SetComputeRootDescriptorTable(7, mat);
}

// own[0..5] are t8..t13; t4 the blue noise, t5..t7 and t20..t23 the caller's textures.
void Reflections::Dispatch(ID3D12GraphicsCommandList4* list, int pipeline, const char* name, UINT w, UINT h, Tex* const own[6], Tex* const uav[3], UINT a, UINT b)
{
    const Frame& f = frame_.scene;
    ID3D12Resource* srv[kSrvs] = { blue_.r.Get(), f.depth, f.normal, f.motion, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, frame_.material, frame_.prevColor, frame_.skyCube, frame_.envmap,
                                   waterBound_ ? wgeo_.r.Get() : settings.metal ? frame_.albedo : nullptr, waterBound_ ? wraw_.r.Get() : nullptr };   // (bound for the resolve alone: the water pass writes them)
    ID3D12Resource* out[kUavs] = {};
    for (int i = 0; i < 6; ++i) if (own[i]) { Use(list, *own[i], kRead); srv[4 + i] = own[i]->r.Get(); }
    for (int i = 0; i < kUavs; ++i) if (uav[i]) { Use(list, *uav[i], kWrite); out[i] = uav[i]->r.Get(); }
    Tables(list, srv, out);
    const UINT k[4] = { a, b, 0, reset_ ? 1u : 0u };
    list->SetPipelineState(pso_[pipeline].Get());
    list->SetComputeRoot32BitConstants(1, 4, k, 0);
    list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    if (mark) mark(list, name);
}
// Writes one dispatch's descriptor table (null where there is no texture) and binds it.
void Reflections::Tables(ID3D12GraphicsCommandList4* list, ID3D12Resource* const srv[kSrvs], ID3D12Resource* const out[kUavs])
{
    const UINT set = (cur_ % kFrameSets) * kPasses + (pass_++ % kPasses);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += (SIZE_T)set * kSlots * inc_;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart(); gpu.ptr += (UINT64)set * kSlots * inc_;
    for (int i = 0; i < kSrvs; ++i) {
        D3D12_SHADER_RESOURCE_VIEW_DESC v = {}; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Format = srv[i] ? ReadFormat(srv[i]->GetDesc().Format) : DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (i == 12) { v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE; v.TextureCube.MipLevels = (UINT)-1; }   // t22: the sky
        else { v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1; }
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)i * inc_; device_->CreateShaderResourceView(srv[i], &v, at);
    }
    for (int i = 0; i < kUavs; ++i) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v = {}; v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; v.Format = out[i] ? out[i]->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)(kSrvs + i) * inc_; device_->CreateUnorderedAccessView(out[i], nullptr, &v, at);
    }
    list->SetComputeRootDescriptorTable(6, gpu);
}
void Reflections::Custom(ID3D12GraphicsCommandList4* list, const ReflectFrame& frame, ID3D12PipelineState* pso, const char* name, UINT w, UINT h, ID3D12Resource* const srvIn[6], ID3D12Resource* const uav[3], UINT a, UINT b, bool gameTextures)
{
    Prepare(list, frame);
    const Frame& f = frame_.scene;
    ID3D12Resource* srv[kSrvs] = { blue_.r.Get(), gameTextures ? f.depth : nullptr, gameTextures ? f.normal : nullptr, gameTextures ? f.motion : nullptr, srvIn[0], srvIn[1], srvIn[2], srvIn[3], srvIn[4], srvIn[5],
                                   gameTextures ? frame_.material : nullptr, gameTextures ? frame_.prevColor : nullptr, frame_.skyCube, gameTextures ? frame_.envmap : nullptr };
    Tables(list, srv, uav);
    const UINT k[4] = { a, b, 0, 0 };
    list->SetPipelineState(pso); list->SetComputeRoot32BitConstants(1, 4, k, 0);
    list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    if (mark) mark(list, name);
}

// The frame's constants into a fresh slot, the heap and root signature onto the list.
void Reflections::Prepare(ID3D12GraphicsCommandList4* list, const ReflectFrame& frame)
{
    frame_ = frame;
    const UINT ratio = ratioMade_;
    float scale[2]; for (int i = 0; i < 2; ++i) scale[i] = frame.scale[i] > 0 && frame.scale[i] <= 1 ? frame.scale[i] : 1.0f;
    const UINT rw = (std::max)(1u, (UINT)std::floor(w_ * scale[0])), rh = (std::max)(1u, (UINT)std::floor(h_ * scale[1])); rw_ = rw; rh_ = rh;
    tw_ = (rw + ratio - 1) / ratio; th_ = (rh + ratio - 1) / ratio;
    if (scale[0] != lastScale_[0] || scale[1] != lastScale_[1]) reset_ = true;   // last frame's pictures are of another size
    lastScale_[0] = scale[0]; lastScale_[1] = scale[1];
    Constants& c = frame_.scene.c;
    if (!frame_.scene.lights || !frame_.scene.lightGrid) { if (!frame_.scene.lights) c.lightCount = 0; c.gridDim[0] = c.gridDim[1] = c.gridDim[2] = 0; }
    c.pathGo = 0;   // (every reflected path makes its second bounce: rt_path.hlsli)
    if (!frame_.scene.lampNear) c.flags &= ~(FLAG_LAMPWALLS | FLAG_LAMPWALLS_GI);
    c.flags &= ~(FLAG_FEEDBACK | FLAG_LIT);   // (the indirect-light pass's; nothing here reads them)

    ReflCb r = {};
    double inv[16];
    if (Invert4(c.clipToWorld, inv)) for (int i = 0; i < 16; ++i) r.worldToClip[i] = (float)inv[i]; else frame_.prevColor = nullptr;
    r.texSize[0] = (float)w_; r.texSize[1] = (float)h_; r.scale[0] = scale[0]; r.scale[1] = scale[1];
    r.jitter[0] = frame.jitter[0] * 0.5f; r.jitter[1] = -frame.jitter[1] * 0.5f; r.prevJitter[0] = frame.prevJitter[0] * 0.5f; r.prevJitter[1] = -frame.prevJitter[1] * 0.5f;   // rt_gbuf.hlsli: GbufJitterUv
    const ReflectSettings& s = settings;
    r.ratio = ratio; r.debug = s.debug; r.historyMax = (std::max)(1u, s.history);
    r.flags = (s.reuse && frame_.prevColor ? REFL_REUSE : 0) | (frame_.skyCube ? REFL_SKYCUBE : 0) | (s.envOnly && frame_.envmap ? REFL_ENVONLY : 0) | (s.virtualAlpha <= 0 ? REFL_NOVIRTUAL : 0) |
              (s.weight == 1 ? REFL_W_VANILLA : s.weight == 2 ? REFL_W_GGX : 0) | (frame_.envmap ? REFL_ENVMAP : 0) |
              (s.missKeep ? REFL_MISSKEEP : 0) | (s.pick && ratio > 1 ? REFL_PICK : 0) | (s.envScaleWeight && frame_.envmap ? REFL_W_ENVSCALE : 0);
    r.maxDist = s.maxDist > 0 ? s.maxDist : 0; r.maxDistFade = s.maxDistFade;
    if (!s.ground) { r.flags |= REFL_NOGROUND; r.groundZ = s.groundZ; }
    if (s.softGate) r.flags |= REFL_SOFTGATE;
    if (s.steady) r.flags |= REFL_STEADY;
    if (rawMade_) r.flags |= REFL_RAWOUT;
    r.sparse = rawMade_ && ratio == 1 && !s.debug && s.weight && (s.sparse == 2 || s.sparse == 4) ? s.sparse : 1u; sparse_ = r.sparse; r.limit = rawMade_ && s.limit > 0 ? s.limit : 0;
    if (s.metal && frame_.albedo) r.flags |= REFL_METAL;
    r.shadedKeep = (std::min)(1.0f, (std::max)(0.0f, s.shadedKeep));
    // water: this frame's triangles into this frame's stretch of the buffer, and the box around them (a flat sheet has no height: a unit added)
    waterNow_ = waterMade_ && frame.water && !s.metal ? (std::min)(frame.waterTriangles, (UINT)kWaterTriangles) : 0;
    if (waterNow_) {
        float* at = waterAt_ + (size_t)(cur_ % kFrameSets) * kWaterTriangles * 9; memcpy(at, frame.water, (size_t)waterNow_ * 36);
        for (int k = 0; k < 3; ++k) { r.waterMin[k] = 1e30f; r.waterMax[k] = -1e30f; }
        for (UINT i = 0; i < waterNow_ * 3; ++i) for (int k = 0; k < 3; ++k) { const float x = frame.water[i * 3 + k]; r.waterMin[k] = (std::min)(r.waterMin[k], x - 1.0f); r.waterMax[k] = (std::max)(r.waterMax[k], x + 1.0f); }
        r.flags |= REFL_WATER; r.waterCount = waterNow_; r.waterReach = s.waterReach; r.waterGain = s.waterGain; r.waterCap = s.waterCap; r.waterMaxDist = (std::max)(1.0f, s.waterMaxDist);
    }
    frame_.water = nullptr;
    r.envGain = s.envGain;
    r.glossMin = s.glossMin; r.glossFade = s.glossFade; r.strengthMin = s.strengthMin; r.alphaCap = (std::max)(0.001f, s.alphaCap);
    r.rayLength = s.rayLength; r.clampLuma = s.clampLuma; r.hitAmbient = s.hitAmbient; r.blurPixels = s.blurPixels;
    r.rareHistory = (std::max)(1u, s.rareHistory); r.rareBlur = s.rareBlur;
    r.clampK = s.clampK; r.sigma = s.sigma; r.virtualAlpha = s.virtualAlpha; r.lobeBlur = s.lobeBlur; r.farScreen = s.farScreen;
    if (frame_.skyCube) r.skyMips = (float)(frame_.skyCube->GetDesc().MipLevels - 1);
    {   // the angle between two neighbouring traced pixels at the picture's centre
        auto dir = [&](float ny, float out[3]) { const float* m = c.clipToWorld; float v[4]; for (int i = 0; i < 4; ++i) v[i] = m[i * 4 + 1] * ny + m[i * 4 + 2] + m[i * 4 + 3];
            float l = 0; for (int i = 0; i < 3; ++i) { out[i] = v[i] / v[3] - c.cameraPos[i]; l += out[i] * out[i]; } l = std::sqrt(l); for (int i = 0; i < 3; ++i) out[i] /= l > 0 ? l : 1; };
        float a[3], b[3]; dir(0, a); dir(2.0f * ratio / rh, b);
        const float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; r.pixelAngle = std::acos((std::min)(1.0f, (std::max)(-1.0f, d)));
        if (!(r.pixelAngle > 1e-6f)) r.pixelAngle = 1e-3f;
    }
    cbSlot_ = (cbSlot_ + 1) % kCbSlots; unsigned char* slot = cbAt_ + (size_t)cbSlot_ * kCbSize;
    memcpy(slot, &c, sizeof c); memcpy(slot + kCbHalf, &r, sizeof r);

    if (!blueSent_) {
        blueSent_ = true;
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {}; dst.pResource = blue_.r.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.pResource = blueUpload_.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8_UNORM; src.PlacedFootprint.Footprint.Width = 64; src.PlacedFootprint.Footprint.Height = 64; src.PlacedFootprint.Footprint.Depth = 1; src.PlacedFootprint.Footprint.RowPitch = 256;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Use(list, blue_, kRead);
    }
    Bind(list);
}

void Reflections::Run(ID3D12GraphicsCommandList4* list, const ReflectFrame& frame)
{
    Prepare(list, frame);
    const UINT ratio = ratioMade_, rw = rw_, rh = rh_;
    // Settings::rare (rt_reflect.hlsl, "rare light"): textures of its own, made when first needed. Under rawOut it is all that looks back at
    // last frame, so the second geometry texture is made with them. Not with sparse: a pixel then counts for its block, and is not itself rare.
    bool rare = settings.rare && !external && sparse_ <= 1 && (!settings.denoise || !settings.missKeep);
    if (rare) {
        const UINT w = (UINT)raw_.r->GetDesc().Width, h = raw_.r->GetDesc().Height; const DXGI_FORMAT F = DXGI_FORMAT_R16G16B16A16_FLOAT;
        rare = (rare_.r || MakeTex(rare_, w, h, F)) && (geo_[1].r || MakeTex(geo_[1], w, h, F));
        for (int i = 0; i < 2 && rare; ++i) rare = (rareHist_[i].r || MakeTex(rareHist_[i], w, h, F)) && (rareMom_[i].r || MakeTex(rareMom_[i], w, h, DXGI_FORMAT_R16G16_FLOAT)) && (rareFilt_[i].r || MakeTex(rareFilt_[i], w, h, F));
    }
    if ((int)rare != rareMode_) { reset_ = true; rareMode_ = rare; }   // (just switched on: what the textures hold is old)
    const UINT cu = rawMade_ && !rare ? 0u : cur_ & 1, pr = cu ^ 1; geoAt_ = cu;
    { Tex* srv[6] = {}; Tex* uav[3] = { &raw_, &geo_[cu], nullptr }; const UINT bx = sparse_ > 1 ? 2 : 1, by = sparse_ > 2 ? 2 : 1; Dispatch(list, settings.lean && Lean(frame_.scene.c) ? P_TRACE_LEAN : P_TRACE, "reflect trace", (tw_ + bx - 1) / bx, (th_ + by - 1) / by, srv, uav, 0); }   // (sparse: a thread a block)
    if (waterNow_) { Tex* srv[6] = {}; Tex* uav[3] = { &wraw_, &wgeo_, nullptr }; Dispatch(list, P_WATER, "reflect water", tw_, th_, srv, uav, 0); }
    Tex* smooth = nullptr;
    if (rare) {
        { Tex* srv[6] = { &geo_[cu], nullptr, &raw_, nullptr, nullptr, nullptr }; Tex* uav[3] = { &rare_, nullptr, nullptr }; Dispatch(list, P_ATROUS, "reflect rare split", tw_, th_, srv, uav, 0, 1); }
        { Tex* srv[6] = { &geo_[cu], &geo_[pr], &raw_, &rareHist_[pr], &rareMom_[pr], &rare_ }; Tex* uav[3] = { &rareHist_[cu], &rareMom_[cu], &rareFilt_[0] };
          Dispatch(list, P_TEMPORAL, "reflect rare temporal", tw_, th_, srv, uav, 0, 2); }
        const UINT n = (std::min)(settings.rareAtrous, 6u);
        for (UINT i = 0; i < n; ++i) { Tex* srv[6] = { &geo_[cu], nullptr, &rareFilt_[i & 1], &raw_, nullptr, nullptr }; Tex* uav[3] = { &rareFilt_[(i & 1) ^ 1], nullptr, nullptr };
            Dispatch(list, P_ATROUS, "reflect rare filter", tw_, th_, srv, uav, 1u << i, 2); }
        smooth = &rareFilt_[n & 1];
    }
    Tex* out = rare ? &rare_ : &raw_; bool own = settings.denoise && !rawMade_;
    if (own && external) {
        Use(list, raw_, kRead); Use(list, geo_[cu], kRead); Use(list, filt_[0], kWrite);
        const ReflectSignal sig = { raw_.r.Get(), geo_[cu].r.Get(), filt_[0].r.Get(), ratio, tw_, th_ };
        if (external(list, sig)) { own = false; out = &filt_[0]; }
        Bind(list);
    }
    if (own) {
        { Tex* srv[6] = { &geo_[cu], &geo_[pr], &raw_, &hist_[pr], &mom_[pr], rare ? &rare_ : nullptr }; Tex* uav[3] = { &hist_[cu], &mom_[cu], &filt_[0] };
          Dispatch(list, P_TEMPORAL, "reflect temporal", tw_, th_, srv, uav, 0, rare ? 4 : 0); }
        const UINT n = (std::min)(settings.atrous, 5u);
        for (UINT i = 0; i < n; ++i) {
            static const char* const names[5] = { "reflect atrous 0", "reflect atrous 1", "reflect atrous 2", "reflect atrous 3", "reflect atrous 4" };
            Tex* srv[6] = { &geo_[cu], nullptr, &filt_[i & 1], &raw_, nullptr, nullptr }; Tex* uav[3] = { &filt_[(i & 1) ^ 1], nullptr, nullptr };
            Dispatch(list, P_ATROUS, names[i], tw_, th_, srv, uav, 1u << i);
        }
        out = &filt_[n & 1];
    }
    if (waterNow_) { Use(list, wraw_, kRead); Use(list, wgeo_, kRead); waterBound_ = true; }
    { Tex* srv[6] = { &geo_[cu], nullptr, out, &raw_, rare ? smooth : own ? &hist_[cu] : nullptr, rare ? &rareMom_[cu] : own ? &mom_[cu] : nullptr }; Tex* uav[3] = { &result_, rawMade_ ? &hit_ : nullptr, nullptr };
      Dispatch(list, P_RESOLVE, "reflect resolve", rw, rh, srv, uav, rare ? 2u : own ? 1u : 0u); }   // (1: t_d holds this frame's moments; 2: t_c the rare light, t_d its moments)
    waterBound_ = false;
    Use(list, result_, kRead); Use(list, raw_, kRead); Use(list, geo_[cu], kRead); if (rawMade_) Use(list, hit_, kRead); else Use(list, hist_[cu], kRead);
    ++cur_; reset_ = !own && !rare;   // (without this file's accumulation there is no history to continue from)
}

}
