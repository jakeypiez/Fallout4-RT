// DLSS Ray Reconstruction (F4RHI_DLSS_RR; docs\port\CHANGES.md 3.10; dev notes dlss_rr.md): NVIDIA's one model that denoises the ray-traced light
// and upscales, in place of this project's denoiser (rhi\rt\rt_denoise.hlsl) plus DLSS Super Resolution.
// Direct3D 12 only. Self-contained: a device, an initialised NGX with its capability parameters, the shader header
// build.ps1 makes (rhi\out\dlss\rr_guides_cs.h). Used by rhi\f4rhi.cpp (native mode) and rhi\rt\test\rr_test.cpp.
// nvngx_dlssd.dll (NVIDIA's, never committed) must sit beside the executable that initialised NGX.
//
// A frame, on one command list:
//     if (rr.EnsureFeature(list, in) == 1) { run the list; begin another }      // creation is its own list
//     rr.Guides(list, sources, in);     // the game's G-buffer -> diffuse albedo, specular albedo, normal + roughness (fills in)
//     rr.Evaluate(list, in);            // in.output gets the denoised picture at output size
// Guides and Evaluate set a descriptor heap and root signature of their own: the caller sets its state again after.
// With F4RR_OFF defined (an NGX SDK without the dlssd headers) everything compiles to "not available".
#pragma once
#include "f4dlss_inputs.h"
#include <wrl/client.h>

namespace f4rr {

// The game's G-buffer at the moment the upscaler runs. Every texture is in `state` on entry and on return.
struct GuideSources {
    ID3D12Resource* albedo = nullptr;     // target 26
    ID3D12Resource* normal = nullptr;     // target 27
    ID3D12Resource* material = nullptr;   // target 30
    ID3D12Resource* depth = nullptr;      // depth-stencil 1, or a one-channel float copy of it
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    bool haveCamera = false;              // false: normals are handed over in view space
    float clipToWorld[16] = {};           // as rtp::Constants::clipToWorld (row major, column vectors)
    float viewToWorld[16] = {};           // as rtp::Constants::viewToWorld
    float cameraPos[3] = {};
    bool water = false;                   // F4RHI_WATER_GUIDES: pixels the game marked as water are described as a smooth level surface, not as the bed under them
    float metal[4] = {};                  // metal.hlsli's knobs; all 0: nothing is taken for metal
    bool albedoIsGamma = true;            // target 26 holds gamma-encoded colour (the game's does)
};

class Rr {
public:
    typedef void (*LogFn)(const char* line);
    // After NGX is initialised on `device`. False: Ray Reconstruction cannot run here (Why() says why); Super Resolution stays.
    bool Init(ID3D12Device* device, NVSDK_NGX_Parameter* capabilityParameters, LogFn log = nullptr);
    bool Available() const { return available_; }
    const char* Why() const { return why_; }
    void SetPreset(int preset) { preset_ = preset; }   // NVSDK_NGX_RayReconstruction_Hint_Render_Preset (0 default, 4 D, 5 E, 6 F); before the feature is created

    // 0: the feature fits these inputs. 1: it was (re)created on `list` - run that list before evaluating. -1: creation failed (Failed() stays true).
    // Before a re-creation the caller must have let the graphics card finish every list that used the old feature.
    int EnsureFeature(ID3D12GraphicsCommandList* list, const f4dlss::Inputs& in);
    bool Fits(const f4dlss::Inputs& in) const { return handle_ && f4dlss::KeyOf(in, true) == key_; }   // EnsureFeature would return 0
    bool Failed() const { return failed_; }
    void Fail(const char* why);   // the caller gives up on it (evaluate keeps failing): Failed() from now on
    // Fills in.diffuseAlbedo, in.specularAlbedo, in.normalRoughness (left readable, NON_PIXEL_SHADER_RESOURCE). False: no textures.
    bool Guides(ID3D12GraphicsCommandList* list, const GuideSources& src, f4dlss::Inputs& in);
    // Every input readable (NON_PIXEL_SHADER_RESOURCE, alone or with PIXEL_SHADER_RESOURCE), in.output in UNORDERED_ACCESS.
    // With in.rrLinearize and no in.hdr (a tone-mapped colour): the colour goes to linear light in a texture of its own,
    // the model writes another, and that comes back to display space in in.output (two small passes, rr_guides.hlsl).
    NVSDK_NGX_Result Evaluate(ID3D12GraphicsCommandList* list, const f4dlss::Inputs& in);
    void Release();   // the feature and the textures; the graphics card must be idle
    unsigned long long VramBytes();   // what NGX says the feature holds (0: unknown)

    ID3D12Resource* DiffuseAlbedo() const { return guide_[0].Get(); }
    ID3D12Resource* SpecularAlbedo() const { return guide_[1].Get(); }
    ID3D12Resource* NormalRoughness() const { return guide_[2].Get(); }
    ID3D12Resource* LinearColour() const { return linear_.Get(); }       // (rrLinearize) what the model was given
    ID3D12Resource* LinearOutput() const { return linearOut_.Get(); }   // and what it wrote

private:
    void Say(const char* fmt, ...);
    void Pass(ID3D12GraphicsCommandList* list, ID3D12Resource* const* srv, const DXGI_FORMAT* srvFormat, ID3D12Resource* const* uav, const void* constants, UINT w, UINT h);
    bool Texture(Microsoft::WRL::ComPtr<ID3D12Resource>& t, UINT w, UINT h, DXGI_FORMAT f, const char* what);
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> cb_, guide_[3], linear_, linearOut_;   // linear_: the colour in linear light at render size; linearOut_: the model's output before it goes back to display space
    unsigned char* cbAt_ = nullptr;
    UINT guideW_ = 0, guideH_ = 0, inc_ = 0, slot_ = 0, phase_ = 0;
    NVSDK_NGX_Parameter* params_ = nullptr;
    NVSDK_NGX_Handle* handle_ = nullptr;
    f4dlss::FeatureKey key_ = {};
    bool available_ = false, failed_ = false; int preset_ = 0;
    char why_[160] = "not initialised";
    LogFn log_ = nullptr;
};

}
