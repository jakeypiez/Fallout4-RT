// Ray-traced reflections as one object a Direct3D 12 renderer drives (shaders: rt_reflect.hlsl; design, costs and
// limits: docs\port\rt_reflections.md). Stands beside rtp::Passes and shares nothing with it but the scene it is given
// (rtp::Frame) and rt_common.hlsli: its own root signature, descriptor heap, constants and textures, so that neither
// has to know the other's passes. Used by rhi\rt\test\refl_test.cpp and by rhi\f4rhi.cpp (F4RHI_RTREFLECT).
//
// A frame, after the scene is built and the G-buffer exists (before or after rtp::Passes' own Begin .. End):
//     refl.Run(list, frame);         // -> Result(): rgb = radiance arriving along the reflection lobe,
//                                    //    a = share of the game's cube-map term it replaces (0: nothing traced there)
// Run sets a descriptor heap and a compute root signature on the list; the caller sets its own again afterwards.
// The game's textures must be readable by compute shaders (NON_PIXEL_SHADER_RESOURCE) during Run. The result is left in
// NON_PIXEL_SHADER_RESOURCE, at the game's target size; only the rendered rectangle (its top-left corner) is written.
#pragma once
#include "rt_passes.h"

namespace rtp {

struct ReflectFrame {
    Frame scene;                          // as the other passes get it this frame: scene, depth, normal, motion, lights, and the constants.
                                          // Of the constants: clipToWorld (the inverse of the matrix the frame was DRAWN with, jitter included),
                                          // worldToPrevClip (unjittered), viewToWorld, cameraPos, prevCameraPos, depthMin, frame, the sun, the
                                          // ambient, flags, rayBias / biasGrow / biasMax, shadowRayLength, the light grid, tableTex, lightEven.
                                          // size and invSize are NOT used: the rectangle comes from `scale` below.
    ID3D12Resource* material = nullptr;   // the game's target 30 (R8G8B8A8_UNORM: gloss, specular strength, -, material id)
    ID3D12Resource* prevColor = nullptr;  // last frame's lit scene colour, linear (the game's target 1 before tone mapping), same size as the
                                          // other targets; null: every hit is lit here and every miss is the cube map or the ambient
    ID3D12Resource* skyCube = nullptr;    // a cube map of the sky in scene space, linear, for misses that are not on screen; null: the ambient
    ID3D12Resource* envmap = nullptr;     // the game's target 29 (y: cube-map index, z: its scale), for ReflectSettings::envOnly and for the weight
    ID3D12Resource* albedo = nullptr;     // the game's target 26, for ReflectSettings::metal (its alpha holds the materials' marks)
    float scale[2] = { 1, 1 };            // the share of its targets the game rendered into this frame (DLSS quality: 0.667)
    float jitter[2] = { 0, 0 };           // this frame's projection offset in NDC units (the game's fOffsetX / fOffsetY): an unjittered NDC p was drawn at p + jitter
    float prevJitter[2] = { 0, 0 };       // last frame's
    const float* water = nullptr;         // ReflectSettings::water: the water surfaces in view, scene space, nine floats a triangle (copied by Run)
    UINT waterTriangles = 0;              // at most kWaterTriangles are taken; 0: no water this frame (the water pass is not run)
};
struct ReflectSettings {
    bool lean = true;                   // Settings::lean, for the reflections' trace
    UINT  ratio = 2;                // 2: one ray for every 2 x 2 pixels (half resolution); 1: every pixel; 4: one for every 4 x 4 (read at Init)
    float glossMin = 0.3f;          // surfaces below this gloss (target 30 x) are not traced: the game's cube map stays. 0.3 is where the game's own cube-map term starts
    float glossFade = 0.1f;         // the traced result takes over across this much gloss above the threshold
    float strengthMin = 0.02f;      // nor surfaces with less specular strength than this (target 30 y)
    float alphaCap = 0.35f;         // the lobe rays are drawn from is no wider than this GGX alpha (rougher surfaces, if glossMin lets them in, get this lobe)
    float rayLength = 16384.0f;     // scene units; beyond it a ray counts as a miss (and takes what the screen shows in that direction, if anything)
    float farScreen = 4096.0f;      // a miss may take the colour of an on-screen surface in its direction only if that surface is at least this far from the camera
    float clampLuma = 16.0f;        // brightest one-ray sample kept
    float hitAmbient = 1.0f;        // share of the game's ambient added at hits lit here
    bool  reuse = true;             // hits the camera sees take last frame's lit colour (needs ReflectFrame::prevColor)
    bool  envOnly = false;          // trace only where the game has a cube map (ReflectFrame::envmap)
    bool  denoise = true;           // off: Result() is the raw trace, upsampled
    bool  rawOut = false;           // for DLSS Ray Reconstruction (with denoise off; read at Init): HitDistance() is written too, and the textures of this file's own filter are not made
    UINT  sparse = 1;               // with rawOut, ratio 1 and a weight: 2, 4: one pixel in so many is traced, another each frame, and counts for so many (no two pixels share a ray)
    float limit = 2.0f;             // with rawOut: a ray is at most this many times as bright as the brightest traced pixel around it (0: no limit)
    UINT  weight = 0;               // 0: Result() rgb is the radiance itself; 1 / 2: it is multiplied by what the surface reflects of it (rt_reflect_weight.hlsli,
                                    // ReflWeight: 1 the game's own lighting, 2 the GGX replacement) and by a: ready to be added to the specular light
    // Rare light (rt_reflect.hlsl): the few samples far brighter than their neighbourhood are taken out of the trace, averaged by
    // themselves over more frames and more of the surface, and added back. Without it they are dots that flicker in dark rooms.
    // (Not with another denoiser, `external`, nor with missKeep and the own one: the cheap profile stays what it is.)
    bool  rare = false;
    UINT  rareHistory = 128, rareAtrous = 6;  // most frames averaged; filter iterations (steps 1, 2, 4 ...; at most 6)
    float rareBlur = 64.0f;         // widest reach of that filter, in traced pixels (never wider than the lobe's own blur allows, as below)
    float envGain = 1.0f;           // with weight: how much the game's own cube-map weight counts (needs ReflectFrame::envmap)
    UINT  history = 24;             // most frames accumulated (smooth surfaces keep half of it)
    UINT  atrous = 3;               // spatial filter iterations (steps 1, 2, 4)
    float clampK = 1.25f;           // history clamp in standard deviations of the 3 x 3 neighbourhood, for a smooth surface (rough ones get up to 9 times it); 0: off
    float sigma = 4.0f;             // luma edge-stopping of the spatial filter, in standard deviations
    float blurPixels = 12.0f;       // widest reach of the spatial filter, in traced pixels
    float lobeBlur = 0.35f;         // its reach as a share of the lobe's own blur
    float virtualAlpha = 0.2f;      // surfaces smoother than this look their history up at the reflected point's image; 0: always at the surface's
    // The cheap profile (F4RHI_RTREFLECT=lite). All off: the pass is what it was before they existed.
    bool  missKeep = false;         // a ray that meets nothing within rayLength, in a direction the picture does not show, brings nothing and replaces
                                    // nothing: Result() a (the share of the game's cube-map term replaced) is scaled by the share of rays that met something (read at Init too)
    bool  pick = false;             // a traced pixel stands for the first wanted pixel of its ratio x ratio block instead of the block's corner alone
    bool  wideMoments = false;      // the moments texture keeps four numbers (the hit-distance test of the accumulation then sees last frame's distance; read at Init)
    bool  envScaleWeight = false;   // with weight: x min(the material's cube-map scale, 1) on cube-mapped surfaces, as the GGX composite weighs its cube map
    float maxDist = 0;              // surfaces further from the camera than this are left to the game (0: no limit) ...
    float maxDistFade = 0.2f;       // ... the traced share fading out over this share of it
    bool  metal = false;            // surfaces marked as metal (rhi/lighting/metal.hlsli) are traced whole, and nothing else (F4RHI_RTREFLECT=metal); not together with water
    bool  steady = false;           // temporal pass: one-ray samples limited to twice their brightest neighbour; with nothing moving the history is not cut by the colour clamp (F4RHI_RTREFLECT_STEADY=1)
    bool  softGate = false;         // the resolve decides traced / not traced by the gloss filtered over the surface around a pixel (F4RHI_RTREFLECT_SOFTGATE=1)
    bool  ground = true;            // false: ground is not traced and keeps the game's cube map (F4RHI_RTREFLECT_GROUND=0, the cheap profile's default):
    float groundZ = 0.6f;           // ... a surface whose G-buffer normal has z (the scene's up) over this and which goes on at its own height (rt_reflect.hlsl GroundLike); the top of an object is traced
    float shadedKeep = 1.0f;        // with missKeep: the share of the cube map's place a hit lit by the pass takes (it has no indirect light and one colour a texture: darker than the truth); the rest stays the game's
    // Water (F4RHI_RTREFLECT_WATER). Off: nothing of it exists.
    bool  water = false;            // the water pass (rt_reflect.hlsl): where ReflectFrame::water covers the scene, Result() is rgb = what a mirror ray off the water
                                    // met and a = MINUS the share of the game's water colour to replace with it (read at Init)
    float waterReach = 4096.0f;     // its ray's length; a ray that meets nothing leaves the game's own water alone
    float waterGain = 1.0f;         // x Schlick's Fresnel term for water (0.02 at normal incidence)
    float waterCap = 0.9f;          // the largest share replaced
    float waterMaxDist = 12000.0f;  // water further from the camera is left alone (fading over the last fifth)
    UINT  debug = 0;                // 0 none; 2 where each ray's colour came from (green: last frame's picture, red: lit here, cyan: sky from the picture, blue: cube map / ambient); 3 alpha; 4 hit distance; 5 history length; 6 the raw trace
};
// What a denoiser outside this file is handed (ReflectSettings::denoise is then skipped): NRD's specular input is the same thing.
struct ReflectSignal {
    ID3D12Resource* raw;      // RGBA16F on the traced grid: rgb radiance, a = hit distance in scene units (0: miss, -1: not traced)
    ID3D12Resource* geo;      // RGBA16F on the traced grid: rg scene-space normal (octahedral, -1..1), b = GGX alpha (+ 2 x a source id, see rt_reflect.hlsl), a = distance from the camera (0: not traced)
    ID3D12Resource* dest;     // RGBA16F on the traced grid, UNORDERED_ACCESS: write rgb = denoised radiance
    UINT ratio, width, height;   // the game's pixels a traced pixel; the traced grid in use (the textures may be larger)
};

class Reflections {
public:
    bool Init(ID3D12Device5* device, UINT width, UINT height, UINT maxMaterialTextures = 16);   // the game's target size; false: see Error()
    const char* Error() const { return error_; }
    void SetMaterialTexture(UINT index, ID3D12Resource* texture, DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN);   // g_matTex[index], as rtp::Passes'
    void ResetHistory() { reset_ = true; }
    ReflectSettings settings;
    std::function<void(ID3D12GraphicsCommandList4*, const char*)> mark;   // called after each dispatch with its name (for timing)
    // Another denoiser in place of this file's: called with the list bound as Run left it (it may bind its own heap and
    // root signature; Run binds its own again afterwards). Returns false if it could not run: this file's then does.
    std::function<bool(ID3D12GraphicsCommandList4*, const ReflectSignal&)> external;

    void Run(ID3D12GraphicsCommandList4* list, const ReflectFrame& frame);
    // For debug views and the test program: any compute shader written against rt_reflect.hlsl's declarations, with the
    // frame's constants and scene bound: srv[0..5] are t8..t13, uav[0..2] are u0..u2 (the caller sees to their states),
    // a and b reach the shader as p_a and p_b. gameTextures false leaves t5..t7, t20, t21 and t23 unbound.
    void Custom(ID3D12GraphicsCommandList4* list, const ReflectFrame& frame, ID3D12PipelineState* pso, const char* name, UINT w, UINT h, ID3D12Resource* const srv[6], ID3D12Resource* const uav[3], UINT a, UINT b, bool gameTextures);
    ID3D12RootSignature* RootSignature() const { return root_.Get(); }

    ID3D12Resource* Result() const { return result_.r.Get(); }   // the game's target size, R16G16B16A16_FLOAT
    ID3D12Resource* HitDistance() const { return hit_.r.Get(); }   // ReflectSettings::rawOut: R16_FLOAT, the game's target size: how far the pixel's ray went, scene units (65504: it met nothing; 0: no ray)
    ID3D12Resource* Raw() const { return raw_.r.Get(); }         // the traced grid (for tests and NRD)
    ID3D12Resource* Geo() const { return geo_[geoAt_].r.Get(); }   // the last Run's geometry on the traced grid
    ID3D12Resource* History() const { return hist_[(cur_ + 1) & 1].r.Get(); }      // the last Run's accumulation, a = frames
    UINT TracedWidth() const { return tw_; } UINT TracedHeight() const { return th_; }   // of the last Run
    UINT64 TextureBytes() const { return bytes_; }

private:
    struct Tex { Microsoft::WRL::ComPtr<ID3D12Resource> r; D3D12_RESOURCE_STATES state; };
    enum { kPasses = 20, kSrvs = 16, kUavs = 3, kSlots = kSrvs + kUavs, kFrameSets = 4 };   // (srv 14, 15: the water pass's two textures, t24 and t25)
public:
    enum { kWaterTriangles = 256 };
private:
    bool MakeTex(Tex& t, UINT w, UINT h, DXGI_FORMAT f);
    void Use(ID3D12GraphicsCommandList4* list, Tex& t, D3D12_RESOURCE_STATES s);
    void Bind(ID3D12GraphicsCommandList4* list);
    void Prepare(ID3D12GraphicsCommandList4* list, const ReflectFrame& frame);
    void Tables(ID3D12GraphicsCommandList4* list, ID3D12Resource* const srv[kSrvs], ID3D12Resource* const uav[kUavs]);
    void Dispatch(ID3D12GraphicsCommandList4* list, int pipeline, const char* name, UINT w, UINT h, Tex* const srv[6], Tex* const uav[3], UINT a, UINT b = 0);

    Microsoft::WRL::ComPtr<ID3D12Device5> device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_[6];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> cb_, dummy_, blueUpload_, waterBuf_;
    Tex blue_, raw_, geo_[2], hist_[2], mom_[2], filt_[2], result_, hit_, wraw_, wgeo_, rare_, rareHist_[2], rareMom_[2], rareFilt_[2];
    unsigned char* cbAt_ = nullptr; float* waterAt_ = nullptr; UINT waterNow_ = 0; bool waterMade_ = false, waterBound_ = false, rawMade_ = false;
    UINT w_ = 0, h_ = 0, rw_ = 0, rh_ = 0, tw_ = 0, th_ = 0, ratioMade_ = 0, sparse_ = 1, inc_ = 0, maxTex_ = 0, pass_ = 0, cbSlot_ = 0, cur_ = 0;
    float lastScale_[2] = { 0, 0 }; UINT lastRatio_ = 0;
    bool reset_ = true, blueSent_ = false; int rareMode_ = -1; UINT geoAt_ = 0;   // geoAt_: which of geo_ the last Run wrote
    UINT64 bytes_ = 0;
    ReflectFrame frame_;
    const char* error_ = "";
};

}
