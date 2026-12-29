// DLSS Ray Reconstruction against this project's denoiser plus DLSS Super Resolution, on the real graphics card with
// NVIDIA's real libraries (docs\port\dlss_rr.md section 6; F4RHI_DLSS_RR). Standalone: no game, no window.
//
// The scene, the camera, the G-buffer conventions and the composite are rt_test.cpp's (included below with its main
// renamed): an open box under a sun with an angular radius, coloured walls, a moving bar, a card with holes, a pane of
// tinted glass, a glowing box. One shadow ray and one indirect ray a pixel, as in the game. Each pipeline renders a
// jittered frame at render size and hands it to an upscaler that writes 3840 x 2160:
//     own + SR      rtp::Passes with its denoiser (blue noise, indirect light at half resolution), then Super Resolution
//     raw + SR      the raw traces, then Super Resolution (what the noise is without any denoiser)
//     RR            the raw traces (independent random numbers, indirect light at every pixel), guides made by
//                   f4rr::Rr::Guides from a G-buffer in the game's formats, then Ray Reconstruction
//     RR half GI    the same with the indirect light traced at half resolution (F4RHI_RR_GIHALF)
//     RR after tone mapping   the same as RR, but the colour is tone-mapped before the upscaler, as at the game's present hook
// at 2560 x 1440 -> 3840 x 2160 (quality) and 3840 x 2160 -> 3840 x 2160 (native). Every result is compared, after the
// same display transform, with a reference at 3840 x 2160 (1024 shadow and 1024 indirect rays and 128 positions a pixel),
// standing still, at the end of a camera move, and at the end of an object's move; GPU time by timestamp queries.
//
//   rr_test.exe [folder] [-quick]      pictures and nothing else go to the folder (default .local\rr_test)
//   rr_test.exe [folder] -spec         how a reflection term traced on a coarse grid should be handed to Ray Reconstruction (rr_test_spec.inl)
//   rr_test.exe [folder] -specks       the half-resolution indirect light in a dark scene (rr_test_specks.inl; F4RHI_RR_GIHALF=1 against 2)
// nvngx_dlss.dll and nvngx_dlssd.dll must be beside the executable (build_rr.ps1 copies them from the SDK folder).
#define RT_TEST_NO_MAIN   // rt_test.cpp without its main and without the ReSTIR and radiance-cache tests and their scenes (this program links neither pass)
#define main rt_test_main   // (unused under RT_TEST_NO_MAIN; kept for a tree where rt_test.cpp has no such guard)
#include "rt_test.cpp"
#undef main
#include "../../dlss/f4rr.h"
#include "rr_test_gbuffer_cs.h"
#include "rr_test_material_cs.h"
#include "rr_test_tonemap_cs.h"
#include "rr_test_accumulate_cs.h"
#include "rr_test_resolve_cs.h"
#include "rr_test_specadd_cs.h"

static const UINT kOutW = 3840, kOutH = 2160;
static NVSDK_NGX_Parameter* ngx = nullptr;
static UINT gLight = 0;   // the bits of a factor on the scene's light, taken away again by the display transforms (a dark room before the exposure; hdr_test -light); 0: none
static ComPtr<ID3D12PipelineState> psoGb, psoGbMaterial, psoTonemap, psoAccumulate, psoResolve, psoSpecAdd;
static UINT gSpec = 0;   // -spec (rr_test_spec.inl): a stand-in reflection term is added to the composed colour; how it is handed over (rr_test.hlsl, spec_add)
static ComPtr<ID3D12Resource> outTex, outDisplay, accumTex, refTex;   // output size
static double catSum[4], catMin[4]; static double totalMin;   // GPU time by kind (traces, own denoiser, guides, upscaler): sum over the timed frames, and the frame with the smallest total
static float jitterSign = -1;   // what multiplies the sample's offset to give NGX's jitter offset (settled by measurement in main)

// Everything of one render size.
struct Size {
    UINT w = 0, h = 0; rtp::Passes p;
    ComPtr<ID3D12Resource> depth, normal, motion, albedo, material, color, colorLdr, lit;
    NVSDK_NGX_Handle* sr = nullptr; f4dlss::FeatureKey srKey = {}; f4rr::Rr rr;
};
struct Mode { const char* name; bool denoise, white, giFull, rayReconstruction, toneMapFirst, inverse; UINT spp = 1, giSplit = 0; bool hue = false; };   // hue: F4RHI_DLSS_RR_HUE. toneMapFirst: the colour goes through the display transform into an R11G11B10 texture first, as the game's does before its present hook; inverse: and f4rr takes it to linear light and back around the model (Inputs::rrLinearize), which is what the game's hook uses
static const Mode kOwnSr = { "own denoiser + SR", true, false, false, false, false, false }, kRawSr = { "raw + SR", false, true, true, false, false, false },
                  kRr = { "RR", false, true, true, true, false, false }, kRrHalf = { "RR, half-res GI", false, true, false, true, false, false },
                  kRrLdr = { "RR after tone mapping", false, true, true, true, true, false }, kRrInv = { "RR, tone map undone", false, true, true, true, true, true }, kRrHue = { "RR, undone, one factor", false, true, true, true, true, true, 1, 0, true };

static bool gDark = false;   // -specks: no sun, 3 % of the sky, the glowing box the only light worth the name, the game's clamp of 8 (a dark room lit by rare bright samples)
static float gSplitK = -1; static int gSplitRank = -1, gSplitWhere = -1;   // -specks -k K -rank R: the split's two numbers, for trying others than the defaults of rtp::Settings
static void Mark(const char* name) { if (timing && queryCount && queryCount < 64) { list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.push_back(name); } }

// The passes whose targets are of the output size: what runs a shader over the upscaler's output. (rtp::Passes works on
// a rectangle no larger than its targets and starts its history afresh when the rectangle changes, so a render-size
// object can neither cover the output nor be lent to it between its own frames.)
static rtp::Passes* gOutPasses = nullptr;
static void MakeSize(Size& s, UINT w, UINT h, ID3D12Resource* cardTex, ID3D12Resource* floorTex)
{
    s.w = w; s.h = h; if (w == kOutW && h == kOutH) gOutPasses = &s.p;
    if (!s.p.Init(dev.Get(), w, h, 16)) { printf("FAILED: passes.Init at %ux%u: %s\n", w, h, s.p.Error()); exit(2); }
    s.p.SetMaterialTexture(0, cardTex); s.p.SetMaterialTexture(1, floorTex);
    s.p.mark = [](ID3D12GraphicsCommandList4*, const char* name) { Mark(name); };
    const D3D12_RESOURCE_FLAGS ua = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    s.depth = Texture(w, h, DXGI_FORMAT_R32_FLOAT, ua, kRead); s.normal = Texture(w, h, DXGI_FORMAT_R16G16_UNORM, ua, kRead); s.motion = Texture(w, h, DXGI_FORMAT_R16G16_FLOAT, ua, kRead);
    s.albedo = Texture(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, ua, kRead); s.material = Texture(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, ua, kRead);
    s.color = Texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead); s.colorLdr = Texture(w, h, DXGI_FORMAT_R11G11B10_FLOAT, ua, kRead); s.lit = Texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);
    if (!s.rr.Init(dev.Get(), ngx, [](const char* line) { printf("    %s\n", line); })) { printf("FAILED: Ray Reconstruction is not available: %s\n", s.rr.Why()); exit(3); }
}

// Records one frame of the stand-in game at s's size: G-buffer (jittered by sx, sy pixels), the traces, the composite
// into s.color. `first`: no history. The list is left open.
static void Trace(Size& s, const Camera& cam, const Camera& prev, float sx, float sy, const Mode& m, V3 barShift, V3 barWas)
{
    BuildTlas(barShift, 0);
    rtp::Frame f; f.depth = s.depth.Get(); f.normal = s.normal.Get(); f.motion = s.motion.Get();
    f.tlas = tlas->GetGPUVirtualAddress(); f.instances = instBuffer->GetGPUVirtualAddress(); f.triAttr = attrBuffer->GetGPUVirtualAddress();
    rtp::Constants& c = f.c;
    const double tx = 2.0 * sx / s.w, ty = -2.0 * sy / s.h;   // the sample's offset in clip space
    c.jitter[0] = -sx; c.jitter[1] = -sy;   // rtp::Constants::jitter is where a point is DRAWN relative to its unjittered place: minus the sample's offset (and equal to the offset NGX is given; docs\port\integration_w3.md)
    for (int r = 0; r < 4; ++r) { const double* row = cam.clipToWorld + r * 4;
        c.clipToWorld[r * 4] = (float)row[0]; c.clipToWorld[r * 4 + 1] = (float)row[1]; c.clipToWorld[r * 4 + 2] = (float)row[2]; c.clipToWorld[r * 4 + 3] = (float)(row[3] + row[0] * tx + row[1] * ty); }
    for (int i = 0; i < 16; ++i) { c.worldToPrevClip[i] = (float)prev.worldToClip[i]; c.viewToWorld[i] = cam.viewToWorld[i]; }
    c.viewToWorld[3] = sx; c.viewToWorld[7] = sy;   // (rr_test.hlsl: Jitter())
    memcpy(c.cameraPos, &cam.eye, 12); memcpy(c.prevCameraPos, &prev.eye, 12); c.depthMin = kDepthMin; c.frame = frameIndex++;
    memcpy(c.toSun, &kToSun, 12); c.sunTanRadius = std::tan(kSunRadius);
    c.sunColor[0] = 3.0f; c.sunColor[1] = 2.8f; c.sunColor[2] = 2.5f; c.flags = rtp::FLAG_SUN | (m.white ? rtp::FLAG_WHITE_NOISE : 0);
    const float ambT[4] = { 0.25f, 0.32f, 0.45f, 1 }, ambZ[4] = { 0.10f, 0.12f, 0.15f, 0 }; memcpy(c.ambT, ambT, 16); memcpy(c.ambZ, ambZ, 16);
    c.size[0] = (float)s.w; c.size[1] = (float)s.h; c.invSize[0] = 1.0f / s.w; c.invSize[1] = 1.0f / s.h;
    c.shadowSpp = m.spp; c.giSpp = m.spp; c.lightCount = 0; c.rayBias = 1.0f; c.giRayLength = 1e5f; c.giClamp = 50; c.shadowRayLength = 1e5f;
    c.tableTex = ~0u; c.litScale = 3; c.biasGrow = 0.002f; c.biasMax = 4; c.lightEven = 0.25f;
    c.ambX[3] = barShift.x - barWas.x; c.ambY[3] = barShift.y - barWas.y; c.ambZ[3] = barShift.z - barWas.z;
    if (gDark) { c.sunColor[0] = c.sunColor[1] = c.sunColor[2] = 0; c.flags &= ~(UINT)rtp::FLAG_SUN; for (int i = 0; i < 3; ++i) { c.ambT[i] *= 0.03f; c.ambZ[i] *= 0.03f; } c.giClamp = 8; }
    s.p.settings.denoise = m.denoise; s.p.settings.giFull = m.giFull; s.p.settings.giHalfSplit = m.giSplit; if (gSplitK >= 0) s.p.settings.giHalfSplitK = gSplitK; if (gSplitRank >= 0) s.p.settings.giHalfSplitRank = (UINT)gSplitRank; if (gSplitWhere >= 0) s.p.settings.giHalfSplitWhere = (UINT)gSplitWhere;

    s.p.Bind(list.Get(), f);
    ID3D12Resource* none[6] = {}; UINT nf[2]; memcpy(&nf[0], &kNear, 4); memcpy(&nf[1], &kFar, 4);
    { ID3D12Resource* g[3] = { s.depth.Get(), s.normal.Get(), s.motion.Get() }; for (ID3D12Resource* r : g) Transition(r, kRead, kWrite);
      s.p.Custom(list.Get(), psoGb.Get(), "(test) g-buffer", s.w, s.h, none, g, nf[0], nf[1], false); for (ID3D12Resource* r : g) Transition(r, kWrite, kRead); }
    { ID3D12Resource* g[3] = { s.albedo.Get(), s.material.Get(), nullptr }; Transition(g[0], kRead, kWrite); Transition(g[1], kRead, kWrite);
      s.p.Custom(list.Get(), psoGbMaterial.Get(), "(test) g-buffer", s.w, s.h, none, g, nf[0], gSpec, false); Transition(g[0], kWrite, kRead); Transition(g[1], kWrite, kRead); }
    if (timing && queryCount == 0) { list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.clear(); }
    s.p.Begin(list.Get(), f); s.p.Shadow(list.Get()); s.p.Gi(list.Get());
    { ID3D12Resource* in[6] = { nullptr, nullptr, s.p.ShadowResult(), s.p.GiResult() }; ID3D12Resource* out[3] = { s.color.Get(), s.lit.Get() };
      Transition(out[0], kRead, kWrite); Transition(out[1], kRead, kWrite); s.p.Custom(list.Get(), psoComposite.Get(), "(test) composite", s.w, s.h, in, out, 0, gLight, true); Transition(out[0], kWrite, kRead); Transition(out[1], kWrite, kRead); }
    if (gSpec) { ID3D12Resource* out[3] = { s.color.Get() }; Transition(out[0], kRead, kWrite); s.p.Custom(list.Get(), psoSpecAdd.Get(), "(test) reflection stand-in", s.w, s.h, none, out, nf[0], gSpec, false); Transition(out[0], kWrite, kRead); }
    if (m.toneMapFirst) { ID3D12Resource* in[6] = { nullptr, nullptr, s.color.Get() }; ID3D12Resource* out[3] = { s.colorLdr.Get() };
        Transition(out[0], kRead, kWrite); s.p.Custom(list.Get(), psoTonemap.Get(), "(test) composite", s.w, s.h, in, out, 0, gLight, false); Transition(out[0], kWrite, kRead); }
    s.p.End(list.Get());
}

// The upscaler on what Trace left: into outTex (linear, or display-referred for the tone-mapped variant). Runs the list.
static bool Upscale(Size& s, const Camera& cam, float sx, float sy, const Mode& m, bool reset)
{
    const bool display = m.toneMapFirst;   // the upscaler is handed display-referred colour (and f4rr undoes that around the model when asked: rrLinearize, as in the game)
    f4dlss::Inputs in; in.rrLinearize = m.inverse; in.rrHue = m.hue; in.color = display ? s.colorLdr.Get() : s.color.Get(); in.depth = s.depth.Get(); in.motion = s.motion.Get(); in.output = outTex.Get();
    in.renderW = s.w; in.renderH = s.h; in.outW = kOutW; in.outH = kOutH; in.jitterX = jitterSign * sx; in.jitterY = jitterSign * sy;
    in.mvScaleX = (float)s.w; in.mvScaleY = (float)s.h; in.reset = reset; in.hdr = !display; in.mvAtOutputSize = false;
    NVSDK_NGX_Result r;
    if (m.rayReconstruction) {
        if (!s.rr.Fits(in)) {   // (creation on a list of its own, as in the game)
            const bool wasTiming = timing; timing = false; Run(); timing = wasTiming;
            if (s.rr.EnsureFeature(list.Get(), in) < 0) { printf("FAILED: Ray Reconstruction feature: %s\n", s.rr.Why()); return false; }
            Run(); in.reset = true;
        }
        f4rr::GuideSources g; g.albedo = s.albedo.Get(); g.normal = s.normal.Get(); g.material = s.material.Get(); g.depth = s.depth.Get(); g.state = kRead; g.haveCamera = true;
        for (int i = 0; i < 16; ++i) { g.clipToWorld[i] = (float)cam.clipToWorld[i]; g.viewToWorld[i] = cam.viewToWorld[i]; } memcpy(g.cameraPos, &cam.eye, 12);
        if (!s.rr.Guides(list.Get(), g, in)) { printf("FAILED: guide pass\n"); return false; }
        Mark("rr guides");
        Transition(outTex.Get(), kRead, kWrite); r = s.rr.Evaluate(list.Get(), in); Transition(outTex.Get(), kWrite, kRead);
        Mark("ray reconstruction");
    } else {
        const f4dlss::FeatureKey key = f4dlss::KeyOf(in, false);
        if (!s.sr || !(key == s.srKey)) {
            const bool wasTiming = timing; timing = false; Run(); timing = wasTiming;
            if (s.sr) NVSDK_NGX_D3D12_ReleaseFeature(s.sr); s.sr = nullptr;
            NVSDK_NGX_DLSS_Create_Params c = f4dlss::SrCreate(in);
            r = NGX_D3D12_CREATE_DLSS_EXT(list.Get(), 1, 1, &s.sr, ngx, &c); Run();
            printf("    DLSS Super Resolution: feature %ux%u -> %ux%u, flags 0x%x: 0x%08x\n", s.w, s.h, kOutW, kOutH, c.InFeatureCreateFlags, (unsigned)r);
            if (NVSDK_NGX_FAILED(r)) { s.sr = nullptr; return false; }
            s.srKey = key; in.reset = true;
        }
        NVSDK_NGX_D3D12_DLSS_Eval_Params e = f4dlss::SrEval(in);
        Transition(outTex.Get(), kRead, kWrite); r = NGX_D3D12_EVALUATE_DLSS_EXT(list.Get(), s.sr, ngx, &e); Transition(outTex.Get(), kWrite, kRead);
        Mark("super resolution");
    }
    const bool wasTiming = timing;
    if (wasTiming) list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, queryCount, queryBuffer.Get(), 0);
    timing = false; Run();
    if (wasTiming) {
        UINT64 freq = 0; queue->GetTimestampFrequency(&freq); UINT64* t = nullptr; Check(queryBuffer->Map(0, nullptr, reinterpret_cast<void**>(&t)), "map queries");
        double cat[4] = {};
        for (UINT i = 1; i < queryCount; ++i) { const std::string& p = queryNames[i - 1]; const double ms = (double)(t[i] - t[i - 1]) * 1000.0 / (double)freq;
            if (p.find("temporal") != std::string::npos || p.find("atrous") != std::string::npos || p == "gi upsample") cat[1] += ms;
            else if (p == "rr guides") cat[2] += ms; else if (p == "ray reconstruction" || p == "super resolution") cat[3] += ms; else if (p.compare(0, 6, "(test)")) cat[0] += ms; }
        const double total = cat[0] + cat[1] + cat[2] + cat[3];
        for (int k = 0; k < 4; ++k) catSum[k] += cat[k];
        if (!timedFrames || total < totalMin) { totalMin = total; memcpy(catMin, cat, sizeof cat); }
        queryBuffer->Unmap(0, nullptr); ++timedFrames; queryCount = 0; timing = true;
    }
    if (NVSDK_NGX_FAILED(r)) { printf("FAILED: evaluate (%s): 0x%08x\n", m.name, (unsigned)r); return false; }
    return true;
}

// The upscaler's output in display space, on the CPU. (The tone-mapped variant's output is in display space already.)
static Img Display(Size& any, const Mode& m)
{
    if (m.toneMapFirst) return ReadBack(outTex.Get());
    rtp::Frame f; f.c.size[0] = (float)kOutW; f.c.size[1] = (float)kOutH; f.c.invSize[0] = 1.0f / kOutW; f.c.invSize[1] = 1.0f / kOutH;
    rtp::Passes& p = gOutPasses ? *gOutPasses : any.p; p.Bind(list.Get(), f);
    ID3D12Resource* in[6] = { nullptr, nullptr, outTex.Get() }; ID3D12Resource* out[3] = { outDisplay.Get() };
    Transition(out[0], kRead, kWrite); p.Custom(list.Get(), psoTonemap.Get(), "(test) display", kOutW, kOutH, in, out, 0, gLight, false); Transition(out[0], kWrite, kRead);
    return ReadBack(outDisplay.Get());
}

// The converged picture at output size, in display space: `frames` frames of `spp` rays a pixel, each at another
// position inside the pixel, summed in linear light.
static Img Reference(Size& full, const Camera& cam, V3 barShift, int frames, UINT spp)
{
    Mode m = kRr; m.spp = spp; m.name = "reference";
    for (int i = 0; i < frames; ++i) {
        float sx, sy; f4dlss::Halton23((UINT)i, &sx, &sy);
        Trace(full, cam, cam, sx, sy, m, barShift, barShift);
        ID3D12Resource* in[6] = { nullptr, nullptr, full.color.Get() }; ID3D12Resource* out[3] = { accumTex.Get() };
        Transition(out[0], kRead, kWrite); full.p.Custom(list.Get(), psoAccumulate.Get(), "(test) sum", kOutW, kOutH, in, out, (UINT)i, 0, false); Transition(out[0], kWrite, kRead);
        Run();
    }
    rtp::Frame f; f.c.size[0] = (float)kOutW; f.c.size[1] = (float)kOutH; f.c.invSize[0] = 1.0f / kOutW; f.c.invSize[1] = 1.0f / kOutH;
    full.p.Bind(list.Get(), f);
    { ID3D12Resource* in[6] = { nullptr, nullptr, accumTex.Get() }; ID3D12Resource* out[3] = { refTex.Get() };
      Transition(out[0], kRead, kWrite); full.p.Custom(list.Get(), psoResolve.Get(), "(test) resolve", kOutW, kOutH, in, out, 0, 0, false); Transition(out[0], kWrite, kRead); }
    { ID3D12Resource* in[6] = { nullptr, nullptr, refTex.Get() }; ID3D12Resource* out[3] = { outDisplay.Get() };
      Transition(out[0], kRead, kWrite); full.p.Custom(list.Get(), psoTonemap.Get(), "(test) display", kOutW, kOutH, in, out, 0, gLight, false); Transition(out[0], kWrite, kRead); }
    return ReadBack(outDisplay.Get());
}

// Differences in display space, in grey levels of 255, over the whole picture or the pixels of a mask.
struct Diff { double mae, psnr, p99; long n; };
typedef std::vector<unsigned char> Mask;
// Edges of a picture: where it changes by more than 16 grey levels between a pixel's neighbours, left to right or up to down.
static Mask EdgeMask(const Img& ref)
{
    Mask m((size_t)ref.w * ref.h, 0);
    for (int y = 1; y + 1 < ref.h; ++y) for (int x = 1; x + 1 < ref.w; ++x) { float g = 0;
        for (int k = 0; k < 3; ++k) g = (std::max)(g, (std::max)(std::fabs(ref.at(x + 1, y)[k] - ref.at(x - 1, y)[k]), std::fabs(ref.at(x, y + 1)[k] - ref.at(x, y - 1)[k])));
        m[(size_t)y * ref.w + x] = g > 16.0f / 255; }
    return m;
}
static Mask ChangedMask(const Img& a, const Img& b)
{
    Mask m((size_t)a.w * a.h, 0);
    for (int y = 0; y < a.h; ++y) for (int x = 0; x < a.w; ++x) { const float* u = a.at(x, y); const float* v = b.at(x, y); m[(size_t)y * a.w + x] = std::fabs(u[0] - v[0]) + std::fabs(u[1] - v[1]) + std::fabs(u[2] - v[2]) > 3 * 4.0f / 255; }
    return m;
}
static Diff Compare(const Img& a, const Img& ref, const Mask* mask = nullptr)
{
    double sum = 0, sq = 0; long n = 0; std::vector<unsigned> hist(2560, 0);
    for (int y = 0; y < ref.h; ++y) for (int x = 0; x < ref.w; ++x) {
        const float* p = a.at(x, y); const float* q = ref.at(x, y);
        if (mask && !(*mask)[(size_t)y * ref.w + x]) continue;
        double e = 0; for (int k = 0; k < 3; ++k) { const double d = ((double)p[k] - q[k]) * 255; e += std::fabs(d); sq += d * d; }
        e /= 3; sum += e; ++n; ++hist[(size_t)(std::min)(e * 10, 2559.0)];
    }
    Diff d = {}; d.n = n; if (!n) return d;
    d.mae = sum / n; d.psnr = sq > 0 ? 10 * std::log10(255.0 * 255.0 / (sq / (3.0 * n))) : 99;
    long run = 0; for (size_t i = 0; i < hist.size(); ++i) { run += hist[i]; if (run >= (long)(0.99 * n)) { d.p99 = i / 10.0; break; } }
    return d;
}

struct Result { Diff still1, still8, still64, stillEdges, flicker, camera, cameraEdges, object, objectArea; double ms[4] = {}, msMin[4] = {}; bool ok = true; };
static void JitterOf(const Size& s, const Mode& m, UINT frame, float* sx, float* sy) { f4dlss::Halton23(frame % f4dlss::JitterPhases(s.w, kOutW, m.rayReconstruction), sx, sy); }

static const V3 kBarEnd = { 96, 0, 0 };
static Camera CameraAt(float x) { Camera c; c.eye = { x, -700, 380 }; c.target = { 0, 0, 110 }; c.Update(); return c; }

struct Refs { Img still, camera, object; Mask stillEdges, cameraEdges, moved; };
static Result RunMode(Size& s, const Mode& m, const Refs& ref, const std::string& out, const char* tag, bool quick)
{
    Result r; Img prevImg, img; float sx, sy; UINT n = 0; char name[160];
    printf("  %s\n", m.name);
    // 1. standing still: from nothing, 64 frames
    Camera cam = CameraAt(0); s.p.ResetHistory();
    for (int i = 1; i <= 64 && r.ok; ++i) {
        JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, i == 1);
        if (!r.ok) break;
        if (i == 1) r.still1 = Compare(Display(s, m), ref.still);
        if (i == 8) r.still8 = Compare(Display(s, m), ref.still);
        if (i == 63) prevImg = Display(s, m);
        if (i == 64) { img = Display(s, m); r.still64 = Compare(img, ref.still); r.stillEdges = Compare(img, ref.still, &ref.stillEdges); r.flicker = Compare(img, prevImg); }
    }
    if (!r.ok) return r;
    snprintf(name, sizeof name, "%s%s_still.png", out.c_str(), tag); SavePng(name, img, 2);
    // GPU time, 30 frames of the same
    timedFrames = 0; memset(catSum, 0, sizeof catSum); timing = true;
    for (int i = 0; i < 30 && r.ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, false); }
    timing = false;
    for (int k = 0; k < 4; ++k) { r.ms[k] = catSum[k] / (std::max)(timedFrames, 1); r.msMin[k] = catMin[k]; }
    if (quick || !r.ok) return r;
    // 2. the camera moves sideways, 2.5 units a frame for 48 frames (about 9 output pixels a frame at the floor's middle); compared on the last moving frame
    { Camera prev = CameraAt(-120);
      for (int i = 0; i < 24 && r.ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, prev, prev, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, prev, sx, sy, m, i == 0); }
      for (int i = 1; i <= 48 && r.ok; ++i) { Camera now = CameraAt(-120 + 2.5f * i); JitterOf(s, m, n++, &sx, &sy); Trace(s, now, prev, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, now, sx, sy, m, false); prev = now; }
      if (!r.ok) return r;
      img = Display(s, m); r.camera = Compare(img, ref.camera); r.cameraEdges = Compare(img, ref.camera, &ref.cameraEdges); snprintf(name, sizeof name, "%s%s_camera.png", out.c_str(), tag); SavePng(name, img, 2); }
    // 3. the bar moves 3 units a frame for 32 frames, the camera stands; compared on the last moving frame, over the whole picture and where the move changed it
    { for (int i = 0; i < 24 && r.ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, i == 0); }
      V3 was = { 0, 0, 0 };
      for (int i = 1; i <= 32 && r.ok; ++i) { V3 now = kBarEnd * (i / 32.0f); JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, now, was); r.ok = Upscale(s, cam, sx, sy, m, false); was = now; }
      if (!r.ok) return r;
      img = Display(s, m); r.object = Compare(img, ref.object); r.objectArea = Compare(img, ref.object, &ref.moved);
      snprintf(name, sizeof name, "%s%s_object.png", out.c_str(), tag); SavePng(name, img, 2); }
    return r;
}

#include "rr_test_specks.inl"
#include "rr_test_spec.inl"

int main(int argc, char** argv)
{
    std::string out = ".local\\rr_test"; bool quick = false, specks = false, spec = false;
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-quick")) quick = true; else if (!strcmp(argv[i], "-specks")) specks = true; else if (!strcmp(argv[i], "-today")) gToday = true; else if (!strcmp(argv[i], "-spec")) spec = true; else if (!strcmp(argv[i], "-k") && i + 1 < argc) gSplitK = (float)atof(argv[++i]); else if (!strcmp(argv[i], "-rank") && i + 1 < argc) gSplitRank = atoi(argv[++i]); else if (!strcmp(argv[i], "-where") && i + 1 < argc) gSplitWhere = atoi(argv[++i]); else out = argv[i]; }
    CreateDirectoryA(".local", nullptr); CreateDirectoryA(out.c_str(), nullptr); out += "\\"; setvbuf(stdout, nullptr, _IONBF, 0);
    W = kOutW; H = kOutH; RW = W; RH = H;   // (rt_test's camera takes its aspect ratio from the rendered rectangle, RW x RH)
    {   // the adapter whose name contains N11_TEST_ADAPTER (default NVIDIA)
        char want[64] = "NVIDIA"; GetEnvironmentVariableA("N11_TEST_ADAPTER", want, sizeof want); wchar_t wide[64]; MultiByteToWideChar(CP_ACP, 0, want, -1, wide, 64);
        ComPtr<IDXGIFactory6> factory; Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory"); ComPtr<IDXGIAdapter1> adapter, pick;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) { DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d); if (wcsstr(d.Description, wide)) { pick = adapter; printf("adapter: %ls\n", d.Description); break; } }
        if (!pick) { printf("FAILED: no adapter named %s\n", want); return 2; }
        Check(D3D12CreateDevice(pick.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&dev)), "device");
        D3D12_COMMAND_QUEUE_DESC q = {}; Check(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "queue");
        Check(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)), "allocator");
        Check(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
        Check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence"); fenceEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    {   // NGX as f4rhi initialises it: a project id of our own, the "custom engine" type; its logs go to the output folder
        wchar_t dir[MAX_PATH]; MultiByteToWideChar(CP_ACP, 0, out.c_str(), -1, dir, MAX_PATH);
        NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID("7d1c2b7e-6a54-4e0f-9b0e-f4a1c0de0001", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.1", dir, dev.Get());
        if (NVSDK_NGX_FAILED(r)) { printf("FAILED: NGX init 0x%08x\n", (unsigned)r); return 3; }
        if (NVSDK_NGX_FAILED(r = NVSDK_NGX_D3D12_GetCapabilityParameters(&ngx)) || !ngx) { printf("FAILED: NGX capability parameters 0x%08x\n", (unsigned)r); return 3; }
        int sr = 0; ngx->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &sr); printf("DLSS Super Resolution available: %d\n", sr);
        if (!sr) { printf("FAILED: DLSS Super Resolution is not available (nvngx_dlss.dll beside the executable?)\n"); return 3; }
        for (int rr = 0; rr < 2; ++rr) for (NVSDK_NGX_PerfQuality_Value v : { NVSDK_NGX_PerfQuality_Value_DLAA, NVSDK_NGX_PerfQuality_Value_MaxQuality, NVSDK_NGX_PerfQuality_Value_Balanced, NVSDK_NGX_PerfQuality_Value_MaxPerf }) {
            unsigned w = 0, h = 0, a, b, c, d; float sh;
            const NVSDK_NGX_Result q = rr ? NGX_DLSSD_GET_OPTIMAL_SETTINGS(ngx, kOutW, kOutH, v, &w, &h, &a, &b, &c, &d, &sh) : NGX_DLSS_GET_OPTIMAL_SETTINGS(ngx, kOutW, kOutH, v, &w, &h, &a, &b, &c, &d, &sh);
            printf("    %s, quality value %d: renders %ux%u for %ux%u (0x%08x)\n", rr ? "Ray Reconstruction" : "Super Resolution", (int)v, w, h, kOutW, kOutH, (unsigned)q); }
    }
    {
        D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 64; Check(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&queryHeap)), "query heap");
        queryBuffer = Buffer(64 * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    BuildScene();
    ComPtr<ID3D12Resource> cardTex, floorTex;
    {   // rt_test's two textures: the card with round holes, the floor's soft checker
        const UINT S = 64; std::vector<unsigned char> card(S * S * 4), floor(S * S * 4);
        for (UINT y = 0; y < S; ++y) for (UINT x = 0; x < S; ++x) { float cx = (x % 16) - 7.5f, cy = (y % 16) - 7.5f; bool hole = cx * cx + cy * cy < 5.5f * 5.5f;
            unsigned char* c = &card[(y * S + x) * 4]; c[0] = 190; c[1] = 170; c[2] = 120; c[3] = hole ? 0 : 255;
            unsigned char* f = &floor[(y * S + x) * 4]; unsigned char v = ((x / 8 + y / 8) & 1) ? 190 : 150; f[0] = f[1] = f[2] = v; f[3] = 255; }
        cardTex = MakeTexture(card, S); floorTex = MakeTexture(floor, S); Run();
    }
    static Size quality, native;   // 2560 x 1440 and 3840 x 2160
    MakeSize(quality, 2560, 1440, cardTex.Get(), floorTex.Get()); MakeSize(native, kOutW, kOutH, cardTex.Get(), floorTex.Get());
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = native.p.RootSignature();
        auto make = [&](const unsigned char* code, size_t size, ComPtr<ID3D12PipelineState>& pso, const char* what) { d.CS.pShaderBytecode = code; d.CS.BytecodeLength = size; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)), what); };
        make(kRrTestGbufferCs, sizeof kRrTestGbufferCs, psoGb, "g-buffer pipeline"); make(kRrTestMaterialCs, sizeof kRrTestMaterialCs, psoGbMaterial, "material pipeline");
        make(kRtTestCompositeCs, sizeof kRtTestCompositeCs, psoComposite, "composite pipeline"); make(kRrTestTonemapCs, sizeof kRrTestTonemapCs, psoTonemap, "tone map pipeline");
        make(kRrTestSpecAddCs, sizeof kRrTestSpecAddCs, psoSpecAdd, "reflection stand-in pipeline"); make(kRrTestAccumulateCs, sizeof kRrTestAccumulateCs, psoAccumulate, "sum pipeline"); make(kRrTestResolveCs, sizeof kRrTestResolveCs, psoResolve, "resolve pipeline");
    }
    const D3D12_RESOURCE_FLAGS ua = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    outTex = Texture(kOutW, kOutH, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead); outDisplay = Texture(kOutW, kOutH, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);
    accumTex = Texture(kOutW, kOutH, DXGI_FORMAT_R32G32B32A32_FLOAT, ua, kRead); refTex = Texture(kOutW, kOutH, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);

    if (specks) { const int f = SpeckTest(quality, native, out); NVSDK_NGX_D3D12_Shutdown1(dev.Get()); return f ? 1 : 0; }
    if (spec) { const int f = SpecTest(quality, out); NVSDK_NGX_D3D12_Shutdown1(dev.Get()); return f ? 1 : 0; }

    // ---- references ------------------------------------------------------------------------------------------------
    const int refFrames = quick ? 32 : 256; const UINT refSpp = 64;
    printf("\nreference at %ux%u: %d frames x %u shadow and %u indirect rays a pixel, each frame at another position in the pixel\n", kOutW, kOutH, refFrames, refSpp, refSpp);
    Refs ref; ref.still = Reference(native, CameraAt(0), { 0, 0, 0 }, refFrames, refSpp); SavePng(out + "reference_still.png", ref.still, 2); ref.stillEdges = EdgeMask(ref.still);
    Img& refStill = ref.still; Img& refCamera = ref.camera; Img& refObject = ref.object;
    { Img again = Reference(native, CameraAt(0), { 0, 0, 0 }, refFrames / 2, refSpp); Diff d = Compare(again, refStill);
      printf("    the reference against one of half as many frames: %.3f grey levels mean, %.1f dB (what is left of its own noise)\n", d.mae, d.psnr);
      Expect(d.mae < 0.5, "the reference has converged: half as many samples differ by %.3f grey levels (< 0.5)", d.mae); }
    if (!quick) { refCamera = Reference(native, CameraAt(-120 + 2.5f * 48), { 0, 0, 0 }, refFrames, refSpp); refObject = Reference(native, CameraAt(0), kBarEnd, refFrames, refSpp);
        SavePng(out + "reference_camera.png", refCamera, 2); SavePng(out + "reference_object.png", refObject, 2); ref.cameraEdges = EdgeMask(refCamera); ref.moved = ChangedMask(refStill, refObject); }
    { long e = 0, mv = 0; for (unsigned char v : ref.stillEdges) e += v; for (unsigned char v : ref.moved) mv += v; printf("    edge pixels of the still reference: %ld (%.2f %%); pixels the bar's move changes: %ld (%.2f %%)\n", e, 100.0 * e / ((double)kOutW * kOutH), mv, 100.0 * mv / ((double)kOutW * kOutH)); }

    // ---- which way round NGX wants the jitter: Super Resolution on the denoised picture, still, both signs -----------
    printf("\njitter sign (own denoiser + Super Resolution, 2560x1440 -> 3840x2160, 48 still frames; NGX offset = sign x the sample's offset from the pixel centre):\n");
    { double err[2]; for (int k = 0; k < 2; ++k) { jitterSign = k ? 1.0f : -1.0f; quality.p.ResetHistory(); bool ok = true; float sx, sy; Camera cam = CameraAt(0);
          for (int i = 0; i < 48 && ok; ++i) { JitterOf(quality, kOwnSr, (UINT)i, &sx, &sy); Trace(quality, cam, cam, sx, sy, kOwnSr, { 0, 0, 0 }, { 0, 0, 0 }); ok = Upscale(quality, cam, sx, sy, kOwnSr, i == 0); }
          if (!ok) { printf("FAILED: Super Resolution\n"); return 3; }
          Img a = Display(quality, kOwnSr); JitterOf(quality, kOwnSr, 48, &sx, &sy); Trace(quality, cam, cam, sx, sy, kOwnSr, { 0, 0, 0 }, { 0, 0, 0 }); Upscale(quality, cam, sx, sy, kOwnSr, false); Img b = Display(quality, kOwnSr);
          Diff d = Compare(a, refStill), e = Compare(a, refStill, &ref.stillEdges), fl = Compare(b, a, &ref.stillEdges); err[k] = e.mae;
          printf("    sign %+.0f: %.3f grey levels mean over the picture, %.3f on edges, %.3f change from one frame to the next on edges\n", jitterSign, d.mae, e.mae, fl.mae); }
      jitterSign = err[0] <= err[1] ? -1.0f : 1.0f;
      Expect(std::fabs(err[0] - err[1]) > 0.02 * (std::min)(err[0], err[1]), "the two jitter signs can be told apart on edges (%.3f against %.3f); used from here on: %+.0f", err[0], err[1], jitterSign); }

    // ---- the pipelines -----------------------------------------------------------------------------------------------
    enum { kModes = 7 }; struct Row { const char* size; const Mode* m; Result r; }; std::vector<Row> rows;
    Size* sizes[2] = { &quality, &native }; const char* sizeNames[2] = { "2560x1440 -> 3840x2160", "3840x2160 -> 3840x2160" };
    for (int si = 0; si < 2; ++si) {
        printf("\n%s\n", sizeNames[si]);
        const Mode* modes[kModes] = { &kOwnSr, &kRawSr, &kRr, &kRrHalf, &kRrLdr, &kRrInv, &kRrHue };
        for (int mi = 0; mi < kModes; ++mi) { char tag[64]; snprintf(tag, sizeof tag, "%s_%d", si ? "native" : "quality", mi);
            Row row = { sizeNames[si], modes[mi], RunMode(*sizes[si], *modes[mi], ref, out, tag, quick) };
            Expect(row.r.ok, "%s, %s: every evaluate succeeded", sizeNames[si], modes[mi]->name); rows.push_back(row); }
        if (sizes[si]->sr) { NVSDK_NGX_D3D12_ReleaseFeature(sizes[si]->sr); sizes[si]->sr = nullptr; }
        printf("    Ray Reconstruction feature memory by NGX's count: %.0f MB\n", sizes[si]->rr.VramBytes() / 1048576.0);
        sizes[si]->rr.Release();
    }

    printf("\nerror against the reference in display space, grey levels of 255 (mean | 99th percentile | PSNR dB)\n");
    printf("%-23s %-22s %-22s %-22s %-22s %-22s %-8s %-22s %-22s %-22s %-22s\n", "", "", "still, frame 1", "still, frame 8", "still, frame 64", "  on edges", "flicker", "camera moving", "  on edges", "object moving", "  where it moved");
    for (const Row& w : rows) { const Result& r = w.r; auto cell = [](const Diff& d) { static char b[16][40]; static int k = 0; char* s = b[k++ & 15]; snprintf(s, 40, "%5.2f | %5.1f | %4.1f", d.mae, d.p99, d.psnr); return s; };
        printf("%-23s %-22s %-22s %-22s %-22s %-22s %-8.3f %-22s %-22s %-22s %-22s\n", w.size, w.m->name, cell(r.still1), cell(r.still8), cell(r.still64), cell(r.stillEdges), r.flicker.mae, cell(r.camera), cell(r.cameraEdges), cell(r.object), cell(r.objectArea)); }
    printf("\nGPU time a frame, ms (timestamp queries over 30 still frames: the mean, and the frame with the smallest total, which is the nearer to an idle card when other programs share it; the stand-in G-buffer and composite are not counted)\n");
    printf("%-23s %-22s %8s %8s %8s %8s %8s   | %8s %8s %8s %8s %8s\n", "", "", "traces", "denoise", "guides", "upscale", "total", "traces", "denoise", "guides", "upscale", "least");
    for (const Row& w : rows) { const Result& r = w.r; printf("%-23s %-22s %8.2f %8.2f %8.2f %8.2f %8.2f   | %8.2f %8.2f %8.2f %8.2f %8.2f\n", w.size, w.m->name, r.ms[0], r.ms[1], r.ms[2], r.ms[3], r.ms[0] + r.ms[1] + r.ms[2] + r.ms[3],
        r.msMin[0], r.msMin[1], r.msMin[2], r.msMin[3], r.msMin[0] + r.msMin[1] + r.msMin[2] + r.msMin[3]); }

    // what must hold whatever the numbers are: the denoising model does denoise
    for (int si = 0; si < 2; ++si) { const Result& raw = rows[si * kModes + 1].r, &rr = rows[si * kModes + 2].r;
        Expect(rr.ok && raw.ok && rr.still64.mae < raw.still64.mae, "%s: Ray Reconstruction is nearer the reference than the same raw traces through Super Resolution (%.2f against %.2f)", sizeNames[si], rr.still64.mae, raw.still64.mae); }
    printf("\n%d check(s) failed\n", failures);
    NVSDK_NGX_D3D12_Shutdown1(dev.Get());
    return failures ? 1 : 0;
}
