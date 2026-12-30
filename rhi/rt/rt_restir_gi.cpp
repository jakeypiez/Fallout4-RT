// See rt_restir_gi.h. Shader headers (k...Cs arrays) come from rhi\build.ps1 / rhi\rt\test\build.ps1 in rhi\out\rt\.
#include "rt_restir_gi.h"
#include <cstring>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include "rt_restir_prep_cs.h"
#include "rt_restir_sample_cs.h"
#include "rt_restir_spatial_cs.h"
#include "rt_restir_upsample_cs.h"
#include "rt_temporal_cs.h"
#include "rt_atrous_cs.h"

using Microsoft::WRL::ComPtr;
namespace rtp {

namespace {
struct RestirCb {                  // rt_restir_gi.hlsl: RestirCb
    float rectSize[2], rectScale[2];
    float jitter[2], jitterPrev[2];
    float motionScale[2]; UINT traceSize[2];
    UINT ratio, flags, frame, maxHistory;
    UINT spatialCount; float spatialRadius; UINT rate, validateEvery;
    float normalMin, jacobianMax, validateTol; UINT debug;
};
static_assert(sizeof(RestirCb) == 96, "RestirCb must match rt_restir_gi.hlsl");
enum : UINT { RG_TEMPORAL = 1, RG_SPATIAL = 2, RG_VALIDATE = 4, RG_VISIBILITY = 8, RG_RESET = 16, RG_NO_JACOBIAN = 32, RG_NO_ZFIX = 64, RG_FALLBACK = 128, RG_MOTION_TEX_UV = 256 };
enum { P_PREP, P_SAMPLE, P_SPATIAL, P_UPSAMPLE, P_TEMPORAL, P_ATROUS, P_COUNT };
// one dispatch's descriptors: t4..t13 (blue noise, depth, normal, motion, t_geo, t_geoPrev, t_a..t_d), u0..u3, t15..t17
enum { kSrvs = 10, kUavs = 4, kRes = 3, kSlots = kSrvs + kUavs + kRes, kPasses = 16, kFrameSets = 4, kCbSlots = 96, kCbSize = 768 };
static_assert(sizeof(Constants) <= kCbSize && sizeof(RestirCb) <= kCbSize, "a constant slot holds rtp::Constants (576 bytes since the merge with w3-rtscale and w3-lights; the slot was 512)");
const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
DXGI_FORMAT ReadFormat(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    default: return f;
    }
}
UINT BytesOf(DXGI_FORMAT f) { return f == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16 : f == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : f == DXGI_FORMAT_R32G32_UINT ? 8 : f == DXGI_FORMAT_R8_UNORM ? 1 : 4; }
}

bool RestirGi::MakeTex(Tex& t, UINT w, UINT h, DXGI_FORMAT f)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f;
    d.SampleDesc.Count = 1; d.Flags = f == DXGI_FORMAT_R8_UNORM ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    t.state = f == DXGI_FORMAT_R8_UNORM ? D3D12_RESOURCE_STATE_COPY_DEST : kRead; bytes_ += (UINT64)w * h * BytesOf(f);
    return SUCCEEDED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, t.state, nullptr, IID_PPV_ARGS(&t.r)));
}
void RestirGi::Use(ID3D12GraphicsCommandList4* list, Tex& t, D3D12_RESOURCE_STATES s)
{
    if (t.state == s) return;
    D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = t.r.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; b.Transition.StateBefore = t.state; b.Transition.StateAfter = s;
    list->ResourceBarrier(1, &b); t.state = s;
}

bool RestirGi::Init(ID3D12Device5* device, UINT width, UINT height, UINT maxMaterialTextures, UINT ratio)
{
    device_ = device; w_ = width; h_ = height; ratio_ = ratio < 1 ? 1 : ratio > 4 ? 4 : ratio; mw_ = (width + ratio_ - 1) / ratio_; mh_ = (height + ratio_ - 1) / ratio_; maxTex_ = maxMaterialTextures;
    inc_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV); bytes_ = 0;
    root_.Reset(); heap_.Reset(); cb_.Reset(); dummy_.Reset(); blueUpload_.Reset(); for (auto& p : pso_) p.Reset();
    reset_ = true; blueSent_ = false; havePrev_ = false; cur_ = 0; pass_ = 0; result_ = half_ = nullptr;

    // rt_common.hlsli's registers (as rtp::Passes' root signature), with a fourth writable texture, the reservoir
    // textures at t15..t17 and this pass's own constants at b2
    D3D12_DESCRIPTOR_RANGE pass[3] = {}, mat = {};
    pass[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; pass[0].NumDescriptors = kSrvs; pass[0].BaseShaderRegister = 4; pass[0].OffsetInDescriptorsFromTableStart = 0;
    pass[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; pass[1].NumDescriptors = kUavs; pass[1].BaseShaderRegister = 0; pass[1].OffsetInDescriptorsFromTableStart = kSrvs;
    pass[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; pass[2].NumDescriptors = kRes; pass[2].BaseShaderRegister = 15; pass[2].OffsetInDescriptorsFromTableStart = kSrvs + kUavs;
    mat.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; mat.NumDescriptors = maxTex_; mat.BaseShaderRegister = 0; mat.RegisterSpace = 1;
    D3D12_ROOT_PARAMETER p[13] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[1].Constants.ShaderRegister = 1; p[1].Constants.Num32BitValues = 4;
    for (int i = 0; i < 4; ++i) { p[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[2 + i].Descriptor.ShaderRegister = i; }   // t0 scene, t1 instances, t2 triangle attributes, t3 lights
    p[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[6].DescriptorTable.NumDescriptorRanges = 3; p[6].DescriptorTable.pDescriptorRanges = pass;
    p[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[7].DescriptorTable.NumDescriptorRanges = 1; p[7].DescriptorTable.pDescriptorRanges = &mat;
    p[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[8].Descriptor.ShaderRegister = 14;   // t14 the light grid
    p[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[9].Descriptor.ShaderRegister = 2;    // b2 RestirCb
    D3D12_STATIC_SAMPLER_DESC s = {}; s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; s.MaxLOD = D3D12_FLOAT32_MAX;
    p[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[10].Descriptor.ShaderRegister = 8;   // u8 the radiance cache's table (rt_cache.hlsli; Shade() reads it under RT_FLAG_CACHE)
    p[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[11].Descriptor.ShaderRegister = 3;   // b3 its constants
    p[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[12].Descriptor.ShaderRegister = 9;   // u9 the walls close to the lamps (Frame::lampNear)
    D3D12_ROOT_SIGNATURE_DESC rd = {}; rd.NumParameters = 13; rd.pParameters = p; rd.NumStaticSamplers = 1; rd.pStaticSamplers = &s;
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) { error_ = "root signature"; return false; }

    static const struct { const unsigned char* code; size_t size; } shaders[P_COUNT] = {
        { kRtRestirPrepCs, sizeof kRtRestirPrepCs }, { kRtRestirSampleCs, sizeof kRtRestirSampleCs }, { kRtRestirSpatialCs, sizeof kRtRestirSpatialCs },
        { kRtRestirUpsampleCs, sizeof kRtRestirUpsampleCs }, { kRtTemporalCs, sizeof kRtTemporalCs }, { kRtAtrousCs, sizeof kRtAtrousCs } };
    for (int i = 0; i < P_COUNT; ++i) {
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
    { unsigned char noise[4096]; MakeBlueNoise(noise); memset(at, 0, 64 * 256); for (int y = 0; y < 64; ++y) memcpy((unsigned char*)at + y * 256, noise + y * 64, 64); }
    bd.Width = 4096;
    if (FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&dummy_)))) { error_ = "dummy buffer"; return false; }
    { void* z = nullptr; if (SUCCEEDED(dummy_->Map(0, nullptr, &z))) { memset(z, 0, 4096); dummy_->Unmap(0, nullptr); } }
    { D3D12_HEAP_PROPERTIES dp = {}; dp.Type = D3D12_HEAP_TYPE_DEFAULT; bd.Width = 65536; bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;   // never read or written: the shaders touch u8 only under RT_FLAG_CACHE
      if (FAILED(device->CreateCommittedResource(&dp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&noCache_)))) { error_ = "cache stand-in"; return false; } }

    const DXGI_FORMAT F = DXGI_FORMAT_R16G16B16A16_FLOAT, M = DXGI_FORMAT_R16G16_FLOAT;
    bool ok = MakeTex(blue_, 64, 64, DXGI_FORMAT_R8_UNORM) && MakeTex(motion_, mw_, mh_, M) && MakeTex(raw_, mw_, mh_, F) && MakeTex(prevGi_, mw_, mh_, F) && MakeTex(full_, w_, h_, F);
    for (int i = 0; i < 2 && ok; ++i)
        ok = MakeTex(geo_[i], mw_, mh_, F) && MakeTex(res0_[i], mw_, mh_, DXGI_FORMAT_R32G32B32A32_FLOAT) && MakeTex(res1_[i], mw_, mh_, F) && MakeTex(res2_[i], mw_, mh_, DXGI_FORMAT_R32G32_UINT) &&
             (i || MakeTex(filt_[0], mw_, mh_, F));   // filt_[0]: where a denoiser's result lands, another one's too. The own denoiser's history (hist_, mom_, filt_[1]) is made the first time it runs (Render)
    hist_[0].r.Reset(); hist_[1].r.Reset(); mom_[0].r.Reset(); mom_[1].r.Reset(); filt_[1].r.Reset(); ownFailed_ = false;
    if (!ok) { error_ = "textures"; return false; }
    return true;
}

void RestirGi::SetMaterialTexture(UINT index, ID3D12Resource* texture, DXGI_FORMAT format)
{
    if (index >= maxTex_ || !heap_) return;
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap_->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)(kFrameSets * kPasses * kSlots + index) * inc_;
    D3D12_SHADER_RESOURCE_VIEW_DESC v = {}; v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; v.Texture2D.MipLevels = (UINT)-1;
    v.Format = texture ? (format ? format : texture->GetDesc().Format) : DXGI_FORMAT_R8G8B8A8_UNORM;
    device_->CreateShaderResourceView(texture, &v, h);
}
ID3D12Resource* RestirGi::Reservoirs(UINT which) const
{
    const UINT c = (cur_ + 1) & 1;   // Render has moved on to the next frame's pair
    return which == 0 ? res0_[c].r.Get() : which == 1 ? res1_[c].r.Get() : which == 2 ? res2_[c].r.Get() : nullptr;
}

void RestirGi::Restore(ID3D12GraphicsCommandList4* list)
{
    ID3D12DescriptorHeap* heaps[] = { heap_.Get() }; list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetComputeRootConstantBufferView(0, cbReal_);
    list->SetComputeRootConstantBufferView(9, cbRestir_);
    D3D12_GPU_VIRTUAL_ADDRESS none = dummy_->GetGPUVirtualAddress();
    list->SetComputeRootShaderResourceView(2, frame_.tlas);
    list->SetComputeRootShaderResourceView(3, frame_.instances ? frame_.instances : none);
    list->SetComputeRootShaderResourceView(4, frame_.triAttr ? frame_.triAttr : none);
    list->SetComputeRootShaderResourceView(5, frame_.lights ? frame_.lights : none);
    list->SetComputeRootShaderResourceView(8, frame_.lightGrid ? frame_.lightGrid : none);
    const bool cache = (frame_.c.flags & FLAG_CACHE) != 0;
    list->SetComputeRootUnorderedAccessView(10, cache ? frame_.cache : noCache_->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(11, cache ? frame_.cacheCb : cbReal_);
    if (frame_.lampNear) list->SetComputeRootUnorderedAccessView(12, frame_.lampNear);
    D3D12_GPU_DESCRIPTOR_HANDLE mat = heap_->GetGPUDescriptorHandleForHeapStart(); mat.ptr += (UINT64)kFrameSets * kPasses * kSlots * inc_;
    list->SetComputeRootDescriptorTable(7, mat);
}

void RestirGi::Dispatch(ID3D12GraphicsCommandList4* list, int pipeline, const char* name, UINT w, UINT h, const Bind& b, UINT pa, UINT pb, float pc, UINT pd)
{
    // the denoiser runs on the trace grid as if it were the whole frame: its motion vectors are this class's own
    ID3D12Resource* srv[kSrvs] = { blue_.r.Get(), b.virtualFrame ? nullptr : frame_.depth, b.virtualFrame ? nullptr : frame_.normal, b.virtualFrame ? motion_.r.Get() : frame_.motion };
    ID3D12Resource* res[kRes] = {}; ID3D12Resource* uav[kUavs] = {};
    if (b.virtualFrame) Use(list, motion_, kRead);
    for (int i = 0; i < 6; ++i) if (b.srv[i]) { Use(list, *b.srv[i], kRead); srv[4 + i] = b.srv[i]->r.Get(); }
    for (int i = 0; i < kRes; ++i) if (b.res[i]) { Use(list, *b.res[i], kRead); res[i] = b.res[i]->r.Get(); }
    for (int i = 0; i < kUavs; ++i) if (b.uav[i]) { Use(list, *b.uav[i], kWrite); uav[i] = b.uav[i]->r.Get(); }
    if (b.extB) srv[4 + 3] = b.extB;   // t_b

    const UINT set = (cur_ % kFrameSets) * kPasses + (pass_++ % kPasses);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += (SIZE_T)set * kSlots * inc_;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart(); gpu.ptr += (UINT64)set * kSlots * inc_;
    auto srvAt = [&](int slot, ID3D12Resource* r, DXGI_FORMAT none) {
        D3D12_SHADER_RESOURCE_VIEW_DESC v = {}; v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; v.Texture2D.MipLevels = 1;
        v.Format = r ? ReadFormat(r->GetDesc().Format) : none;
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)slot * inc_; device_->CreateShaderResourceView(r, &v, at); };
    for (int i = 0; i < kSrvs; ++i) srvAt(i, srv[i], DXGI_FORMAT_R16G16B16A16_FLOAT);
    for (int i = 0; i < kUavs; ++i) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v = {}; v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; v.Format = uav[i] ? uav[i]->GetDesc().Format : i == 3 ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)(kSrvs + i) * inc_; device_->CreateUnorderedAccessView(uav[i], nullptr, &v, at);
    }
    for (int i = 0; i < kRes; ++i) srvAt(kSrvs + kUavs + i, res[i], i == 2 ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R16G16B16A16_FLOAT);
    list->SetComputeRootDescriptorTable(6, gpu);
    list->SetComputeRootConstantBufferView(0, b.virtualFrame ? cbVirtual_ : cbReal_);
    UINT k[4] = { pa, pb, 0, pd }; memcpy(&k[2], &pc, 4);
    list->SetPipelineState(pso_[pipeline].Get());
    list->SetComputeRoot32BitConstants(1, 4, k, 0);
    list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    if (mark) mark(list, name);
}

void RestirGi::Render(ID3D12GraphicsCommandList4* list, const Frame& frame, const RestirView& view)
{
    frame_ = frame; Constants& c = frame_.c; const RestirSettings& st = settings;
    // the rendered rectangle, the trace grid over it
    float rect[2] = { std::floor(c.size[0]), std::floor(c.size[1]) };
    if (!(rect[0] >= 1)) rect[0] = 1; if (!(rect[1] >= 1)) rect[1] = 1;
    if (rect[0] > (float)w_) rect[0] = (float)w_; if (rect[1] > (float)h_) rect[1] = (float)h_;
    c.size[0] = rect[0]; c.size[1] = rect[1]; c.invSize[0] = 1 / rect[0]; c.invSize[1] = 1 / rect[1];
    tw_ = ((UINT)rect[0] + ratio_ - 1) / ratio_; th_ = ((UINT)rect[1] + ratio_ - 1) / ratio_;
    // is this picture a continuation of the last one?
    const float forward[3] = { c.viewToWorld[2], c.viewToWorld[6], c.viewToWorld[10] };
    if (havePrev_) {
        if (rect[0] != prevRect_[0] || rect[1] != prevRect_[1]) reset_ = true;   // the render scale changed: last frame's textures are another picture
        float d2 = 0, dot = 0; for (int i = 0; i < 3; ++i) { const float d = c.cameraPos[i] - c.prevCameraPos[i]; d2 += d * d; dot += forward[i] * prevForward_[i]; }
        if (d2 > st.cutDistance * st.cutDistance || dot < st.cutCosine) reset_ = true;   // a camera cut
    } else reset_ = true;
    wasReset_ = reset_;
    if (reset_) c.flags &= ~(FLAG_FEEDBACK | FLAG_LIT);
    if (!frame_.lit) c.flags &= ~FLAG_LIT;
    if (!frame_.cache || !frame_.cacheCb) c.flags &= ~FLAG_CACHE;
    if (!frame_.lampNear) c.flags &= ~(FLAG_LAMPWALLS | FLAG_LAMPWALLS_GI);
    if (ratio_ != 2) c.flags &= ~(FLAG_FEEDBACK | FLAG_LIT);   // (Shade() reads last frame's light at half resolution)
    if (!frame_.lights || !frame_.lightGrid) { if (!frame_.lights) c.lightCount = 0; c.gridDim[0] = c.gridDim[1] = c.gridDim[2] = 0; }
    const float jitterPrev[2] = { reset_ ? view.jitter[0] : prevJitter_[0], reset_ ? view.jitter[1] : prevJitter_[1] };
    // This class works with unjittered matrices and the jitter beside them (rt_restir_gi.hlsl, GBuffer). A frame in
    // rtp::Constants' convention has the jitter in clipToWorld: the point drawn at pixel p is the one the unjittered
    // matrix has at p - jitter, a shift of clip x by -2 jx / width and of clip y by +2 jy / height. Taken out here.
    if (view.clipHasJitter) {
        const float dx = -2 * view.jitter[0] / rect[0], dy = 2 * view.jitter[1] / rect[1];
        for (int r = 0; r < 4; ++r) c.clipToWorld[r * 4 + 3] -= c.clipToWorld[r * 4] * dx + c.clipToWorld[r * 4 + 1] * dy;
    }
    // rt_denoise.hlsl (since w3-rtscale) reads the frame's jitter; the trace grid's frame below has it in its matrices
    // already, and nothing else of this class reads these two
    c.jitter[0] = c.jitter[1] = c.prevJitter[0] = c.prevJitter[1] = 0; c.flags &= ~FLAG_JITTER_EXACT;

    // constants: the frame's own; the trace grid as a frame of its own for the denoiser; this pass's
    // The second: uv of the trace grid -> uv of the rectangle is s * uv + o (trace pixel q looks at rectangle position
    // q * ratio + 0.5 - jitter), which in clip space is a scale and a shift of x and y: A. clipToWorld' = clipToWorld x A,
    // worldToPrevClip' = inverse(A of last frame) x worldToPrevClip. With these rt_denoise.hlsl's positions and
    // reprojection on the trace grid are exact, jitter included, and it needs no knowledge of either.
    Constants v = c;
    {
        const float tr[2] = { (float)tw_, (float)th_ };
        double sc[2], t[2], tp[2];
        for (int i = 0; i < 2; ++i) {
            sc[i] = (double)tr[i] * ratio_ / rect[i];
            const double o = (0.5 - 0.5 * ratio_ - view.jitter[i]) / rect[i], op = (0.5 - 0.5 * ratio_ - jitterPrev[i]) / rect[i];
            t[i] = i == 0 ? sc[i] + 2 * o - 1 : 1 - sc[i] - 2 * o; tp[i] = i == 0 ? sc[i] + 2 * op - 1 : 1 - sc[i] - 2 * op;
        }
        for (int r = 0; r < 4; ++r) {
            const float* m = c.clipToWorld + r * 4; float* o = v.clipToWorld + r * 4;
            o[0] = (float)(m[0] * sc[0]); o[1] = (float)(m[1] * sc[1]); o[2] = m[2]; o[3] = (float)(m[0] * t[0] + m[1] * t[1] + m[3]);
        }
        for (int k = 0; k < 4; ++k) {
            v.worldToPrevClip[0 * 4 + k] = (float)((c.worldToPrevClip[0 * 4 + k] - tp[0] * c.worldToPrevClip[3 * 4 + k]) / sc[0]);
            v.worldToPrevClip[1 * 4 + k] = (float)((c.worldToPrevClip[1 * 4 + k] - tp[1] * c.worldToPrevClip[3 * 4 + k]) / sc[1]);
        }
        v.size[0] = tr[0]; v.size[1] = tr[1]; v.invSize[0] = 1 / tr[0]; v.invSize[1] = 1 / tr[1];
    }
    RestirCb rc = {};
    rc.rectSize[0] = rect[0]; rc.rectSize[1] = rect[1]; rc.rectScale[0] = rect[0] / w_; rc.rectScale[1] = rect[1] / h_;
    memcpy(rc.jitter, view.jitter, sizeof rc.jitter); memcpy(rc.jitterPrev, jitterPrev, sizeof rc.jitterPrev); memcpy(rc.motionScale, view.motionScale, sizeof rc.motionScale);
    rc.traceSize[0] = tw_; rc.traceSize[1] = th_; rc.ratio = ratio_; rc.frame = frames_++;
    rc.flags = (st.temporal ? RG_TEMPORAL : 0) | (st.spatial ? RG_SPATIAL : 0) | (st.validate ? RG_VALIDATE : 0) | (st.visibility ? RG_VISIBILITY : 0) | (reset_ ? RG_RESET : 0) |
               (st.jacobian ? 0 : RG_NO_JACOBIAN) | (st.hemisphereCount ? 0 : RG_NO_ZFIX) | (st.occludedFallback ? RG_FALLBACK : 0) | (view.motionInTargetUv ? RG_MOTION_TEX_UV : 0);
    rc.maxHistory = st.maxHistory < 1 ? 1 : st.maxHistory > 250 ? 250 : st.maxHistory; rc.spatialCount = st.spatialCount > 8 ? 8 : st.spatialCount;
    rc.spatialRadius = st.spatialRadius > 0 ? st.spatialRadius : (std::max)(4.0f, 0.015f * th_);
    rc.rate = st.rate >= 4 ? 4 : st.rate >= 2 ? 2 : 1; rc.validateEvery = st.validateEvery;
    rc.normalMin = st.normalMin; rc.jacobianMax = st.jacobianMax > 1 ? st.jacobianMax : 1; rc.validateTol = st.validateTol; rc.debug = st.debug;
    auto put = [&](const void* data, size_t size) { cbSlot_ = (cbSlot_ + 1) % kCbSlots; memcpy(cbAt_ + cbSlot_ * kCbSize, data, size); return cb_->GetGPUVirtualAddress() + cbSlot_ * kCbSize; };
    cbReal_ = put(&c, sizeof c); cbVirtual_ = put(&v, sizeof v); cbRestir_ = put(&rc, sizeof rc);

    if (!blueSent_) {
        blueSent_ = true;
        D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {}; dst.pResource = blue_.r.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.pResource = blueUpload_.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8_UNORM; src.PlacedFootprint.Footprint.Width = 64; src.PlacedFootprint.Footprint.Height = 64; src.PlacedFootprint.Footprint.Depth = 1; src.PlacedFootprint.Footprint.RowPitch = 256;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Use(list, blue_, kRead);
    }
    Restore(list);

    const UINT cu = cur_ & 1, pr = cu ^ 1; const UINT reset = reset_ ? 1u : 0u;
    { Bind b; b.uav[0] = &geo_[cu]; b.uav[1] = &motion_; Dispatch(list, P_PREP, "gi restir prep", tw_, th_, b, 0, 0, 0, reset); }
    { Bind b; b.srv[0] = &geo_[cu]; b.srv[1] = &geo_[pr]; b.srv[2] = &prevGi_; b.srv[4] = &motion_; b.extB = (c.flags & FLAG_LIT) ? frame_.lit : nullptr;
      b.res[0] = &res0_[pr]; b.res[1] = &res1_[pr]; b.res[2] = &res2_[pr]; b.uav[0] = &res0_[cu]; b.uav[1] = &res1_[cu]; b.uav[3] = &res2_[cu];
      Dispatch(list, P_SAMPLE, "gi restir sample", tw_, th_, b, 2, 0, 0, reset); }
    { Bind b; b.srv[0] = &geo_[cu]; b.res[0] = &res0_[cu]; b.res[1] = &res1_[cu]; b.res[2] = &res2_[cu]; b.uav[0] = &raw_;
      Dispatch(list, P_SPATIAL, "gi restir spatial", tw_, th_, b, 0, 0, 0, reset); }

    // the denoiser: one narrow step, noisy light on the trace grid in, clean light on the trace grid out
    Tex* out = &raw_;
    if (st.denoise && !st.debug) {
        bool done = false;
        if (denoiser) {
            RestirDenoise io; io.noisy = raw_.r.Get(); io.dest = filt_[0].r.Get(); io.width = tw_; io.height = th_; io.ratio = ratio_; io.reset = reset_;
            Use(list, raw_, kRead); Use(list, filt_[0], kWrite);
            done = denoiser(list, io); Restore(list);
            if (done) { out = &filt_[0]; ownGap_ = true; }
        }
        if (!done && !hist_[0].r && !ownFailed_) {   // the own denoiser's history, the first time it is wanted
            const DXGI_FORMAT F = DXGI_FORMAT_R16G16B16A16_FLOAT, M = DXGI_FORMAT_R16G16_FLOAT;
            if (!(MakeTex(hist_[0], mw_, mh_, F) && MakeTex(hist_[1], mw_, mh_, F) && MakeTex(mom_[0], mw_, mh_, M) && MakeTex(mom_[1], mw_, mh_, M) && MakeTex(filt_[1], mw_, mh_, F))) {
                hist_[0].r.Reset(); hist_[1].r.Reset(); mom_[0].r.Reset(); mom_[1].r.Reset(); filt_[1].r.Reset(); ownFailed_ = true; error_ = "textures (the own denoiser's history)"; }
            ownGap_ = true;
        }
        if (!done && hist_[0].r) {
            const UINT dreset = (reset_ || ownGap_) ? 1u : 0u; ownGap_ = false;   // no history either when another denoiser had the frames before this one
            char name[48];
            { Bind b; b.virtualFrame = true; b.srv[0] = &geo_[cu]; b.srv[1] = &geo_[pr]; b.srv[2] = &raw_; b.srv[3] = &hist_[pr]; b.srv[4] = &mom_[pr];
              b.uav[0] = &hist_[cu]; b.uav[1] = &mom_[cu]; b.uav[2] = &filt_[0];
              Dispatch(list, P_TEMPORAL, "gi restir temporal", tw_, th_, b, 1, st.history, st.clampK, dreset | 2u); }   // bit 1: the indirect light's history test (rt_denoise.hlsl)
            for (UINT i = 0; i < st.atrous; ++i) {
                Bind b; b.virtualFrame = true; b.srv[0] = &geo_[cu]; b.srv[2] = &filt_[i & 1]; b.uav[0] = &filt_[(i & 1) ^ 1];
                snprintf(name, sizeof name, "gi restir atrous %u", i);
                Dispatch(list, P_ATROUS, name, tw_, th_, b, 1, 1u << i, st.sigma, dreset);
            }
            out = &filt_[st.atrous & 1];
        }
    }
    if (!st.debug) {   // next frame's hits read it (further bounces)
        Use(list, *out, D3D12_RESOURCE_STATE_COPY_SOURCE); Use(list, prevGi_, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(prevGi_.r.Get(), out->r.Get());
    }
    { Bind b; b.srv[0] = &geo_[cu]; b.srv[2] = out; b.uav[0] = &full_; Dispatch(list, P_UPSAMPLE, "gi restir upsample", (UINT)rect[0], (UINT)rect[1], b, 0, 0, 0, reset); }
    Use(list, full_, kRead); Use(list, *out, kRead); Use(list, raw_, kRead);
    for (Tex* t : { &res0_[cu], &res1_[cu], &res2_[cu] }) Use(list, *t, kRead);
    result_ = full_.r.Get(); half_ = out->r.Get();

    ++cur_; pass_ = 0; reset_ = false; havePrev_ = true;
    memcpy(prevRect_, rect, sizeof rect); memcpy(prevJitter_, view.jitter, sizeof prevJitter_); memcpy(prevForward_, forward, sizeof forward);
}

}
