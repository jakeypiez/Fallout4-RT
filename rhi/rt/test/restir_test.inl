// The ReSTIR GI part of rt_test (rhi\rt\rt_restir_gi.*; docs\port\rt_restir_gi.md). Included by rt_test.cpp just
// before main, so it uses that file's scene, camera, pictures and checks. Old pass = rtp::Passes::Gi, new = rtp::RestirGi,
// both against many-ray references made with the old pass's trace (32 rays x 64 frames, every light of a cell, no
// denoiser), all on the half-resolution trace grid:
//   still camera in the open box and the interior; a moving camera; no history at all (a cut, a disocclusion);
//   a lamp behind a thin wall; a lamp switched off and a door closed (frames to forget); corners (bias);
//   render scale 0.667 with a jittered projection; the peel-back switches and the debug views; the furnace;
//   GPU time of both in the interior and in a third, heavy scene (a street of 1.3 million triangles).
#include "../rt_restir_gi.h"
#include "restir_test_gbuffer_cs.h"

static rtp::RestirGi restir; static ComPtr<ID3D12PipelineState> psoGbufferJitter;
struct RView { float scale = 1; float jitter[2] = { 0, 0 }; bool tell = true; bool constants = false; };   // constants: the frame is handed over in rtp::Constants' convention (clipToWorld with the jitter in, RestirView::clipHasJitter), as f4rhi does
static bool gRestirNrd = false;   // RFrame runs Passes::Begin (NRD's guides and camera) around the indirect pass and NRD denoises it (RestirNrdTable)   // tell: RestirGi is given the jitter (false: it is left to think there is none)

// ---- the heavy scene (scene 2), 20000 units along x: rolling ground of 36 tiles x 28800 triangles, 2000 buildings,
// 20000 pieces of clutter, 64 lamps along a street. Only for timing with rays that cost something and for one error figure.
static const float kHx = 20000, kWx = 30000; static size_t iHeavy0 = 0;
static float HeavyHeight(float x, float y) { return 12 * std::sin(x * 0.011f) * std::cos(y * 0.013f) + 5 * std::sin(x * 0.071f + y * 0.053f) + 2 * std::sin(x * 0.31f) * std::sin(y * 0.29f); }
static void RestirSceneObjects()
{
    {   // scene 3: a room 800 x 1400 x 300 with a wall 8 thick down its middle from the far end to 400 short of the near
        // one, seen end-on from the near end, so both of its sides and the floor and ceiling either side are in the picture
        auto box = [](float r, float g, float b, float x0, float x1, float y0, float y1, float z0, float z1) { Object& o = Add(r, g, b); o.scene = 3; Box(o, { kWx + (x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2 }, { (x1 - x0) / 2, 0, 0 }, { 0, (y1 - y0) / 2, 0 }, { 0, 0, (z1 - z0) / 2 }); };
        box(0.7f, 0.7f, 0.7f, -420, 420, -620, 820, -20, 0); box(0.7f, 0.7f, 0.7f, -420, 420, -620, 820, 300, 320);
        box(0.7f, 0.7f, 0.7f, -420, -400, -620, 820, 0, 300); box(0.7f, 0.7f, 0.7f, 400, 420, -620, 820, 0, 300);
        box(0.7f, 0.7f, 0.7f, -420, 420, -620, -600, 0, 300); box(0.7f, 0.7f, 0.7f, -420, 420, 800, 820, 0, 300);
        box(0.75f, 0.75f, 0.75f, -4, 4, -200, 800, 0, 300);
    }
    iHeavy0 = objects.size(); unsigned seed = 4242; auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
    const int tiles = 6, quads = 120; const float tile = 1000, q = tile / quads;
    for (int ty = 0; ty < tiles; ++ty) for (int tx = 0; tx < tiles; ++tx) {
        Object& o = Add(0.42f + 0.06f * ((tx + ty) & 1), 0.40f, 0.36f); o.scene = 2; const float x0 = kHx + (tx - tiles / 2) * tile, y0 = (ty - tiles / 2) * tile;
        for (int j = 0; j < quads; ++j) for (int i = 0; i < quads; ++i) { const float xa = x0 + i * q, xb = xa + q, ya = y0 + j * q, yb = ya + q;
            Quad(o, { xa, ya, HeavyHeight(xa, ya) }, { xb, ya, HeavyHeight(xb, ya) }, { xb, yb, HeavyHeight(xb, yb) }, { xa, yb, HeavyHeight(xa, yb) }); }
    }
    static const float tint[8][3] = { { 0.55f, 0.50f, 0.45f }, { 0.60f, 0.30f, 0.22f }, { 0.35f, 0.38f, 0.45f }, { 0.70f, 0.68f, 0.60f }, { 0.30f, 0.42f, 0.30f }, { 0.50f, 0.50f, 0.52f }, { 0.65f, 0.55f, 0.35f }, { 0.25f, 0.25f, 0.28f } };
    for (int k = 0; k < 8; ++k) {   // buildings either side of a street 240 wide along y
        Object& o = Add(tint[k][0], tint[k][1], tint[k][2]); o.scene = 2;
        for (int b = 0; b < 250; ++b) { const float side = rnd() < 0.5f ? -1.0f : 1.0f, wx = 60 + rnd() * 140, wy = 60 + rnd() * 140, hz = 150 + rnd() * rnd() * 1200;
            const float cx = kHx + side * (120 + wx + rnd() * 2600), cy = -2900 + rnd() * 5800;
            Box(o, { cx, cy, hz - 30 }, { wx, 0, 0 }, { 0, wy, 0 }, { 0, 0, hz }); }
        if (k == 6) { o.inst.emissive[0] = 0.25f; o.inst.emissive[1] = 0.2f; o.inst.emissive[2] = 0.1f; }
    }
    for (int k = 0; k < 8; ++k) {   // clutter on the ground, street included
        Object& o = Add(tint[7 - k][0], tint[7 - k][1], tint[7 - k][2]); o.scene = 2;
        for (int b = 0; b < 2500; ++b) { const float cx = kHx - 1500 + rnd() * 3000, cy = -2900 + rnd() * 5800, sx = 4 + rnd() * 26, sy = 4 + rnd() * 26, sz = 4 + rnd() * 30; const float a = rnd() * 3.14159f;
            Box(o, { cx, cy, HeavyHeight(cx, cy) + sz * 0.6f }, { sx * std::cos(a), sx * std::sin(a), 0 }, { -sy * std::sin(a), sy * std::cos(a), 0 }, { 0, 0, sz }); }
    }
}
static std::vector<rtp::Light> HeavyLights()
{
    std::vector<rtp::Light> l; unsigned seed = 99; auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
    for (int i = 0; i < 64; ++i) { const float h = rnd(); l.push_back(PointLight({ kHx - 110 + 220 * (float)(i & 1), -2800 + i * 88.0f, 140 + rnd() * 60 }, 520, 3.0f * (0.7f + 0.6f * h), 2.6f, 2.0f * (1.3f - 0.6f * h))); }
    return l;
}
static Camera HeavyCamera() { Camera c; c.fov = 60; c.eye = { kHx + 20, -2500, 170 }; c.target = { kHx - 10, 0, 230 }; c.Update(); return c; }
static size_t HeavyTriangles() { size_t n = 0; for (size_t i = iHeavy0; i < objects.size(); ++i) if (objects[i].scene == 2) n += objects[i].idx.size() / 3; return n; }

// ---- a frame with either pass ------------------------------------------------------------------------------------------
// As rt_test.cpp's Frame(), with: the picture in the top-left `scale` of the targets, a jittered G-buffer, and the
// indirect light from the old pass (Passes::Begin, Gi, End) or from RestirGi::Render. No shadows, no composite.
static void RFrame(const Camera& cam, const Camera& prev, const Opt& o, bool useRestir, const RView& rv = RView())
{
    BuildTlas(o.barShift, o.scene);
    rtp::Frame f; f.depth = gDepth.Get(); f.normal = gNormal.Get(); f.motion = gMotion.Get();
    f.tlas = tlas->GetGPUVirtualAddress(); f.instances = instBuffer->GetGPUVirtualAddress(); f.triAttr = attrBuffer->GetGPUVirtualAddress(); f.lights = lightBuffer->GetGPUVirtualAddress(); f.lightGrid = gridBuffer->GetGPUVirtualAddress(); f.lit = gLit.Get();
    rtp::Constants& c = f.c;
    for (int i = 0; i < 16; ++i) { c.clipToWorld[i] = (float)cam.clipToWorld[i]; c.worldToPrevClip[i] = (float)prev.worldToClip[i]; c.viewToWorld[i] = cam.viewToWorld[i]; }
    memcpy(c.cameraPos, &cam.eye, 12); memcpy(c.prevCameraPos, &prev.eye, 12); c.depthMin = kDepthMin; c.frame = frameIndex++;
    memcpy(c.toSun, &o.toSun, 12); c.sunTanRadius = std::tan(kSunRadius);
    c.sunColor[0] = 3.0f; c.sunColor[1] = 2.8f; c.sunColor[2] = 2.5f; c.flags = o.flags & ~rtp::FLAG_LIT;
    const float ambT[4] = { 0.25f, 0.32f, 0.45f, 1 }, ambZ[4] = { 0.10f, 0.12f, 0.15f, 0 }; memcpy(c.ambT, ambT, 16); memcpy(c.ambZ, ambZ, 16);
    if (o.furnace) { c.ambT[0] = c.ambT[1] = c.ambT[2] = 1; c.ambZ[0] = c.ambZ[1] = c.ambZ[2] = 0; c.flags &= ~rtp::FLAG_SUN; }
    const float rw = std::floor(RW * rv.scale), rh = std::floor(RH * rv.scale);   // (RW, RH: rt_test's rendered rectangle; W, H the targets)
    c.size[0] = rw; c.size[1] = rh; c.invSize[0] = 1 / rw; c.invSize[1] = 1 / rh;
    c.shadowSpp = o.shadowSpp; c.giSpp = o.giSpp; c.lightCount = (std::min)(o.lights, lightsSet); c.rayBias = 1.0f;
    c.giRayLength = 1e5f; c.giClamp = 50; c.offscreenBounce = o.floorShare; c.shadowRayLength = 1e5f;
    memcpy(c.gridMin, gridConstants.gridMin, sizeof c.gridMin); c.gridInvCell = gridConstants.gridInvCell; memcpy(c.gridDim, gridConstants.gridDim, sizeof c.gridDim);
    if (c.lightCount != lightsSet) c.gridDim[0] = c.gridDim[1] = c.gridDim[2] = 0;
    c.tableTex = 2; c.litScale = 3; c.biasGrow = 0.002f; c.biasMax = 4; c.lightEven = 0.25f;
    c.ambX[3] = o.barShift.x - o.barWas.x; c.ambY[3] = o.barShift.y - o.barWas.y; c.ambZ[3] = o.barShift.z - o.barWas.z;
    passes.settings.denoise = o.denoise; restir.settings.denoise = o.denoise; if (!restir.mark) restir.mark = passes.mark;

    // the G-buffer, drawn through the jittered projection: clip x, y shifted by (-2 jx / w, +2 jy / h)
    c.pathBounces = gPathBounces; c.pathGain = gPathGain; c.pathGo = gPathGo;
    BounceAttach(f);
    rtp::Frame fj = f; { const float dx = -2 * rv.jitter[0] / rw, dy = 2 * rv.jitter[1] / rh; for (int r = 0; r < 4; ++r) fj.c.clipToWorld[r * 4 + 3] += c.clipToWorld[r * 4] * dx + c.clipToWorld[r * 4 + 1] * dy; }
    passes.Bind(list.Get(), fj);
    ID3D12Resource* g[3] = { gDepth.Get(), gNormal.Get(), gMotion.Get() }; ID3D12Resource* none[6] = {};
    for (ID3D12Resource* r : g) Transition(r, kRead, kWrite);
    UINT ju[2]; memcpy(ju, rv.jitter, 8);
    passes.Custom(list.Get(), psoGbufferJitter.Get(), "(test) g-buffer", (UINT)rw, (UINT)rh, none, g, ju[0], ju[1], false);
    for (ID3D12Resource* r : g) Transition(r, kWrite, kRead);
    if (timing && queryCount == 0) { list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.clear(); }
    // fc: the frame as f4rhi hands it over (rtp::Constants' convention: the jitter in clipToWorld and beside it)
    static float prevJitter[2] = { 0, 0 }; rtp::Frame fc = fj; memcpy(fc.c.jitter, rv.jitter, 8); memcpy(fc.c.prevJitter, prevJitter, 8); memcpy(prevJitter, rv.jitter, 8);
    passes.settings.nrdGi = gRestirNrd; passes.settings.nrdShadow = false;
    if (useRestir) {
        rtp::RestirView v; if (rv.tell) { v.jitter[0] = rv.jitter[0]; v.jitter[1] = rv.jitter[1]; }
        if (gRestirNrd) passes.Begin(list.Get(), fc);   // NRD's guides and camera; RestirGi::denoiser (RestirInit) then calls Passes::NrdRadiance
        BounceUpdate(gRestirNrd ? fc : f, gRestirNrd);
        if (rv.constants || gRestirNrd) { v.clipHasJitter = true; restir.Render(list.Get(), fc, v); } else restir.Render(list.Get(), f, v);
        if (gRestirNrd) passes.End(list.Get());
    }
    else { passes.Begin(list.Get(), gRestirNrd ? fc : f); BounceUpdate(f, true); passes.Gi(list.Get()); passes.End(list.Get()); }
    const bool wasTiming = timing;
    if (wasTiming) list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, queryCount, queryBuffer.Get(), 0);
    Run();
    if (wasTiming) {
        UINT64 freq = 0; queue->GetTimestampFrequency(&freq); UINT64* t = nullptr; Check(queryBuffer->Map(0, nullptr, reinterpret_cast<void**>(&t)), "map queries");
        for (UINT i = 1; i < queryCount; ++i) { const std::string& n = queryNames[i - 1]; if (!passMs.count(n)) passOrder.push_back(n); passMs[n] += (double)(t[i] - t[i - 1]) * 1000.0 / (double)freq; }
        queryBuffer->Unmap(0, nullptr); ++timedFrames; queryCount = 0;
    }
}
// (Crop: rt_test_scale.inl's, the top-left w x h of a picture)
static int TraceW(const RView& rv) { return ((int)std::floor(RW * rv.scale) + 1) / 2; }
static int TraceH(const RView& rv) { return ((int)std::floor(RH * rv.scale) + 1) / 2; }
static Img RHalf(bool useRestir, const RView& rv = RView()) { return Crop(ReadBack(useRestir ? restir.Half() : passes.GiHalf()), TraceW(rv), TraceH(rv)); }
// the reference: one bounce, 2048 rays a pixel (two 256-ray ones are 0.03 to 0.05 apart, which is the size of what is measured), every light of the cell with its own shadow ray
static Img RRef(const Camera& cam, Opt o, const RView& rvIn = RView(), UINT spp = 32, int frames = 64)
{
    RView rv = rvIn; rv.jitter[0] = rv.jitter[1] = 0; o.denoise = false; o.giSpp = spp; o.flags = (o.flags | rtp::FLAG_ALL_LIGHTS) & ~rtp::FLAG_FEEDBACK; Img sum; frameIndex = 1000;
    for (int i = 0; i < frames; ++i) { RFrame(cam, cam, o, false, rv); Accumulate(sum, RHalf(false, rv)); } Scale(sum, 1.0f / frames); return sum;
}
// `frames` frames of a still view from no history; the picture after the last
static Img RStill(const Camera& cam, const Opt& o, bool useRestir, int frames, const RView& rv = RView())
{
    if (useRestir) restir.ResetHistory(); else passes.ResetHistory(); frameIndex = 5000;
    for (int i = 0; i < frames; ++i) RFrame(cam, cam, o, useRestir, rv);
    return RHalf(useRestir, rv);
}
// mean of a over mean of ref, on the pixels where the reference is darkest (its lowest quarter): creases and corners
static double DarkRatio(const Img& a, const Img& ref)
{
    std::vector<float> l; for (int y = 0; y < ref.h; ++y) for (int x = 0; x < ref.w; ++x) { float v = Lum(ref.at(x, y)); if (v > 0) l.push_back(v); }
    if (l.empty()) return 1; std::nth_element(l.begin(), l.begin() + l.size() / 4, l.end()); const float cut = l[l.size() / 4]; double s = 0, r = 0;
    for (int y = 0; y < ref.h; ++y) for (int x = 0; x < ref.w; ++x) { float v = Lum(ref.at(x, y)); if (v > 0 && v <= cut) { s += Lum(a.at(x, y)); r += v; } }
    return s / r;
}
static double MeanAlpha(const Img& a, const Img* mask = nullptr) { double s = 0; long n = 0; for (int y = 0; y < a.h; ++y) for (int x = 0; x < a.w; ++x) { if (mask && mask->at(x, y)[3] <= 0) continue; s += a.at(x, y)[3]; ++n; } return n ? s / n : 0; }
static double RTime(const Camera& cam, const Opt& o, bool useRestir, int n, double* trace = nullptr)   // ms of the whole indirect pass (the old one's includes the shared prep it needs)
{
    for (int i = 0; i < 10; ++i) RFrame(cam, cam, o, useRestir);
    // each pass's LEAST time over the frames: the card is shared with other work, whose time slices land in the middle of a pass
    std::map<std::string, double> least; std::vector<std::string> order;
    for (int i = 0; i < n; ++i) { passMs.clear(); passOrder.clear(); timedFrames = 0; timing = true; RFrame(cam, cam, o, useRestir); timing = false;
        if (order.empty()) order = passOrder; for (auto& p : passMs) { auto it = least.find(p.first); if (it == least.end() || p.second < it->second) least[p.first] = p.second; } }
    passMs = least; passOrder = order;
    double total = 0; for (auto& p : passMs) total += p.second;
    if (trace) *trace = useRestir ? passMs["gi restir sample"] + passMs["gi restir spatial"] : passMs["gi trace"];
    return total;
}
static void RestirInit()
{
    if (!restir.Init(dev.Get(), W, H, 16)) { printf("FAILED: restir.Init: %s\n", restir.Error()); exit(2); }
    restir.denoiser = [](ID3D12GraphicsCommandList4* l, const rtp::RestirDenoise& io) { return gRestirNrd && passes.NrdRadiance(l, io.noisy, io.dest, io.reset); };   // as f4rhi wires it
    D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = passes.RootSignature();
    d.CS.pShaderBytecode = kRestirTestGbufferCs; d.CS.BytecodeLength = sizeof kRestirTestGbufferCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoGbufferJitter)), "jittered g-buffer pipeline");
    rtp::RestirSettings& s = restir.settings;   // (environment: for trying values)
    if (const char* e = getenv("RT_RG_MAXHISTORY")) s.maxHistory = (UINT)atoi(e); if (const char* e = getenv("RT_RG_SPATIAL")) s.spatialCount = (UINT)atoi(e); if (const char* e = getenv("RT_RG_RADIUS")) s.spatialRadius = (float)atof(e);
    if (const char* e = getenv("RT_RG_VALIDATE")) s.validateEvery = (UINT)atoi(e); if (const char* e = getenv("RT_RG_HISTORY")) s.history = (UINT)atoi(e); if (const char* e = getenv("RT_RG_ATROUS")) s.atrous = (UINT)atoi(e);
    if (const char* e = getenv("RT_RG_SIGMA")) s.sigma = (float)atof(e); if (const char* e = getenv("RT_RG_CLAMP")) s.clampK = (float)atof(e); if (const char* e = getenv("RT_RG_FALLBACK")) s.occludedFallback = atoi(e) != 0;
}
static void RestirMaterials(ID3D12Resource* t0, ID3D12Resource* t1, ID3D12Resource* t2, ID3D12Resource* t3) { restir.SetMaterialTexture(0, t0); restir.SetMaterialTexture(1, t1); restir.SetMaterialTexture(2, t2); restir.SetMaterialTexture(3, t3); }

static void RestirTiming(const Camera& cam)
{
    const rtp::RestirSettings base = restir.settings;
    printf("\nReSTIR GI: GPU time of the whole indirect pass at %ux%u (trace grid %ux%u; each pass's least time over 40 frames):\n", RW, RH, (RW + 1) / 2, (RH + 1) / 2);
    printf("    %-44s %-12s %-12s %-12s %-12s\n", "", "old, 1 ray", "old, 2 rays", "ReSTIR", "ReSTIR, a ray every 2nd frame");
    struct Case { const char* name; Camera c; Opt o; } cases[3];
    cases[0].name = "the open box (9 objects)"; cases[0].c = cam; cases[0].o.flags |= rtp::FLAG_FEEDBACK; cases[0].o.lights = 1;
    cases[1].name = "the interior, 64 lamps"; cases[1].c = InteriorCamera(); cases[1].o.scene = 1; cases[1].o.flags |= rtp::FLAG_FEEDBACK; cases[1].o.lights = 64;
    cases[2].name = "the street"; cases[2].c = HeavyCamera(); cases[2].o.scene = 2; cases[2].o.flags |= rtp::FLAG_FEEDBACK; cases[2].o.lights = 64;
    double newAt[3] = {}, oldAt[3] = {}, halfAt[3] = {}, prep = 0;
    for (int k = 0; k < 3; ++k) {
        Case& cs = cases[k];
        if (k == 0) SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 }); else if (k == 1) SetLights(ManyLights(64), { kIx, 0, 150 }); else SetLights(HeavyLights(), cs.c.eye);
        double tr[4] = {}, ms[4] = {};
        passes.ResetHistory(); ms[0] = RTime(cs.c, cs.o, false, 40, &tr[0]); if (k == 2) prep = passMs["prep"];
        { Opt o2 = cs.o; o2.giSpp = 2; ms[1] = RTime(cs.c, o2, false, 40, &tr[1]); }
        restir.settings = base; restir.ResetHistory(); ms[2] = RTime(cs.c, cs.o, true, 40, &tr[2]);
        std::map<std::string, double> each = passMs; std::vector<std::string> order = passOrder;
        restir.settings.rate = 2; ms[3] = RTime(cs.c, cs.o, true, 40, &tr[3]); restir.settings = base;
        printf("    %-44s %.3f ms     %.3f ms     %.3f ms     %.3f ms      (of which rays: %.3f, %.3f, %.3f, %.3f)\n", cs.name, ms[0], ms[1], ms[2], ms[3], tr[0], tr[1], tr[2], tr[3]);
        if (k == 2) { printf("        ReSTIR's passes in the street:"); for (const std::string& n : order) printf("  %s %.3f", n.c_str() + 10, each[n]); printf("\n"); }
        oldAt[k] = ms[0]; newAt[k] = ms[2]; halfAt[k] = ms[3];
    }
    printf("        (the street: %zu triangles in %zu objects; the old pass's figure includes the full-resolution prep it needs, %.3f ms)\n", HeavyTriangles(), objects.size() - iHeavy0, prep);
    // (the card is shared with whatever else runs, the game included: figures move by a tenth of a millisecond between runs)
    if (RW == 3840 && RH == 2160) {
        const double most = CardLimit(1.5, 1.65), mostHalf = CardLimit(1.5, 1.75);   // (4090: 1.31, 1.50 and 1.25, 1.35, 1.59 ms)
        Expect(newAt[0] <= most && newAt[1] <= most, "at 3840 x 2160 the whole ReSTIR indirect pass is within its limit (%s) in the box and the interior: %.3f, %.3f ms (the old pass: %.3f, %.3f); the street: %.3f ms (old %.3f)", LimitText(most).c_str(), newAt[0], newAt[1], oldAt[0], oldAt[1], newAt[2], oldAt[2]);
        Expect(halfAt[0] <= mostHalf && halfAt[1] <= mostHalf && halfAt[2] <= mostHalf, "and tracing every second frame (%s), in all three: %.3f, %.3f, %.3f ms", LimitText(mostHalf).c_str(), halfAt[0], halfAt[1], halfAt[2]);
    }
    SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 });
}

static void RestirTests(const Camera& cam, const std::string& out)
{
    printf("\n==== ReSTIR GI against the old indirect pass (half-resolution trace grid; error = sum of absolute luma differences over the reference's sum) ====\n");
    const rtp::RestirSettings base = restir.settings; const float giClampWas = passes.settings.giClamp;
    const rtp::Light roofLamp = PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f);
    const V3 centre = { kIx, 0, 150 }; const rtp::Light lamp = PointLight(kLamp, 500, 5.0f, 4.2f, 3.0f), closet = PointLight(kClosetLamp, 400, 30, 30, 30);
    Camera in = InteriorCamera();
    auto still = [&](const char* what, const Camera& c, const Opt& o, const char* png, double* keepOld, double* keepNew) {
        // raw: the light before the denoiser, with whatever history the method itself keeps (the old pass has none before its denoiser)
        Img ref = RRef(c, o); double eOld[4], eNew[4], eHalf[4]; const int at[4] = { 1, 4, 16, 64 };
        Opt raw = o; raw.denoise = false; Img oldRaw = RStill(c, raw, false, 1);
        passes.ResetHistory(); frameIndex = 5000; Img oldPrev, oldLast; for (int i = 1, k = 0; i <= 64; ++i) { RFrame(c, c, o, false); if (i == 63) oldPrev = RHalf(false); if (i == at[k]) { oldLast = RHalf(false); eOld[k++] = RelError(oldLast, ref); } }
        restir.settings = base; restir.ResetHistory(); frameIndex = 5000; Img newPrev, newLast; for (int i = 1, k = 0; i <= 64; ++i) { RFrame(c, c, o, true); if (i == 63) newPrev = RHalf(true); if (i == at[k]) { newLast = RHalf(true); eNew[k++] = RelError(newLast, ref); } }
        Img newRaw = ReadBack(restir.Raw());
        restir.settings.rate = 2; restir.ResetHistory(); frameIndex = 5000; for (int i = 1, k = 0; i <= 64; ++i) { RFrame(c, c, o, true); if (i == at[k]) eHalf[k++] = RelError(RHalf(true), ref); } restir.settings = base;
        Opt two = o; two.giSpp = 2; double eOld2 = RelError(RStill(c, two, false, 64), ref);
        double rOld = RelError(oldRaw, ref), rNew = RelError(newRaw, ref), fOld = RelError(oldLast, oldPrev), fNew = RelError(newLast, newPrev);
        printf("    %s\n", what);
        printf("        before the denoiser:           old (one ray) %.4f      ReSTIR (64 frames of reservoirs) %.4f\n", rOld, rNew);
        printf("        denoised after 1, 4, 16, 64:   old %.4f %.4f %.4f %.4f      ReSTIR %.4f %.4f %.4f %.4f      ReSTIR tracing every 2nd frame %.4f %.4f %.4f %.4f      old with 2 rays, 64 frames: %.4f\n",
               eOld[0], eOld[1], eOld[2], eOld[3], eNew[0], eNew[1], eNew[2], eNew[3], eHalf[0], eHalf[1], eHalf[2], eHalf[3], eOld2);
        printf("        change from one frame to the next (still view, frame 63 to 64): old %.4f      ReSTIR %.4f;   darkest quarter of the picture, mean over the reference's: old %.3f, ReSTIR %.3f\n", fOld, fNew, DarkRatio(oldLast, ref), DarkRatio(newLast, ref));
        if (png) { SavePng(out + "restir_" + png + "_reference.png", ref, 1, 2); SavePng(out + "restir_" + png + "_old_raw.png", oldRaw, 1, 2); SavePng(out + "restir_" + png + "_new_raw.png", newRaw, 1, 2);
                   SavePng(out + "restir_" + png + "_old_denoised.png", oldLast, 1, 2); SavePng(out + "restir_" + png + "_new_denoised.png", newLast, 1, 2); }
        Expect(rNew < 0.5 * rOld, "%s: the reservoirs' light before any denoiser is under half the old pass's one-ray error: %.4f against %.4f", what, rNew, rOld);
        Expect(eNew[3] <= eOld[3] * 1.05 + 0.002 && eNew[0] < eOld[0], "%s: denoised, ReSTIR is no further from the reference than the old pass after 64 frames (%.4f against %.4f) and nearer on the first frame (%.4f against %.4f)", what, eNew[3], eOld[3], eNew[0], eOld[0]);
        Expect(eHalf[3] <= eOld[3] * 1.05 + 0.002, "%s: with a ray only every second frame a pixel (fewer rays than the old pass) it still is: %.4f against %.4f", what, eHalf[3], eOld[3]);
        if (keepOld) *keepOld = eOld[3]; if (keepNew) *keepNew = eNew[3];
    };

    // ---- still views ----
    printf("still camera, one bounce:\n");
    SetLights({ roofLamp }, { 0, 0, 0 });
    { Opt o; o.lights = 1; still("the open box (sun, sky, a lamp under the roof, a glowing box)", cam, o, "box", nullptr, nullptr); }
    InteriorTextures(true); SetLights({ lamp, closet }, centre);
    Opt q; q.scene = 1; q.lights = 2;
    still("the interior (a lamp, a glowing box, daylight through the doorway, a brighter lamp behind a thin wall)", in, q, "interior", nullptr, nullptr);
    { SetLights(ManyLights(512), centre); Opt o = q; o.lights = 512; o.flags &= ~rtp::FLAG_SUN; Img ref = RRef(in, o, RView(), 8, 32); double a = RelError(RStill(in, o, false, 64), ref), b = RelError(RStill(in, o, true, 64), ref);
      Opt raw = o; raw.denoise = false; double ra = RelError(RStill(in, raw, false, 1), ref), rb = RelError(RStill(in, raw, true, 64), ref);
      printf("    the interior with 512 lamps: before the denoiser old %.4f, ReSTIR %.4f; denoised old %.4f, ReSTIR %.4f\n", ra, rb, a, b);
      Expect(b <= a * 1.05 + 0.002, "512 lamps: ReSTIR is no further from the reference than the old pass: %.4f against %.4f", b, a); }

    // ---- the lamp behind the thin wall ----
    printf("light through the thin wall (the closet's lamp, six times the room lamp's strength, 46 units behind an 8-unit wall):\n");
    { SetLights({ lamp, closet }, centre); Img with = RStill(in, q, true, 64);
      Opt raw = q; raw.denoise = false; Img withRaw = RStill(in, raw, true, 64);
      restir.settings.visibility = false; Img blind = RStill(in, q, true, 64); restir.settings = base;
      SetLights({ lamp }, centre); Opt q1 = q; q1.lights = 1; Img without = RStill(in, q1, true, 64); Img again = RStill(in, q1, true, 67); Img refOff = RRef(in, q1); const double same = RelError(again, without), sameWorst = WorstBlock(again, without);
      double leak = RelError(with, without), worst = WorstBlock(with, without), leakBlind = RelError(blind, without), worstBlind = WorstBlock(blind, without), toRef = RelError(with, refOff);
      // the wall's own room-side face and the floor at its foot (x 150..196): where a neighbour's sample from across the wall would show
      double strip = 0, stripRef = 0, stripBlind = 0; long n = 0; Img idepth = ReadBack(gDepth.Get());
      for (int y = 0; y < with.h; ++y) for (int x = 0; x < with.w; ++x) { float d = idepth.at(x * 2, y * 2)[0]; if (d >= 0.99999f) continue; V3 p = in.Unproject(x * 2 + 0.5f, y * 2 + 0.5f, d);
          if (p.x < kIx + 150 || p.x > kIx + 196.5f) continue; strip += Lum(with.at(x, y)); stripBlind += Lum(blind.at(x, y)); stripRef += Lum(refOff.at(x, y)); ++n; }
      printf("        with the closet lamp against without it: %.4f of the room's light (worst 16x16 block %.4f); without the visibility ray: %.4f (worst %.4f); against the reference without the lamp %.4f\n", leak, worst, leakBlind, worstBlind, toRef);
      printf("        the wall's room side and the floor at its foot (%ld pixels): mean light %.4f, reference without the closet lamp %.4f; without the visibility ray %.4f\n", n, strip / n, stripRef / n, stripBlind / n);
      printf("        (two runs without the closet lamp, three frames apart, differ by %.4f, worst block %.4f: what the figures above are when nothing leaks)\n", same, sameWorst);
      Expect(leak < 0.03 && leak < same * 1.5 + 0.005 && worst < sameWorst * 1.5 + 0.03, "nothing leaks through the 8-unit wall with ReSTIR: %.4f of the room's light (< 0.03; two runs without the lamp differ by %.4f), worst block %.4f (the same two: %.4f)", leak, same, worst, sameWorst);
      Expect(n > 2000 && std::fabs(strip / stripRef - 1) < 0.08, "and the wall's room side is as bright as without the lamp behind it: %.3f of the reference (within 8 %%)", strip / stripRef);
      SetLights({ lamp, closet }, centre); }
    // the case spatial reuse itself makes: both sides of a thin wall in one picture, a strong lamp on one side. A pixel
    // of the dark side has neighbours on the lit side whose samples (the lit ceiling, the lit end wall) it cannot see.
    { Camera wc; wc.fov = 75; wc.eye = { kWx, -560, 150 }; wc.target = { kWx, 400, 130 }; wc.Update(); const V3 wcentre = { kWx, 100, 150 };
      SetLights({ PointLight({ kWx - 200, 300, 150 }, 700, 30, 30, 30) }, wcentre); Opt o; o.scene = 3; o.lights = 1; o.flags &= ~rtp::FLAG_SUN;
      Img ref = RRef(wc, o); double m[4] = {}, r = 0; long n = 0; Img got[4];
      for (int v = 0; v < 4; ++v) { restir.settings = base; if (v == 1) restir.settings.visibility = false; if (v == 2) restir.settings.spatial = false; got[v] = RStill(wc, o, v != 3, 64); } restir.settings = base;
      Img idepth = ReadBack(gDepth.Get());
      for (int y = 0; y < ref.h; ++y) for (int x = 0; x < ref.w; ++x) { float d = idepth.at(x * 2, y * 2)[0]; if (d >= 0.99999f) continue; V3 p = wc.Unproject(x * 2 + 0.5f, y * 2 + 0.5f, d);
          if (p.x < kWx + 6 || p.x > kWx + 120 || p.y < -150) continue; r += Lum(ref.at(x, y)); for (int v = 0; v < 4; ++v) m[v] += Lum(got[v].at(x, y)); ++n; }   // the dark side, beyond the wall's near end
      SavePng(out + "restir_two_sided_wall_reference.png", ref, 1, 2); SavePng(out + "restir_two_sided_wall_new.png", got[0], 1, 2); SavePng(out + "restir_two_sided_wall_no_visibility_ray.png", got[1], 1, 2);
      printf("    a wall seen end-on, a strong lamp on its left: light on the dark side (%ld pixels) as a share of the reference's: ReSTIR %.3f; without the visibility ray %.3f; without spatial reuse %.3f; old pass %.3f   (whole picture: %.4f, %.4f, %.4f, %.4f from the reference)\n",
             n, m[0] / r, m[1] / r, m[2] / r, m[3] / r, RelError(got[0], ref), RelError(got[1], ref), RelError(got[2], ref), RelError(got[3], ref));
      Expect(n > 20000 && std::fabs(m[0] / r - 1) < 0.08 && m[1] / r > m[0] / r + 0.05, "spatial reuse carries no light round a thin wall: the dark side has %.3f of the reference's light with the visibility ray (within 8 %%), %.3f without it", m[0] / r, m[1] / r);
      SetLights({ lamp, closet }, centre); }

    // ---- corners: the two corrections ----
    printf("corners and creases (mean light over the darkest quarter of the reference, as a share of the reference's):\n");
    { SetLights({ roofLamp }, { 0, 0, 0 }); Opt o; o.lights = 1; Img ref = RRef(cam, o); double r[5];
      r[0] = DarkRatio(RStill(cam, o, true, 64), ref);
      restir.settings.jacobian = false; r[1] = DarkRatio(RStill(cam, o, true, 64), ref); restir.settings = base;
      restir.settings.hemisphereCount = false; r[2] = DarkRatio(RStill(cam, o, true, 64), ref); restir.settings = base;
      restir.settings.occludedFallback = true; r[3] = DarkRatio(RStill(cam, o, true, 64), ref); restir.settings = base;
      restir.settings.spatial = false; r[4] = DarkRatio(RStill(cam, o, true, 64), ref); restir.settings = base;
      double all = MeanLum(RStill(cam, o, true, 64)) / MeanLum(ref), old = DarkRatio(RStill(cam, o, false, 64), ref);
      SetLights({ lamp, closet }, centre); Img iref = RRef(in, q); double ri = DarkRatio(RStill(in, q, true, 64), iref), ai = MeanLum(RStill(in, q, true, 64)) / MeanLum(iref);
      printf("        open box: ReSTIR %.3f (whole picture %.3f); without the Jacobian %.3f; counting every neighbour %.3f; blocked samples replaced by the pixel's own %.3f; no spatial reuse %.3f; old pass %.3f\n", r[0], all, r[1], r[2], r[3], r[4], old);
      printf("        interior: ReSTIR %.3f (whole picture %.3f)\n", ri, ai);
      Expect(std::fabs(r[0] - 1) < 0.06 && std::fabs(all - 1) < 0.03 && std::fabs(ri - 1) < 0.08 && std::fabs(ai - 1) < 0.04, "ReSTIR neither darkens nor brightens corners: %.3f and %.3f of the reference there, %.3f and %.3f over the whole picture", r[0], ri, all, ai); }

    // ---- a moving camera ----
    printf("moving camera (1 unit sideways and half a unit forward a frame, 64 frames; error at the last view):\n");
    { SetLights({ roofLamp }, { 0, 0, 0 }); Opt o; o.lights = 1; double e[2]; Camera c0, c1;
      for (int m = 0; m < 2; ++m) { c0 = cam; if (m) restir.ResetHistory(); else passes.ResetHistory(); frameIndex = 5000;
          for (int i = 0; i < 64; ++i) { c1 = c0; c0.eye = c0.eye + V3{ 1, 0.5f, 0 }; c0.target = c0.target + V3{ 1, 0.5f, 0 }; c0.Update(); if (!i) c1 = c0; RFrame(c0, c1, o, m != 0); }
          Img got = RHalf(m != 0); Img mres; if (m) mres = ReadBack(restir.Reservoirs(1)); Img ref = RRef(c0, o); e[m] = RelError(got, ref);
          if (m) { double mm = MeanAlpha(Crop(mres, got.w, got.h), &ref); printf("        old %.4f, ReSTIR %.4f; samples a reservoir stands for after the move: %.1f of at most %u\n", e[0], e[1], mm, base.maxHistory + 1);
                   Expect(e[1] <= e[0] * 1.1 + 0.002 && mm > 0.7 * base.maxHistory, "the reservoirs follow the motion vectors: error %.4f against the old pass's %.4f, %.1f samples of history a pixel", e[1], e[0], mm); } } }

    // ---- no history at all (a cut; what a disocclusion is for the pixels uncovered) ----
    printf("no history (the first frames after a cut, which is also what an uncovered pixel has):\n");
    { SetLights({ lamp, closet }, centre); Img ref = RRef(in, q); double e[3][4]; const int at[4] = { 1, 2, 4, 8 }; const bool rareWas = passes.settings.giRareOwn;
      // m = 0: the pass as it was when ReSTIR was written, one ray and its filter; 2: as it is now, the rare bright samples averaged apart (Settings::giRareOwn), which halves its error in the first frames
      for (int m = 0; m < 3; ++m) { passes.settings.giRareOwn = m == 2 && rareWas; if (m == 1) restir.ResetHistory(); else passes.ResetHistory(); frameIndex = 5000; for (int i = 1, k = 0; i <= 8; ++i) { RFrame(in, in, q, m == 1); if (i == at[k]) { Img g = RHalf(m == 1); e[m][k++] = RelError(g, ref); if (i == 1 && m < 2) SavePng(out + (m ? "restir_interior_first_frame_new.png" : "restir_interior_first_frame_old.png"), g, 1, 2); } } }
      passes.settings.giRareOwn = rareWas;
      printf("        interior, frames 1, 2, 4, 8: old %.4f %.4f %.4f %.4f      ReSTIR %.4f %.4f %.4f %.4f      old, rare samples apart %.4f %.4f %.4f %.4f\n", e[0][0], e[0][1], e[0][2], e[0][3], e[1][0], e[1][1], e[1][2], e[1][3], e[2][0], e[2][1], e[2][2], e[2][3]);
      Expect(e[1][0] < 0.8 * e[0][0] && e[1][2] < e[0][2], "without history ReSTIR is nearer the reference than the old pass without giRareOwn: first frame %.4f against %.4f, fourth %.4f against %.4f", e[1][0], e[0][0], e[1][2], e[0][2]); }

    // ---- a lamp switched off; a door closed ----
    printf("light that changes (share of the vanished light still in the picture after 1, 2, 4, 8, 16, 32 frames):\n");
    { const int when[6] = { 1, 2, 4, 8, 16, 32 }; double share[4][3][6] = {}; double gone[4][3] = {};
      for (int ev = 0; ev < 4; ++ev) {   // 0: the closed room's lamp goes out; 1: the door shuts on the daylight (no lamps); 2, 3: the same with one bounce only
          for (int m = 0; m < 3; ++m) {  // old, ReSTIR, ReSTIR without validation
              restir.settings = base; if (m == 2) restir.settings.validate = false;
              Opt before = q; if (ev < 2) before.flags |= rtp::FLAG_FEEDBACK; Opt after;
              if ((ev & 1) == 0) { objects[iPlug].on = true; SetLights({ lamp }, centre); before.lights = 1; before.flags &= ~rtp::FLAG_SUN; after = before; after.lights = 0; }
              else { objects[iPlug].on = false; SetLights({ lamp }, centre); before.lights = 0; after = before; }
              double lit = MeanLum(RStill(in, before, m != 0, 100));
              if (ev & 1) objects[iPlug].on = true;
              double mk[6]; for (int i = 1, k = 0; i <= 32; ++i) { RFrame(in, in, after, m != 0); if (i == when[k]) { Img g = RHalf(m != 0); mk[k++] = MeanLum(g); if (i == 4 && m < 2 && ev < 2) SavePng(out + (ev ? (m ? "restir_door_shut_frame4_new.png" : "restir_door_shut_frame4_old.png") : (m ? "restir_lamp_off_frame4_new.png" : "restir_lamp_off_frame4_old.png")), g, 1, 2); } }
              double dark = MeanLum(RStill(in, after, m != 0, 150));
              for (int k = 0; k < 6; ++k) share[ev][m][k] = (mk[k] - dark) / (lit - dark); gone[ev][m] = (lit - dark) / lit;
              objects[iPlug].on = false;
          }
          printf("    %s, %s (it was %.0f %% of the picture's light)\n", (ev & 1) ? "the door shuts on the daylight" : "the lamp of the closed room goes out", ev < 2 ? "every bounce (the old picture feeds the next)" : "one bounce", 100 * gone[ev][1]);
          static const char* who[3] = { "old", "ReSTIR", "ReSTIR, no validation" };
          for (int m = 0; m < 3; ++m) printf("        %-22s %.3f %.3f %.3f %.3f %.3f %.3f\n", who[m], share[ev][m][0], share[ev][m][1], share[ev][m][2], share[ev][m][3], share[ev][m][4], share[ev][m][5]);
      }
      restir.settings = base;
      Expect(share[2][1][2] < 0.10 && share[2][1][3] < 0.05 && share[3][1][4] < 0.12, "one bounce: a lamp switched off is under a tenth after 4 frames and a twentieth after 8 (%.3f, %.3f; old pass %.3f, %.3f), a door shut under 0.12 after 16 (%.3f; old pass %.3f)", share[2][1][2], share[2][1][3], share[2][0][2], share[2][0][3], share[3][1][4], share[3][0][4]);
      Expect(share[0][1][4] < 0.10 && share[1][1][5] < 0.30, "every bounce: the lamp's light is under a tenth after 16 frames (%.3f; old pass %.3f); the daylight behind the door under 0.30 after 32 (%.3f; old pass %.3f - the stored samples carry last frame's further bounces, and those fade a validation at a time)", share[0][1][4], share[0][0][4], share[1][1][5], share[1][0][5]);
      Expect(share[2][1][2] < 0.25 * share[2][2][2] && share[3][1][3] < share[3][2][3], "validation is what forgets: one bounce, the lamp after 4 frames %.3f with it and %.3f without, the door after 8 %.3f and %.3f", share[2][1][2], share[2][2][2], share[3][1][3], share[3][2][3]); }

    // ---- render scale and jitter ----
    printf("render scale 0.667 in the corner of the targets, projection jittered (Halton 2,3 over 8 frames, +-0.5 pixel):\n");
    { SetLights({ roofLamp }, { 0, 0, 0 }); Opt o; o.lights = 1; RView rv; rv.scale = 0.667f; Img ref = RRef(cam, o, rv);
      auto halton = [](int i, int b) { float f = 1, r = 0; while (i > 0) { f /= b; r += f * (i % b); i /= b; } return r; };
      double e[4] = {}, mm[4] = {};
      for (int m = 0; m < 4; ++m) {   // 0: no jitter; 1: jitter, told; 2: jitter, not told; 3: jitter, told, the frame in rtp::Constants' convention (the jitter in clipToWorld: what f4rhi hands over)
          restir.ResetHistory(); frameIndex = 5000;
          for (int i = 0; i < 64; ++i) { RView v = rv; if (m) { v.jitter[0] = halton(i % 8 + 1, 2) - 0.5f; v.jitter[1] = halton(i % 8 + 1, 3) - 0.5f; } v.tell = m != 2; v.constants = m == 3; RFrame(cam, cam, o, true, v); }
          Img g = RHalf(true, rv); e[m] = RelError(g, ref); mm[m] = MeanAlpha(Crop(ReadBack(restir.Reservoirs(1)), g.w, g.h), &ref);
          if (m == 1) SavePng(out + "restir_box_scale_0667_jitter.png", g, 1, 2);
      }
      double oldE = RelError(RStill(cam, o, false, 64, rv), ref);
      printf("        error against the reference at that scale: no jitter %.4f; jittered %.4f; jittered and the pass not told %.4f; old pass, no jitter %.4f; samples of history a pixel %.1f / %.1f / %.1f\n", e[0], e[1], e[2], oldE, mm[0], mm[1], mm[2]);
      Expect(e[1] < e[0] * 1.15 + 0.003 && mm[1] > 0.8 * base.maxHistory, "a jittered picture in a 0.667 corner is denoised as well as an unjittered one (%.4f against %.4f) and keeps its history (%.1f samples a pixel)", e[1], e[0], mm[1]);
      Expect(std::fabs(e[3] - e[1]) <= 0.02 * e[1] + 0.0005 && mm[3] > 0.8 * base.maxHistory, "the same picture handed over in rtp::Constants' convention (clipToWorld with the jitter in, RestirView::clipHasJitter) gives the same result: %.4f against %.4f, %.1f samples of history a pixel", e[3], e[1], mm[3]);
      RFrame(cam, cam, o, true, rv); bool keptSame = !restir.WasReset();
      RView one; RFrame(cam, cam, o, true, one); bool resetScale = restir.WasReset(); double mAfter = MeanAlpha(Crop(ReadBack(restir.Reservoirs(1)), TraceW(one), TraceH(one)));
      RFrame(cam, cam, o, true, one); bool kept = !restir.WasReset();
      Camera away = cam; away.eye = away.eye + V3{ 3000, 0, 0 }; away.target = away.target + V3{ 3000, 0, 0 }; away.Update(); RFrame(away, cam, o, true, one); bool resetCut = restir.WasReset();
      Camera turned = cam; turned.target = cam.eye + V3{ 700, 0, -270 }; turned.Update(); RFrame(cam, cam, o, true, one); RFrame(turned, cam, o, true, one); bool resetTurn = restir.WasReset();
      Expect(keptSame && resetScale && mAfter <= 1.001 && kept && resetCut && resetTurn, "the history is dropped when the scale changes (%d, %.2f samples a pixel afterwards), on a camera jump (%d) and a turn of 90 degrees (%d), kept otherwise (%d %d)", (int)resetScale, mAfter, (int)resetCut, (int)resetTurn, (int)keptSame, (int)kept); }

    // ---- the switches and the debug views ----
    printf("peel-back switches and debug views (open box):\n");
    { SetLights({ roofLamp }, { 0, 0, 0 }); Opt o; o.lights = 1; Img ref = RRef(cam, o); Opt raw = o; raw.denoise = false;
      double eAll = RelError(RStill(cam, raw, true, 32), ref); double mAll = MeanAlpha(ReadBack(restir.Reservoirs(1)), &ref);
      restir.settings.temporal = false; double eNoT = RelError(RStill(cam, raw, true, 32), ref); double mNoT = MeanAlpha(ReadBack(restir.Reservoirs(1)), &ref); restir.settings = base;
      restir.settings.spatial = false; double eNoS = RelError(RStill(cam, raw, true, 32), ref); restir.settings = base;
      restir.settings.temporal = false; restir.settings.spatial = false; double eNone = RelError(RStill(cam, raw, true, 32), ref); restir.settings = base;
      Opt one = raw; double eOld = RelError(RStill(cam, one, false, 1), ref);
      restir.settings.spatialCount = 6; double e6 = RelError(RStill(cam, raw, true, 32), ref); restir.settings = base;
      restir.settings.maxHistory = 8; double eH8 = RelError(RStill(cam, raw, true, 32), ref); restir.settings = base;
      Opt two = raw; two.giSpp = 2; double e2 = RelError(RStill(cam, two, true, 32), ref);
      printf("        before the denoiser, 32 frames: all on %.4f (%.1f samples a reservoir); temporal off %.4f (%.1f); spatial off %.4f; both off %.4f (the old pass's one ray: %.4f); 6 neighbours %.4f; history of 8 %.4f; 2 new samples a frame %.4f\n", eAll, mAll, eNoT, mNoT, eNoS, eNone, eOld, e6, eH8, e2);
      Expect(mNoT <= 1.001 && eNoT > eAll && eNoS > eAll && eNone > eNoT && eNone > eNoS && std::fabs(eNone / eOld - 1) < 0.1, "each reuse can be switched off and each one counts: all %.4f, no temporal %.4f, no spatial %.4f, neither %.4f = the old pass's one ray %.4f", eAll, eNoT, eNoS, eNone, eOld);
      static const char* names[4] = { "restir_debug_weight.png", "restir_debug_age.png", "restir_debug_count.png", "restir_debug_neighbour.png" }; double means[4] = {}; bool differ = true;
      Img light = RStill(cam, o, true, 32);
      for (UINT d = 1; d <= 4; ++d) { restir.settings.debug = d; RFrame(cam, cam, o, true); Img v = RHalf(true); SavePng(out + names[d - 1], v, 1, 1); means[d - 1] = MeanLum(v); if (RelError(v, light) < 0.05) differ = false; }
      restir.settings = base; RFrame(cam, cam, o, true); double back = RelError(RHalf(true), light);
      printf("        debug views written (mean value: weight %.3f, age %.3f, count %.3f, neighbour %.3f); the light is back the frame after (%.4f from before)\n", means[0], means[1], means[2], means[3], back);
      Expect(differ && means[0] > 0.02 && means[1] > 0.02 && means[2] > 0.02 && back < 0.05, "the debug views show something other than the light and do not disturb it"); }

    // ---- energy ----
    printf("energy:\n");
    {   std::vector<rtp::Instance> saved(objects.size()); memcpy(saved.data(), instAt, saved.size() * sizeof(rtp::Instance));
        for (size_t i = 0; i < objects.size(); ++i) { rtp::Instance x = saved[i]; if (!(x.flags & (rtp::INST_CUTOUT | rtp::INST_GLASS))) x.tex = ~0u; x.albedo[0] = x.albedo[1] = x.albedo[2] = 0.8f; x.emissive[0] = x.emissive[1] = x.emissive[2] = 0; memcpy(&instAt[i], &x, sizeof x); }
        Opt r; r.furnace = true; r.flags |= rtp::FLAG_FEEDBACK; Img f = RStill(cam, r, true, 120), fo = RStill(cam, r, false, 120); Img depth = ReadBack(gDepth.Get());
        double s = 0, so = 0, mx = 0; long n = 0; for (int y = 0; y < f.h; ++y) for (int x = 0; x < f.w; ++x) if (depth.at(x * 2, y * 2)[0] < 0.99999f) { double l = Lum(f.at(x, y)); s += l; so += Lum(fo.at(x, y)); mx = std::max(mx, l); ++n; }
        memcpy(instAt, saved.data(), saved.size() * sizeof(rtp::Instance));
        printf("        furnace (white sky 1, every surface 0.8, all bounces): ReSTIR mean %.4f, max %.4f; old pass mean %.4f\n", s / n, mx, so / n);
        Expect(mx <= 1.01 && std::fabs(s / so - 1) < 0.03, "in the furnace no pixel receives more than the sky gives (max %.4f) and the mean is the old pass's (%.4f against %.4f)", mx, s / n, so / n); }

    // ---- the heavy scene: one error figure ----
    { Camera hc = HeavyCamera(); SetLights(HeavyLights(), hc.eye); Opt o; o.scene = 2; o.lights = 64; Img ref = RRef(hc, o, RView(), 32, 64);
      Img a = RStill(hc, o, false, 64), b = RStill(hc, o, true, 64); Opt raw = o; raw.denoise = false; double ra = RelError(RStill(hc, raw, false, 1), ref), rb = RelError(RStill(hc, raw, true, 64), ref);
      restir.settings.rate = 2; double bh = RelError(RStill(hc, o, true, 64), ref); restir.settings = base;
      SavePng(out + "restir_street_reference.png", ref, 1, 2); SavePng(out + "restir_street_old_denoised.png", a, 1, 2); SavePng(out + "restir_street_new_denoised.png", b, 1, 2);
      printf("the street (%zu triangles, 64 lamps, sun): before the denoiser old %.4f, ReSTIR %.4f; denoised, 64 frames: old %.4f, ReSTIR %.4f, ReSTIR tracing every 2nd frame %.4f\n", HeavyTriangles(), ra, rb, RelError(a, ref), RelError(b, ref), bh);
      Expect(bh <= RelError(a, ref) * 1.15 + 0.002, "the street: tracing every second frame, ReSTIR is within 15 %% of the old pass (a sunlit street is the easy case for one plain ray): %.4f against %.4f", bh, RelError(a, ref));
      Expect(RelError(b, ref) <= RelError(a, ref) * 1.05 + 0.002, "the street: ReSTIR is no further from the reference than the old pass: %.4f against %.4f", RelError(b, ref), RelError(a, ref)); }

    restir.settings = base; passes.settings.giClamp = giClampWas; SetLights({ roofLamp }, { 0, 0, 0 }); passes.ResetHistory(); restir.ResetHistory();
    RestirTiming(cam);
}

// ---- ReSTIR GI with its own denoiser and with NRD (RT_RESTIR_NRD=1; a table for docs\port\integration_w3.md, not a gate) ----
#ifndef F4RHI_NRD
static void RestirNrdTable(const Camera&) { printf("FAILED: this rt_test.exe was built without NRD (rhi\\rt\\test\\build.ps1 -Nrd)\n"); ++failures; }
#else
static void RestirNrdTable(const Camera& cam)
{
    const rtnrd::Signal sig[2] = { { rtnrd::SIGMA_SHADOW_TRANSLUCENCY, 1 }, { rtnrd::RELAX_DIFFUSE, 2 } }; static rtnrd::Denoiser den;
    if (!den.Init(dev.Get(), RW, RH, sig, 2)) { printf("FAILED: rtnrd::Denoiser::Init: %s\n", den.Error()); ++failures; return; }
    passes.nrd = &den; passes.nrdShadowSignal = 0; passes.nrdGiSignal = 1;
    const rtp::RestirSettings base = restir.settings; const float prepassWas = passes.settings.nrdGiPrepass; const double mb = 1.0 / 1048576.0;
    printf("indirect light at %ux%u in %ux%u targets (trace grid %ux%u): error against 2048 rays after 64 still frames; GPU ms of the whole indirect pass, least of 40 frames (with NRD: prep and NRD's guides included)\n", RW, RH, W, H, (RW + 1) / 2, (RH + 1) / 2);
    printf("textures: ReSTIR %.0f MiB before its own denoiser has run, the passes %.0f MiB, NRD %.0f MiB\n", restir.TextureBytes() * mb, passes.TextureBytes() * mb, den.TextureBytes() * mb);
    struct Case { const char* name; Camera c; Opt o; } cases[2];
    cases[0].name = "the open box, one lamp"; cases[0].c = cam; cases[0].o.flags |= rtp::FLAG_FEEDBACK; cases[0].o.lights = 1;
    cases[1].name = "the interior, 64 lamps"; cases[1].c = InteriorCamera(); cases[1].o.scene = 1; cases[1].o.flags |= rtp::FLAG_FEEDBACK; cases[1].o.lights = 64;
    struct Row { const char* name; bool useRestir, nrd; UINT rate; float prepass; } rows[] = {
        { "old pass, own denoiser", false, false, 1, 0 }, { "old pass, NRD", false, true, 1, 0 },
        { "ReSTIR, own denoiser", true, false, 1, 0 }, { "ReSTIR every 2nd frame, own denoiser", true, false, 2, 0 },
        { "ReSTIR, NRD, no pre-pass blur", true, true, 1, 0 }, { "ReSTIR, NRD, pre-pass blur 30", true, true, 1, 30 }, { "ReSTIR every 2nd frame, NRD, no pre-pass", true, true, 2, 0 } };
    for (int k = 0; k < 2; ++k) {
        Case& cs = cases[k];
        if (k == 0) SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 }); else SetLights(ManyLights(64), { kIx, 0, 150 });
        gRestirNrd = false; Opt ro = cs.o; ro.flags &= ~rtp::FLAG_FEEDBACK; const Img ref = RRef(cs.c, ro);
        printf("  %s\n", cs.name);
        for (const Row& r : rows) {
            gRestirNrd = r.nrd; restir.settings = base; restir.settings.rate = r.rate; passes.settings.nrdGiPrepass = r.prepass; passes.ResetHistory(); restir.ResetHistory();
            const double e = RelError(RStill(cs.c, ro, r.useRestir, 64), ref); const bool ran = (passes.NrdRan() & 2) != 0;
            const double ms = RTime(cs.c, cs.o, r.useRestir, 40);
            printf("    %-44s error %.4f   %.3f ms%s\n", r.name, e, ms, r.nrd ? (ran ? "" : "   (NRD did NOT run)") : "");
            if (r.nrd) Expect(ran, "%s: the indirect light went through NRD (%s)", r.name, den.Error());
        }
    }
    printf("textures afterwards: ReSTIR %.0f MiB (its own denoiser's history made), the passes %.0f MiB\n", restir.TextureBytes() * mb, passes.TextureBytes() * mb);
    gRestirNrd = false; restir.settings = base; passes.settings.nrdGiPrepass = prepassWas; passes.nrd = nullptr; passes.settings.nrdGi = false;
    SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 });
}
#endif