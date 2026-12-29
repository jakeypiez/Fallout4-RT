// See f4rr.h. The shader header (kRrGuidesCs) comes from rhi\build.ps1 / rhi\rt\test\build_rr.ps1 (dxc, cs_6_0).
#include "f4rr.h"
#include <cstdio>
#include <cstdarg>
#include <cstring>

namespace f4rr {

void Rr::Say(const char* fmt, ...)
{
    if (!log_) return;
    char text[512]; va_list a; va_start(a, fmt); vsnprintf(text, sizeof text, fmt, a); va_end(a); log_(text);
}

void Rr::Fail(const char* why) { failed_ = true; snprintf(why_, sizeof why_, "%s", why ? why : "failed"); }

#ifdef F4RR_OFF
bool Rr::Init(ID3D12Device*, NVSDK_NGX_Parameter*, LogFn log) { log_ = log; snprintf(why_, sizeof why_, "this build has no Ray Reconstruction (NGX SDK without the dlssd headers, or built with -NoRr)"); return false; }
int Rr::EnsureFeature(ID3D12GraphicsCommandList*, const f4dlss::Inputs&) { failed_ = true; return -1; }
bool Rr::Guides(ID3D12GraphicsCommandList*, const GuideSources&, f4dlss::Inputs&) { return false; }
NVSDK_NGX_Result Rr::Evaluate(ID3D12GraphicsCommandList*, const f4dlss::Inputs&) { return NVSDK_NGX_Result_Fail; }
void Rr::Release() {}
unsigned long long Rr::VramBytes() { return 0; }
#else

#include "rr_guides_cs.h"
using Microsoft::WRL::ComPtr;
enum { kSets = 32, kSrvs = 4, kUavs = 3, kSlots = kSrvs + kUavs, kCbSize = 256 };
struct GuideCb { float clipToWorld[16], viewToWorld[16], cameraPos[3]; UINT flags; float size[2], invSize[2]; float headroom, pad0[3], metal[4]; };
static_assert(sizeof(GuideCb) <= kCbSize, "GuideCb");

bool Rr::Init(ID3D12Device* device, NVSDK_NGX_Parameter* caps, LogFn log)
{
    log_ = log; device_ = device; params_ = caps; available_ = false;
    if (!device || !caps) { snprintf(why_, sizeof why_, "NGX is not initialised"); return false; }
    int available = 0, needsDriver = 0, init = 0; unsigned major = 0, minor = 0;
    caps->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available);
    caps->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needsDriver);
    caps->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &major);
    caps->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &minor);
    caps->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, &init);
    Say("DLSS Ray Reconstruction: available %d, needs newer driver %d (minimum %u.%u), feature init result 0x%08x", available, needsDriver, major, minor, (unsigned)init);
    if (!available) { snprintf(why_, sizeof why_, needsDriver ? "the driver is too old (needs %u.%u)" : "NGX reports it unavailable (is nvngx_dlssd.dll beside the executable? init result 0x%08x)", needsDriver ? major : (unsigned)init, minor); return false; }

    // the guide pass: constants, four textures in, three out
    D3D12_DESCRIPTOR_RANGE r[2] = {};
    r[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r[0].NumDescriptors = kSrvs; r[0].OffsetInDescriptorsFromTableStart = 0;
    r[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r[1].NumDescriptors = kUavs; r[1].OffsetInDescriptorsFromTableStart = kSrvs;
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable.NumDescriptorRanges = 2; p[1].DescriptorTable.pDescriptorRanges = r;
    D3D12_ROOT_SIGNATURE_DESC rd = {}; rd.NumParameters = 2; rd.pParameters = p;
    ComPtr<ID3DBlob> blob, err; HRESULT hr;
    if (FAILED(hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)) ||
        FAILED(hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_)))) { snprintf(why_, sizeof why_, "guide pass root signature 0x%08lx", hr); return false; }
    D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = root_.Get(); d.CS.pShaderBytecode = kRrGuidesCs; d.CS.BytecodeLength = sizeof kRrGuidesCs;
    if (FAILED(hr = device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso_)))) { snprintf(why_, sizeof why_, "guide pass pipeline 0x%08lx", hr); return false; }
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = kSets * kSlots; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(hr = device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) { snprintf(why_, sizeof why_, "guide pass descriptor heap 0x%08lx", hr); return false; }
    inc_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_HEAP_PROPERTIES up = {}; up.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd = {}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = kSets * kCbSize; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(hr = device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&cb_))) ||
        FAILED(hr = cb_->Map(0, nullptr, reinterpret_cast<void**>(&cbAt_)))) { snprintf(why_, sizeof why_, "guide pass constants 0x%08lx", hr); return false; }
    available_ = true; failed_ = false; why_[0] = 0;
    return true;
}

int Rr::EnsureFeature(ID3D12GraphicsCommandList* list, const f4dlss::Inputs& in)
{
    if (!available_ || failed_) return -1;
    const f4dlss::FeatureKey key = f4dlss::KeyOf(in, true);
    if (handle_ && key == key_) return 0;
    if (handle_) { NVSDK_NGX_D3D12_ReleaseFeature(handle_); handle_ = nullptr; }
    // the model: one hint a quality mode, all set to the same choice (0 leaves NVIDIA's default, which the guide recommends)
    static const char* const kPresetNames[] = { NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
        NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
        NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality };
    for (const char* n : kPresetNames) NVSDK_NGX_Parameter_SetUI(params_, n, (unsigned)preset_);
    NVSDK_NGX_DLSSD_Create_Params c = f4dlss::RrCreate(in);
    const NVSDK_NGX_Result r = NGX_D3D12_CREATE_DLSSD_EXT(list, 1, 1, &handle_, params_, &c);
    Say("DLSS Ray Reconstruction: feature %ux%u -> %ux%u, quality value %d, flags 0x%x, preset %d, roughness %s, depth %s: 0x%08x", in.renderW, in.renderH, in.outW, in.outH,
        (int)c.InPerfQualityValue, c.InFeatureCreateFlags, preset_, c.InRoughnessMode == NVSDK_NGX_DLSS_Roughness_Mode_Packed ? "in normals.w" : "separate",
        c.InUseHWDepth == NVSDK_NGX_DLSS_Depth_Type_HW ? "from the projection" : "linear", (unsigned)r);
    if (NVSDK_NGX_FAILED(r)) { handle_ = nullptr; failed_ = true; snprintf(why_, sizeof why_, "feature creation failed, 0x%08x", (unsigned)r); return -1; }
    key_ = key;
    return 1;
}

static DXGI_FORMAT ReadFormat(DXGI_FORMAT f, bool srgb)
{
    switch (f) {
    case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    default: return f;
    }
}
static bool IsSrgb(DXGI_FORMAT f) { return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; }
static void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    if (a == b) return;
    D3D12_RESOURCE_BARRIER x = {}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource = r; x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    x.Transition.StateBefore = a; x.Transition.StateAfter = b; list->ResourceBarrier(1, &x);
}

bool Rr::Texture(ComPtr<ID3D12Resource>& t, UINT w, UINT h, DXGI_FORMAT f, const char* what)
{
    if (t) { const D3D12_RESOURCE_DESC have = t->GetDesc(); if (have.Width == w && have.Height == h && have.Format == f) return true; }   // (the caller has drained the queue when a size changes: EnsureFeature returned 1 for it)
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = f; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    t.Reset();
    const HRESULT hr = device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&t));
    if (FAILED(hr)) { Say("DLSS Ray Reconstruction: %s texture (%ux%u) -> 0x%08lx", what, w, h, hr); return false; }
    return true;
}

// One dispatch of rr_guides.hlsl: up to four textures in (readable), up to three out (in UNORDERED_ACCESS); the rest null.
void Rr::Pass(ID3D12GraphicsCommandList* list, ID3D12Resource* const* srv, const DXGI_FORMAT* srvFormat, ID3D12Resource* const* uav, const void* constants, UINT w, UINT h)
{
    slot_ = (slot_ + 1) % kSets;
    memcpy(cbAt_ + slot_ * kCbSize, constants, sizeof(GuideCb));
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += (SIZE_T)slot_ * kSlots * inc_;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart(); gpu.ptr += (UINT64)slot_ * kSlots * inc_;
    for (int i = 0; i < kSrvs; ++i) {
        D3D12_SHADER_RESOURCE_VIEW_DESC v = {}; v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; v.Texture2D.MipLevels = 1;
        v.Format = srv[i] ? srvFormat[i] : DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)i * inc_; device_->CreateShaderResourceView(srv[i], &v, at);
    }
    for (int i = 0; i < kUavs; ++i) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v = {}; v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; v.Format = uav[i] ? ReadFormat(uav[i]->GetDesc().Format, false) : DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)(kSrvs + i) * inc_; device_->CreateUnorderedAccessView(uav[i], nullptr, &v, at);
    }
    ID3D12DescriptorHeap* heaps[] = { heap_.Get() }; list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get()); list->SetPipelineState(pso_.Get());
    list->SetComputeRootConstantBufferView(0, cb_->GetGPUVirtualAddress() + slot_ * kCbSize);
    list->SetComputeRootDescriptorTable(1, gpu);
    list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
}

bool Rr::Guides(ID3D12GraphicsCommandList* list, const GuideSources& src, f4dlss::Inputs& in)
{
    if (!available_ || !src.albedo || !src.normal || !src.material || !src.depth || !in.renderW || !in.renderH) return false;
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    static const DXGI_FORMAT kFormats[3] = { DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT };
    for (int i = 0; i < 3; ++i) if (!Texture(guide_[i], in.renderW, in.renderH, kFormats[i], "guide")) return false;
    const DXGI_FORMAT albedoView = ReadFormat(src.albedo->GetDesc().Format, src.albedoIsGamma);
    GuideCb c = {}; memcpy(c.clipToWorld, src.clipToWorld, 64); memcpy(c.viewToWorld, src.viewToWorld, 64); memcpy(c.cameraPos, src.cameraPos, 12); memcpy(c.metal, src.metal, 16);
    c.flags = (src.albedoIsGamma && !IsSrgb(albedoView) ? 1u : 0u) | (src.haveCamera ? 0u : 2u) | (src.water && src.haveCamera ? 16u : 0u);
    c.size[0] = (float)in.renderW; c.size[1] = (float)in.renderH; c.invSize[0] = 1.0f / c.size[0]; c.invSize[1] = 1.0f / c.size[1];
    ID3D12Resource* srv[kSrvs] = { src.albedo, src.normal, src.material, src.depth };
    const DXGI_FORMAT srvFormat[kSrvs] = { albedoView, ReadFormat(src.normal->GetDesc().Format, false), ReadFormat(src.material->GetDesc().Format, false), ReadFormat(src.depth->GetDesc().Format, false) };
    ID3D12Resource* uav[kUavs] = { guide_[0].Get(), guide_[1].Get(), guide_[2].Get() };
    for (ID3D12Resource* r : uav) Barrier(list, r, kRead, kWrite);
    for (ID3D12Resource* r : srv) Barrier(list, r, src.state, kRead);
    Pass(list, srv, srvFormat, uav, &c, in.renderW, in.renderH);
    for (ID3D12Resource* r : srv) Barrier(list, r, kRead, src.state);
    for (ID3D12Resource* r : uav) Barrier(list, r, kWrite, kRead);
    in.diffuseAlbedo = guide_[0].Get(); in.specularAlbedo = guide_[1].Get(); in.normalRoughness = guide_[2].Get(); in.roughness = nullptr;
    return true;
}

NVSDK_NGX_Result Rr::Evaluate(ID3D12GraphicsCommandList* list, const f4dlss::Inputs& in)
{
    if (!handle_) return NVSDK_NGX_Result_FAIL_FeatureNotFound;
    if (in.hdr || !in.rrLinearize) { NVSDK_NGX_D3D12_DLSSD_Eval_Params e = f4dlss::RrEval(in); return NGX_D3D12_EVALUATE_DLSSD_EXT(list, handle_, params_, &e); }

    // a tone-mapped colour: to linear light, the model, back to display space
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (!in.color || !in.output || in.baseX || in.baseY) return NVSDK_NGX_Result_FAIL_InvalidParameter;
    if (!Texture(linear_, in.renderW, in.renderH, DXGI_FORMAT_R16G16B16A16_FLOAT, "linear colour") || !Texture(linearOut_, in.outW, in.outH, DXGI_FORMAT_R16G16B16A16_FLOAT, "linear output")) return NVSDK_NGX_Result_FAIL_OutOfGPUMemory;
    GuideCb c = {}; c.headroom = in.rrHeadroom; if (in.rrKnee >= 0) { c.pad0[0] = in.rrKnee; c.pad0[1] = 1; } c.pad0[2] = in.depth ? in.rrFirefly : 0; const UINT hue = in.rrHue > 0 ? 32u | (UINT)((1 - (in.rrHue < 1 ? in.rrHue : 1)) * 255 + 0.5f) << 24 : 0u; c.flags = 4 | hue; c.size[0] = (float)in.renderW; c.size[1] = (float)in.renderH; c.invSize[0] = 1.0f / c.size[0]; c.invSize[1] = 1.0f / c.size[1];
    { ID3D12Resource* srv[kSrvs] = { in.color, nullptr, nullptr, c.pad0[2] > 0 ? in.depth : nullptr }; const DXGI_FORMAT f[kSrvs] = { ReadFormat(in.color->GetDesc().Format, false), DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, in.depth ? ReadFormat(in.depth->GetDesc().Format, false) : DXGI_FORMAT_UNKNOWN }; ID3D12Resource* uav[kUavs] = { linear_.Get() };   // (the depth only for the firefly limit: it leaves the sky alone)
      Barrier(list, linear_.Get(), kRead, kWrite); Pass(list, srv, f, uav, &c, in.renderW, in.renderH); Barrier(list, linear_.Get(), kWrite, kRead); }
    f4dlss::Inputs x = in; x.color = linear_.Get(); x.output = linearOut_.Get(); x.hdr = true;
    NVSDK_NGX_D3D12_DLSSD_Eval_Params e = f4dlss::RrEval(x);
    Barrier(list, linearOut_.Get(), kRead, kWrite);
    const NVSDK_NGX_Result r = NGX_D3D12_EVALUATE_DLSSD_EXT(list, handle_, params_, &e);
    Barrier(list, linearOut_.Get(), kWrite, kRead);
    if (NVSDK_NGX_FAILED(r)) return r;
    c.flags = 8 | hue; c.size[0] = (float)in.outW; c.size[1] = (float)in.outH; c.invSize[0] = 1.0f / c.size[0]; c.invSize[1] = 1.0f / c.size[1];
    if (in.dither >= 0) { c.cameraPos[0] = in.dither; c.cameraPos[1] = in.output->GetDesc().Format == DXGI_FORMAT_R11G11B10_FLOAT ? 1.0f : 0.0f; phase_ = (phase_ + 159) & 255; c.cameraPos[2] = phase_ / 256.0f; }
    { ID3D12Resource* srv[kSrvs] = { linearOut_.Get() }; const DXGI_FORMAT f[kSrvs] = { DXGI_FORMAT_R16G16B16A16_FLOAT }; ID3D12Resource* uav[kUavs] = { in.output };
      Pass(list, srv, f, uav, &c, in.outW, in.outH); }
    return r;
}

void Rr::Release()
{
    if (handle_) { NVSDK_NGX_D3D12_ReleaseFeature(handle_); handle_ = nullptr; }
    for (auto& g : guide_) g.Reset(); linear_.Reset(); linearOut_.Reset(); key_ = {};
}

unsigned long long Rr::VramBytes()
{
    unsigned long long bytes = 0;
    if (!handle_ || NVSDK_NGX_FAILED(NGX_DLSSD_GET_STATS(params_, &bytes))) return 0;
    return bytes;
}
#endif

}
