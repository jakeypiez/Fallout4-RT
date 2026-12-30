// Standalone test of the local lights' pass (rt_passes.h: Passes::Lights, rt_lights.hlsl; check R11): no game, no window.
// A room with pillars, a table, a slanted bar, a box that moves, a thing with the hair material, a first-person ball
// drawn through its own projection, and behind a thin wall a closet with much brighter lamps. Checks:
//   1. the look: with no rays, what the pass adds to the game's light targets against the game's own lamp pixel shader
//      (rhi\lighting\df_light.hlsl, the parity build, drawn light by light as the game does), for every kind of lamp;
//   2. shadows against brute force (every light, its own ray), after 1..32 frames, hard and soft;
//   3. where nothing is in the way the picture is the unshadowed one, exactly;
//   4. nothing leaks through the thin wall;
//   5. 200 and 1,000 lamps; 6. a moving camera; 7. a moving occluder; 8. a lamp taken away; 9. each part switched off;
//   10. GPU time with 20, 200 and 1,000 lamps, and of each way of denoising; what the pass's textures take;
//   11. the render scale: the game's targets are TW x TH and hold garbage outside their top-left W x H, where the picture
//       is; the result must be the one a run with W x H targets gives, and a change of the rectangle starts afresh;
//   12. a projection shifted by a fraction of a pixel each frame (the game's temporal jitter);
//   13. the raw mode (one-ray estimates applied as they are) and the denoiser hook's three answers;
//   14. the signal for NVIDIA's SIGMA denoiser (branch w3-nrd) against occluder distances found on the CPU.
//   15. light classes (rt_lightclass.h): the classifier's rules, the fill modes, the class view, the census.
//   22. a glowing panel without a lamp as a light (rt_emissive.h): lights what is in front of it and not the wall it hangs
//       on, a box before it casts a shadow, the panel does not shadow itself, and the picture is as steady as a lamp's.
// Everything runs in the rectangle W x H (default 2560 x 1440: what the game renders for a 3840 x 2160 picture at
// DLSS quality) of targets TW x TH (default 3840 x 2160).
// Build: rhi\rt\test\build.ps1. Run from the repository root: rhi\out\rt\lights_test.exe [output folder] [-size W H] [-target TW TH] [-time]
#define RT_TEST_NO_MAIN
#include "rt_test.cpp"
#include "../rt_lightclass.h"
#include "../rt_pipboy.h"
#include "../rt_emissive.h"   // check 22: glowing shapes as lights (F4RHI_EMISSIVE_LIGHTS)
#include "lights_test_gbuffer_cs.h"
#include "lights_test_gbuffer2_cs.h"
#include "lights_test_reference_cs.h"
#include "lights_test_garbage_cs.h"
#include "lights_test_fullscreen_vs.h"
#include "lights_test_game_ps.h"   // kDfGame0..7: df_light.hlsl with DF_MODEL 0, DF_POINT; bit 0 DF_SPOT; bits 1..2: 0 none, 1 DF_SPECULAR, 2 + DF_IGNORE_ROUGHNESS, 3 + DF_IGNORE_RIM

static ComPtr<ID3D12Resource> gAlbedo, gMaterial, gRef0, gRef1, gRef2, ref33, ref34, psCb;
static ComPtr<ID3D12PipelineState> psoG1, psoG2, psoRef, psPso[8];
static ComPtr<ID3D12RootSignature> psRoot; static ComPtr<ID3D12DescriptorHeap> psSrvHeap, psRtvHeap; static unsigned char* psCbAt;
static size_t iMove = 0, iBody = 0, iShade = 0, iPanel = 0, iBlock = 0, iPlayer = 0, iScreen = 0, iShade2 = 0; static std::vector<rtp::Light> lamps; static UINT lampsWere = 0; static UINT maxCell = 0;
static UINT TW = 3840, TH = 2160;   // the game's targets; W x H (rt_test.cpp) is the rectangle rendered into
// A texture read back, cut to the rendered rectangle.
static Img RB(ID3D12Resource* r)
{
    Img a = ReadBack(r); if (a.w <= (int)W && a.h <= (int)H) return a;
    Img o; o.w = (std::min)(a.w, (int)W); o.h = (std::min)(a.h, (int)H); o.p.resize((size_t)o.w * o.h * 4);
    for (int y = 0; y < o.h; ++y) memcpy(o.at(0, y), a.at(0, y), (size_t)o.w * 16);
    return o;
}
static const float kFpTan = 0.5206f, kFpNear = 1.0f, kFpFar = 600.0f;   // lights_test.hlsl
static const float kHairScale[4] = { 0.4f, 40.0f, 0.3f, 8.0f }, kHairShift[4] = { 0.1f, -0.1f, 0, 0 };

// ---- the scene -------------------------------------------------------------------------------------------------------
static Object& LBox(float r, float g, float b, float gloss, float x0, float x1, float y0, float y1, float z0, float z1)
{
    Object& o = Add(r, g, b); o.inst.thin = gloss;
    Box(o, { (x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2 }, { (x1 - x0) / 2, 0, 0 }, { 0, (y1 - y0) / 2, 0 }, { 0, 0, (z1 - z0) / 2 }); return o;
}
static void BuildRoom()
{
    LBox(0.55f, 0.5f, 0.45f, 0.35f, -620, 620, -620, 620, -20, 0);       // floor
    LBox(0.7f, 0.7f, 0.7f, 0.1f, -620, 620, -620, 620, 300, 320);        // ceiling
    LBox(0.6f, 0.25f, 0.2f, 0.2f, -620, -600, -620, 620, 0, 300);        // walls
    LBox(0.2f, 0.3f, 0.6f, 0.2f, 600, 620, -620, 620, 0, 300);
    LBox(0.65f, 0.65f, 0.6f, 0.2f, -620, 620, -620, -600, 0, 300);
    LBox(0.65f, 0.65f, 0.6f, 0.5f, -620, 620, 600, 620, 0, 300);
    LBox(0.75f, 0.75f, 0.75f, 0.3f, 200, 208, -600, 600, 0, 300);        // the thin wall: the closet is beyond it
    const float pillars[4][2] = { { -300, -200 }, { -100, 100 }, { 50, -350 }, { -400, 300 } };
    for (auto& p : pillars) LBox(0.6f, 0.6f, 0.62f, 0.6f, p[0] - 20, p[0] + 20, p[1] - 20, p[1] + 20, 0, 300);
    LBox(0.45f, 0.3f, 0.18f, 0.75f, -230, -70, -145, -55, 70, 78);       // a table
    for (int i = 0; i < 4; ++i) { float x = (i & 1) ? -80.0f : -226.0f, y = (i & 2) ? -65.0f : -141.0f; LBox(0.45f, 0.3f, 0.18f, 0.4f, x, x + 6, y, y + 6, 0, 70); }
    { Object& o = Add(0.5f, 0.5f, 0.5f); o.inst.thin = 0.5f; V3 a = { -350, -50, 40 }, b = { -150, 250, 260 }, axis = Norm(b - a), side = Norm(Cross(axis, { 0, 0, 1 })), up = Cross(axis, side);
      Box(o, (a + b) * 0.5f, (b - a) * 0.5f, side * 8, up * 8); }       // a slanted bar
    LBox(0.35f, 0.22f, 0.1f, -1.0f, -30, 30, 220, 280, 0, 60);           // the hair material
    iMove = objects.size(); { Object& o = LBox(0.3f, 0.55f, 0.3f, 0.3f, -275, -225, -25, 25, 0, 120); o.movable = true; }   // the box that moves
    // the player's own body in first person: a box the camera (RoomCamera) is inside of, with the body's mask bit alone; in the scene only for checks 18 and 19
    iBody = objects.size(); { Object& o = LBox(0.5f, 0.4f, 0.3f, 0.3f, -556, -524, -536, -504, 40, 186); o.mask = rtp::MASK_PLAYERBODY; o.on = false; }
    // a lamp's shade: a closed box 40 units across, hanging in the room, with check 20's bulb in its middle
    iShade = objects.size(); { Object& o = LBox(0.8f, 0.75f, 0.6f, 0.3f, -220, -180, -20, 20, 220, 260); o.on = false; }
    // check 22: a glowing panel (a screen) on the far wall, and a box on the floor before it
    iPanel = objects.size(); { Object& o = LBox(0.05f, 0.05f, 0.05f, 0.3f, -180, -120, 596, 600, 90, 130); o.on = false; }
    iBlock = objects.size(); { Object& o = LBox(0.5f, 0.5f, 0.5f, 0.3f, -165, -135, 500, 530, 0, 70); o.on = false; }
    // check 23: everything of the player (arms, weapon, body) as one box around the camera, 40 units and more from the player's light, with the player's mask bit alone
    iPlayer = objects.size(); { Object& o = LBox(0.5f, 0.4f, 0.3f, 0.3f, -590, -490, -570, -470, 40, 230); o.mask = rtp::MASK_PLAYER; o.on = false; }
    // a screen standing free in the room, 300 wide (check 24: a wall with ends)
    iScreen = objects.size(); { Object& o = LBox(0.5f, 0.5f, 0.5f, 0.3f, -300, -292, 100, 400, 0, 300); o.on = false; }
    // a shade seen from its inside too, as the game's are, and two things beside it that end 4 units before its side's plane, 48 units along and 48 below (the same check)
    iShade2 = objects.size(); { Object& o = LBox(0.8f, 0.75f, 0.6f, 0.3f, -220, -180, -20, 20, 220, 260); o.inst.flags |= rtp::INST_TWOSIDED; o.on = false; }
    { Object& o = LBox(0.5f, 0.4f, 0.3f, 0.3f, -184, -170, 26, 70, 215, 265); o.on = false; } { Object& o = LBox(0.5f, 0.4f, 0.3f, 0.3f, -184, -170, -22, 22, 168, 214); o.on = false; }
    for (Object& o : objects) {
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
    Run();
    std::vector<rtp::Instance> inst; for (Object& o : objects) inst.push_back(o.inst);
    instBuffer = Upload(inst.data(), inst.size() * sizeof(rtp::Instance), reinterpret_cast<void**>(&instAt));
    attrBuffer = Upload(triAttr.data(), triAttr.size() * 4);
    lightBuffer = Buffer(4096 * sizeof(rtp::Light), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ); Check(lightBuffer->Map(0, nullptr, reinterpret_cast<void**>(&lightAt)), "map lights");
    gridBuffer = Buffer((1u << 20) * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ); Check(gridBuffer->Map(0, nullptr, reinterpret_cast<void**>(&gridAt)), "map grid");
    instanceDescs = Buffer(objects.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    Check(instanceDescs->Map(0, nullptr, reinterpret_cast<void**>(&descAt)), "map instances");
}
// The lamps to draw. nowOfPrev: for each lamp of the last list, its index in this one (-1: gone); null: the same list
// order as before (or a new scene, with the history reset by the caller).
enum { kBoxBase = 2048 };   // where the box lights' records start in the light buffer
// l as a box light: lit only inside the box (centre, half extents, turned by `turn` radians about z). Its record goes into recs, which SetLamps is then given.
static rtp::Light BoxLight(rtp::Light l, std::vector<rtp::Light>& recs, V3 centre, V3 half, float turn)
{
    const float c = std::cos(turn), s = std::sin(turn), rows[9] = { c, s, 0, -s, c, 0, 0, 0, 1 };
    l.flags |= rtp::LIGHT_BOX; l.exponent = (float)(kBoxBase + recs.size()); recs.push_back(rtp::LightBoxRecord(&centre.x, &half.x, rows)); return l;
}
static void SetLamps(const std::vector<rtp::Light>& l, const std::vector<int>* nowOfPrev = nullptr, const std::vector<rtp::Light>* boxes = nullptr)
{
    if (boxes && !boxes->empty()) { if (boxes->size() > 4096 - kBoxBase) { printf("FAILED: too many box lights\n"); exit(2); } memcpy(lightAt + kBoxBase, boxes->data(), boxes->size() * sizeof(rtp::Light)); }
    lamps = l; UINT n = (UINT)l.size(), span = (std::max)(n, lampsWere);
    if (span > kBoxBase) { printf("FAILED: too many lamps\n"); exit(2); }
    std::vector<rtp::Light> buf(span); for (UINT i = 0; i < span; ++i) { if (i < n) buf[i] = l[i]; else buf[i] = {};
        int now = nowOfPrev ? (i < nowOfPrev->size() ? (*nowOfPrev)[i] : -1) : (i < n ? (int)i : -1);
        buf[i].flags = (buf[i].flags & (0xffff | rtp::LIGHT_GOBO)) | ((UINT)(now + 1) << 16); }
    if (span) memcpy(lightAt, buf.data(), span * sizeof(rtp::Light));
    lightsSet = n; lampsWere = n; const float centre[3] = { -200, 0, 150 };
    rtp::BuildLightGrid(l.data(), n, centre, 8000, gridConstants, gridData, 32); gridConstants.lightCount = n;
    if (gridData.size() > (1u << 20)) { printf("FAILED: light grid of %zu entries\n", gridData.size()); exit(2); }
    if (!gridData.empty()) memcpy(gridAt, gridData.data(), gridData.size() * 4);
    maxCell = rtp::MaxCellLights(gridConstants, gridData);
}
static rtp::Light Spot(rtp::Light l, V3 axis, float cosOuter, float exponent) { axis = Norm(axis); l.flags |= rtp::LIGHT_SPOT; memcpy(l.axis, &axis, 12); l.cosOuter = cosOuter; l.exponent = exponent; return l; }
// n lamps through the main room, of a reach and strength that keep its light of the same order whatever n; every fifth
// a spot pointing down, and the game's per-light variants among them. closet: three much brighter lamps behind the wall.
static std::vector<rtp::Light> RoomLamps(UINT n, bool closet, unsigned seed = 4242)
{
    std::vector<rtp::Light> l; auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
    const float radius = n <= 20 ? 620.0f : n <= 200 ? 300.0f : 170.0f, power = n <= 20 ? 0.9f : n <= 200 ? 0.8f : 0.8f;
    for (UINT i = 0; i < n; ++i) { V3 p = { -570 + rnd() * 740, -570 + rnd() * 1140, 110 + rnd() * 175 }; float h = rnd();
        rtp::Light a = PointLight(p, radius * (0.8f + 0.4f * rnd()), power * (0.5f + 1.0f * h), power, power * (1.5f - 1.0f * h)); a.flags = rtp::LIGHT_SPECULAR;
        if (i % 5 == 4) { a = Spot(a, { rnd() - 0.5f, rnd() - 0.5f, -1.5f }, 0.55f, 1.5f); for (float& c : a.color) c *= 2.5f; }
        if (i % 7 == 3) a.flags |= rtp::LIGHT_NOROUGH; if (i % 11 == 5) a.flags |= rtp::LIGHT_NORIM;
        if (i % 13 == 6) { a.flags = (a.flags & rtp::LIGHT_SPOT) | rtp::LIGHT_FLAT; for (float& c : a.color) c *= 0.3f; }
        if (i % 9 == 2) { a.atten[0] = 0.1f; a.atten[1] = 0.9f; a.atten[2] = 2.0f; }
        l.push_back(a); }
    if (closet) for (int i = 0; i < 3; ++i) { rtp::Light a = PointLight({ 330, -350.0f + 350 * i, 200 }, 800, 7, 6, 5); a.flags = rtp::LIGHT_SPECULAR; l.push_back(a); }
    return l;
}

// ---- a frame ---------------------------------------------------------------------------------------------------------
static ComPtr<ID3D12PipelineState> psoGarbage;
static ComPtr<ID3D12Resource> sigTex; static int sigJobs;   // the "lights signal" job a denoiser hook is offered (LOpt::signal)
// (passSamples, per pass each timed frame, is rt_test.cpp's)
struct LOpt { UINT lsFlags = rtp::LS_SPATIAL | rtp::LS_CENTRE | rtp::LS_FP_MATRIX, candidates = 32, view = 0, maxM = 20; float lightSize = 0, bodySize = 0, fillSize = 0; bool denoise = true, specular = true, fpBall = false;
    bool half = true, raw = false, signal = false; UINT atrous = 3; float jitter[2] = { 0, 0 }, prevJitter[2] = { 0, 0 };   // jitter: the projection's shift in pixels (rtp::Constants::jitter)
    V3 shift = { 0, 0, 0 }, was = { 0, 0, 0 }; UINT refRays = 0, refIndex = 0; float pad2 = 0, pad1 = 0; UINT flags = 0; };   // pad1: rtp::PipboyOptions   // pad2: rtp::PipboyConstant (the player's own light), 0: none   // refRays: the brute force runs instead of the pass (into gRef0..2)
static rtp::Frame MakeFrame(const Camera& cam, const Camera& prev, const LOpt& o)
{
    rtp::Frame f; f.depth = gDepth.Get(); f.normal = gNormal.Get(); f.motion = gMotion.Get();
    f.tlas = tlas->GetGPUVirtualAddress(); f.instances = instBuffer->GetGPUVirtualAddress(); f.triAttr = attrBuffer->GetGPUVirtualAddress(); f.lights = lightBuffer->GetGPUVirtualAddress(); f.lightGrid = gridBuffer->GetGPUVirtualAddress();
    rtp::Constants& c = f.c;
    // the shifted projection: the pixel centre s shows the point whose unshifted place is s - jitter
    double m[16]; memcpy(m, cam.clipToWorld, sizeof m); const double jn[2] = { 2.0 * o.jitter[0] / W, -2.0 * o.jitter[1] / H };
    for (int r = 0; r < 4; ++r) m[r * 4 + 3] -= m[r * 4] * jn[0] + m[r * 4 + 1] * jn[1];
    for (int i = 0; i < 16; ++i) { c.clipToWorld[i] = (float)m[i]; c.worldToPrevClip[i] = (float)prev.worldToClip[i]; c.viewToWorld[i] = cam.viewToWorld[i]; }
    memcpy(c.jitter, o.jitter, 8); memcpy(c.prevJitter, o.prevJitter, 8);
    memcpy(c.cameraPos, &cam.eye, 12); memcpy(c.prevCameraPos, &prev.eye, 12); c.depthMin = kDepthMin; c.frame = frameIndex++;
    c.flags = (o.fpBall ? 0x10000u : 0u) | o.flags; c.size[0] = (float)W; c.size[1] = (float)H; c.invSize[0] = 1.0f / W; c.invSize[1] = 1.0f / H;
    c.shadowSpp = 1; c.giSpp = 1; c.lightCount = lightsSet; c.rayBias = 1.0f; c.giRayLength = 1e5f; c.giClamp = 50; c.shadowRayLength = 1e5f;
    memcpy(c.gridMin, gridConstants.gridMin, sizeof c.gridMin); c.gridInvCell = gridConstants.gridInvCell; memcpy(c.gridDim, gridConstants.gridDim, sizeof c.gridDim);
    c.tableTex = ~0u; c.litScale = 3; c.biasGrow = 0.002f; c.biasMax = 4; c.lightEven = 0.25f;
    c.ambX[3] = o.shift.x - o.was.x; c.ambY[3] = o.shift.y - o.was.y; c.ambZ[3] = o.shift.z - o.was.z;
    // the first-person inverse projection, rows as the game's cb12[24..27]: (ndc x, ndc y, depth / depthMin, 1) -> view space
    const float a = (float)W / H, A = kFpFar / (kFpFar - kFpNear), B = -kFpFar * kFpNear / (kFpFar - kFpNear);
    const float inv[16] = { a * kFpTan, 0, 0, 0,  0, kFpTan, 0, 0,  0, 0, 0, 1,  0, 0, 1 / B, -A / B }; memcpy(c.fpInvProj, inv, sizeof inv);
    memcpy(c.hairScale, kHairScale, 16); memcpy(c.hairShift, kHairShift, 16);
    c.lsFlags = o.lsFlags; c.lsCandidates = o.candidates; c.lsLightNear = 16; c.lsLightSize = o.lightSize; c.lsSpatialRadius = 24; c.lsMaxM = o.maxM; c.lsSnap = 0.02f; c.lsBodySize = o.bodySize; c.lsFillSize = o.fillSize; c.pad2 = o.pad2; c.pad1 = o.pad1;
    return f;
}
static void LFrame(const Camera& cam, const Camera& prev, const LOpt& o)
{
    BuildTlas(o.shift, 0);
    rtp::Frame f = MakeFrame(cam, prev, o);
    passes.settings.denoise = o.denoise; passes.settings.lightsSpecular = o.specular; passes.settings.lightsHalf = o.half; passes.settings.lightsRaw = o.raw; passes.settings.lightsAtrous = o.atrous; passes.settings.lightsSignal = o.signal;
    if (o.signal) passes.denoiser = [](ID3D12GraphicsCommandList4*, const rtp::DenoiseJob& jb) { if (jb.signal) { sigTex = jb.signal; ++sigJobs; } return (int)rtp::DENOISE_BUILTIN; };
    passes.Bind(list.Get(), f);
    ID3D12Resource* none[6] = {}; UINT nf[2]; memcpy(&nf[0], &kNear, 4); memcpy(&nf[1], &kFar, 4);
    { ID3D12Resource* g[3] = { gDepth.Get(), gNormal.Get(), gMotion.Get() }; for (ID3D12Resource* r : g) Transition(r, kRead, kWrite);
      passes.Custom(list.Get(), psoG1.Get(), "(test) g-buffer", W, H, none, g, nf[0], nf[1], false, nullptr, (UINT)iMove); for (ID3D12Resource* r : g) Transition(r, kWrite, kRead); }
    { ID3D12Resource* g[3] = { gAlbedo.Get(), gMaterial.Get(), nullptr }; for (int i = 0; i < 2; ++i) Transition(g[i], kRead, kWrite);
      passes.Custom(list.Get(), psoG2.Get(), "(test) g-buffer 2", W, H, none, g, nf[0], 0, false); for (int i = 0; i < 2; ++i) Transition(g[i], kWrite, kRead); }
    if (timing && queryCount == 0) { list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.clear(); }
    passes.Begin(list.Get(), f);
    if (o.refRays) {
        bool wasTiming = timing; timing = false;
        ID3D12Resource* in[6] = { passes.Geo(list.Get()), nullptr, gAlbedo.Get(), gMaterial.Get() }; ID3D12Resource* out[3] = { gRef0.Get(), gRef1.Get(), gRef2.Get() };
        for (ID3D12Resource* r : out) Transition(r, kRead, kWrite);
        passes.Custom(list.Get(), psoRef.Get(), "(test) reference", W, H, in, out, o.refRays, o.refIndex, true); for (ID3D12Resource* r : out) Transition(r, kWrite, kRead);
        timing = wasTiming;
    } else {
        rtp::LightsIn in; in.albedo = gAlbedo.Get(); in.material = gMaterial.Get(); in.estimate = maxCell > o.candidates; in.view = o.view;
        if (!passes.Lights(list.Get(), f, in)) { printf("FAILED: Lights: %s\n", passes.Error()); exit(2); }
    }
    passes.End(list.Get()); if (o.signal) passes.denoiser = nullptr;
    bool wasTiming = timing; timing = false;
    if (wasTiming) list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, queryCount, queryBuffer.Get(), 0);
    Run();
    if (wasTiming) {
        UINT64 freq = 0; queue->GetTimestampFrequency(&freq); UINT64* t = nullptr; Check(queryBuffer->Map(0, nullptr, reinterpret_cast<void**>(&t)), "map queries");
        for (UINT i = 1; i < queryCount; ++i) { const std::string& n = queryNames[i - 1]; if (!passMs.count(n)) passOrder.push_back(n); passMs[n] += (double)(t[i] - t[i - 1]) * 1000.0 / (double)freq; passSamples[n].push_back((double)(t[i] - t[i - 1]) * 1000.0 / (double)freq); }
        queryBuffer->Unmap(0, nullptr); ++timedFrames; queryCount = 0; timing = true;
    }
}

// Fills the whole of the game's targets with what must never be read: outside the rendered rectangle it stays.
static void Garbage()
{
    BuildTlas({ 0, 0, 0 }, 0); Camera cam; cam.fov = 75; cam.eye = { -540, -520, 170 }; cam.target = { -60, 120, 80 }; cam.Update();
    rtp::Frame f = MakeFrame(cam, cam, LOpt()); passes.Bind(list.Get(), f); ID3D12Resource* none[6] = {};
    { ID3D12Resource* g[3] = { gDepth.Get(), gNormal.Get(), gMotion.Get() }; for (ID3D12Resource* r : g) Transition(r, kRead, kWrite);
      passes.Custom(list.Get(), psoGarbage.Get(), "(test) garbage", TW, TH, none, g, 0, 0, false); for (ID3D12Resource* r : g) Transition(r, kWrite, kRead); }
    { ID3D12Resource* g[3] = { gAlbedo.Get(), gMaterial.Get(), nullptr }; for (int i = 0; i < 2; ++i) Transition(g[i], kRead, kWrite);
      passes.Custom(list.Get(), psoGarbage.Get(), "(test) garbage", TW, TH, none, g, 1, 0, false); for (int i = 0; i < 2; ++i) Transition(g[i], kWrite, kRead); }
    Run();
}

// ---- the game's lamp shader, drawn as the game draws it: one additive pass a light into two targets --------------------
static void InitGamePs()
{
    D3D12_DESCRIPTOR_RANGE r = {}; r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r.NumDescriptors = 4;
    D3D12_ROOT_PARAMETER p[3] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 2; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].Descriptor.ShaderRegister = 12; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &r; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC s[4] = {}; for (int i = 0; i < 4; ++i) { s[i].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT; s[i].AddressU = s[i].AddressV = s[i].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; s[i].ShaderRegister = i; s[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL; }
    D3D12_ROOT_SIGNATURE_DESC rd = {}; rd.NumParameters = 3; rd.pParameters = p; rd.NumStaticSamplers = 4; rd.pStaticSamplers = s;
    ComPtr<ID3DBlob> blob, err; Check(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err), "game shader root signature");
    Check(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&psRoot)), "game shader root signature");
    static const struct { const unsigned char* code; size_t size; } ps[8] = { { kDfGame0, sizeof kDfGame0 }, { kDfGame1, sizeof kDfGame1 }, { kDfGame2, sizeof kDfGame2 }, { kDfGame3, sizeof kDfGame3 },
        { kDfGame4, sizeof kDfGame4 }, { kDfGame5, sizeof kDfGame5 }, { kDfGame6, sizeof kDfGame6 }, { kDfGame7, sizeof kDfGame7 } };
    for (int i = 0; i < 8; ++i) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {}; d.pRootSignature = psRoot.Get(); d.VS.pShaderBytecode = kLtFullscreenVs; d.VS.BytecodeLength = sizeof kLtFullscreenVs; d.PS.pShaderBytecode = ps[i].code; d.PS.BytecodeLength = ps[i].size;
        for (int t = 0; t < 2; ++t) { auto& b = d.BlendState.RenderTarget[t]; b.BlendEnable = TRUE; b.SrcBlend = b.DestBlend = b.SrcBlendAlpha = b.DestBlendAlpha = D3D12_BLEND_ONE; b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD; b.RenderTargetWriteMask = 15; }
        d.BlendState.IndependentBlendEnable = TRUE; d.SampleMask = ~0u; d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; d.NumRenderTargets = 2; d.RTVFormats[0] = d.RTVFormats[1] = DXGI_FORMAT_R16G16B16A16_FLOAT; d.SampleDesc.Count = 1;
        Check(dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&psPso[i])), "game shader pipeline");
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 4; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE; Check(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&psSrvHeap)), "heap");
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 2; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE; Check(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&psRtvHeap)), "heap");
    // (the two targets drawn into have the rectangle's size; the G-buffer is read from the corner of the larger targets, as the game's shader does it: through its ratio row)
    ref33 = Texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kRead); ref34 = Texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, kRead);
    psCb = Buffer(64 * 1024, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ); Check(psCb->Map(0, nullptr, reinterpret_cast<void**>(&psCbAt)), "map");
    UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV); ID3D12Resource* tex[4] = { gAlbedo.Get(), gNormal.Get(), gMaterial.Get(), gDepth.Get() };
    for (int i = 0; i < 4; ++i) { D3D12_CPU_DESCRIPTOR_HANDLE h = psSrvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * inc; dev->CreateShaderResourceView(tex[i], nullptr, h); }
    inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    { D3D12_CPU_DESCRIPTOR_HANDLE h = psRtvHeap->GetCPUDescriptorHandleForHeapStart(); dev->CreateRenderTargetView(ref33.Get(), nullptr, h); h.ptr += inc; dev->CreateRenderTargetView(ref34.Get(), nullptr, h); }
}
// Draws the current lamps (at most 64, none of them attenuation-only) over the G-buffer of the last LFrame with the
// game's shader, with the constants the game would set (view space, as BSDFLightShader does). Runs the list.
static void DrawGameLamps(const Camera& cam)
{
    V3 f = Norm(cam.target - cam.eye), r = Norm(Cross(f, { 0, 0, 1 })), u = Cross(r, f);
    auto toView = [&](V3 p, bool point) { if (point) p = p - cam.eye; return V3{ Dot(r, p), Dot(u, p), Dot(f, p) }; };
    ID3D12Resource* tex[4] = { gAlbedo.Get(), gNormal.Get(), gMaterial.Get(), gDepth.Get() };
    for (ID3D12Resource* t : tex) Transition(t, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(ref33.Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET); Transition(ref34.Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = psRtvHeap->GetCPUDescriptorHandleForHeapStart(), rtv2 = rtv; rtv2.ptr += dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const float zero[4] = {}; list->ClearRenderTargetView(rtv, zero, 0, nullptr); list->ClearRenderTargetView(rtv2, zero, 0, nullptr);
    list->OMSetRenderTargets(2, &rtv, TRUE, nullptr);
    D3D12_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 }; D3D12_RECT sc = { 0, 0, (LONG)W, (LONG)H }; list->RSSetViewports(1, &vp); list->RSSetScissorRects(1, &sc);
    ID3D12DescriptorHeap* heaps[] = { psSrvHeap.Get() }; list->SetDescriptorHeaps(1, heaps); list->SetGraphicsRootSignature(psRoot.Get());
    list->SetGraphicsRootDescriptorTable(2, psSrvHeap->GetGPUDescriptorHandleForHeapStart()); list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const double t = std::tan(cam.fov * kPi / 180 / 2), a = (double)W / H, A = kFar / (kFar - kNear), B = -kFar * kNear / (kFar - kNear);
    const float fa = (float)W / H, fA = kFpFar / (kFpFar - kFpNear), fB = -kFpFar * kFpNear / (kFpFar - kFpNear);
    for (size_t i = 0; i < lamps.size() && i < 64; ++i) {
        const rtp::Light& l = lamps[i]; float c2[32][4] = {}, c12[32][4] = {};
        c2[0][0] = 1.0f / W; c2[0][1] = 1.0f / H; c2[22][0] = (float)W / TW; c2[22][1] = (float)H / TH;
        V3 pv = toView({ l.pos[0], l.pos[1], l.pos[2] }, true), av = toView({ l.axis[0], l.axis[1], l.axis[2] }, false);
        memcpy(c2[1], &pv, 12); c2[1][3] = l.radius; memcpy(c2[2], l.color, 12); memcpy(c2[3], l.atten, 12); memcpy(c2[5], &av, 12); c2[5][3] = l.cosOuter; c2[20][0] = l.exponent;
        const float world[16] = { (float)(a * t), 0, 0, 0,  0, (float)t, 0, 0,  0, 0, 0, 1,  0, 0, (float)(1 / B), (float)(-A / B) }; memcpy(c12[20], world, sizeof world);
        const float fp[16] = { fa * kFpTan, 0, 0, 0,  0, kFpTan, 0, 0,  0, 0, 0, 1,  0, 0, 1 / fB, -fA / fB }; memcpy(c12[24], fp, sizeof fp);
        memcpy(c12[28], kHairScale, 16); memcpy(c12[29], kHairShift, 16);
        memcpy(psCbAt + i * 1024, c2, 512); memcpy(psCbAt + i * 1024 + 512, c12, 512);
        int v = (l.flags & rtp::LIGHT_SPOT) ? 1 : 0; if (l.flags & rtp::LIGHT_SPECULAR) v |= (l.flags & rtp::LIGHT_NOROUGH) ? 4 : (l.flags & rtp::LIGHT_NORIM) ? 6 : 2;
        list->SetPipelineState(psPso[v].Get());
        list->SetGraphicsRootConstantBufferView(0, psCb->GetGPUVirtualAddress() + i * 1024); list->SetGraphicsRootConstantBufferView(1, psCb->GetGPUVirtualAddress() + i * 1024 + 512);
        list->DrawInstanced(3, 1, 0, 0);
    }
    for (ID3D12Resource* x : tex) Transition(x, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
    Transition(ref33.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead); Transition(ref34.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
    Run();
}

// ---- measures --------------------------------------------------------------------------------------------------------
static Img albedoImg;
// What the game's composite shows of the lamps at a pixel: albedo x 3 x target 33 + target 34 (luma).
static float Shown(const Img& d, const Img& s, int x, int y) { const float* a = albedoImg.at(x, y); const float* p = d.at(x, y); const float* q = s.at(x, y);
    return 0.2126f * (a[0] * 3 * p[0] + q[0]) + 0.7152f * (a[1] * 3 * p[1] + q[1]) + 0.0722f * (a[2] * 3 * p[2] + q[2]); }
struct Pic { Img d, s; };
static Pic Result() { Pic p; p.d = RB(passes.LightsDiffuse()); p.s = RB(passes.LightsSpecular()); return p; }
struct Diff { double rel, worstBlock, mean; };   // sum |a - ref| / sum ref of what is shown; the worst 16 x 16 block: its mean difference over (its reference mean + the picture's mean)
static Diff Compare(const Pic& a, const Pic& ref)
{
    double s = 0, r = 0, worst = 0; const int w = a.d.w, h = a.d.h; std::vector<std::pair<double, double>> blocks;
    for (int by = 0; by + 16 <= h; by += 16) for (int bx = 0; bx + 16 <= w; bx += 16) { double d = 0, br = 0;
        for (int j = 0; j < 16; ++j) for (int i = 0; i < 16; ++i) { float va = Shown(a.d, a.s, bx + i, by + j), vr = Shown(ref.d, ref.s, bx + i, by + j); s += std::fabs(va - vr); r += vr; br += vr; d += va - vr; }
        blocks.push_back({ std::fabs(d / 256), br / 256 }); }
    const double mean = r / ((double)(w / 16) * (h / 16) * 256);
    for (auto& b : blocks) worst = (std::max)(worst, b.first / (b.second + mean));
    return { s / r, worst, mean };
}
static Pic Reference(const Camera& cam, LOpt o, UINT rays, int passesN = 1)
{
    Pic sum; o.refRays = rays;
    for (int i = 0; i < passesN; ++i) { o.refIndex = (UINT)i; LFrame(cam, cam, o); Accumulate(sum.d, RB(gRef0.Get())); Accumulate(sum.s, RB(gRef1.Get())); }
    Scale(sum.d, 1.0f / passesN); Scale(sum.s, 1.0f / passesN); return sum;
}
static void SaveShown(const std::string& path, const Pic& p, float gain)
{
    Img im; im.w = p.d.w; im.h = p.d.h; im.p.resize(p.d.p.size());
    for (int y = 0; y < im.h; ++y) for (int x = 0; x < im.w; ++x) { const float* a = albedoImg.at(x, y); for (int k = 0; k < 3; ++k) im.at(x, y)[k] = a[k] * 3 * p.d.at(x, y)[k] + p.s.at(x, y)[k]; }
    SavePng(path, im, 2, gain);
}
static Camera RoomCamera() { Camera c; c.fov = 75; c.eye = { -540, -520, 170 }; c.target = { -60, 120, 80 }; c.Update(); return c; }
// Other programs use this GPU too (the game and other tests run beside this one), and their work in the middle of ours
// counts as a pass's time. So: `rounds` rounds of n frames; of each round a pass's median; of those the least.
static std::map<std::string, double> passBest;
static void LTime(const Camera& cam, const LOpt& o, int n, int rounds = 8)
{
    passBest.clear(); passOrder.clear(); passMs.clear();
    for (int i = 0; i < 12; ++i) LFrame(cam, cam, o);
    for (int r = 0; r < rounds; ++r) {
        passSamples.clear(); timedFrames = 0; timing = true; for (int i = 0; i < n; ++i) LFrame(cam, cam, o); timing = false;
        for (auto& s : passSamples) { std::vector<double>& v = s.second; if (v.empty()) continue; std::sort(v.begin(), v.end()); double med = v[v.size() / 2];
            if (!passBest.count(s.first)) passBest[s.first] = med; else passBest[s.first] = (std::min)(passBest[s.first], med); }
    }
}
static double LTotal(bool print)
{
    double total = 0; for (const std::string& n : passOrder) { if (n == "prep" || !passBest.count(n)) continue; double ms = passBest[n];
        if (print) printf("        %-26s %6.3f ms\n", n.c_str(), ms); total += ms; }
    return total;
}
// ---- 23. the player's own light (F4RHI_PIPBOYSHADOW, F4RHI_PIPBOYLIGHT_MODE; rt_pipboy.h, docs\port\rt_pipboy.md) --------
static void PipboyCheck(const Camera& cam, const std::string& out)
{
    using namespace rtp;
    printf("\n23. the player's own light: at the eye and at its place beside it, the player's instances (mask bit MASK_PLAYER) in the way, steadiness, the flashlight\n");
    const V3 fwd = Norm(cam.target - cam.eye), right = Norm(Cross(fwd, { 0, 0, 1 })), up = Cross(right, fwd);
    const long px = (long)W * H; const bool warp = getenv("RT_WARP") != nullptr;
    PipboyParams pp; pp.mode = 1;
    Light atEye = PointLight(cam.eye, 1600, 1.2f, 1.2f, 1.1f); atEye.flags = LIGHT_SPECULAR;
    Light beside = atEye; PipboyPlace(beside, &cam.eye.x, &right.x, &up.x, &fwd.x, pp);
    const float offset = std::sqrt(Dot(V3{ beside.pos[0], beside.pos[1], beside.pos[2] } - cam.eye, V3{ beside.pos[0], beside.pos[1], beside.pos[2] } - cam.eye));
    objects[iPlayer].on = false; objects[iBody].on = false;
    auto run = [&](const std::vector<Light>& l, const LOpt& o, int frames) { SetLamps(l); passes.ResetHistory(); frameIndex = 110000; for (int i = 0; i < frames; ++i) LFrame(cam, cam, o); return Result(); };
    auto sum = [&](const Pic& p) { double s = 0; for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) s += Shown(p.d, p.s, x, y); return s; };
    LOpt q, noRays; noRays.lsFlags |= LS_NOSHADOW; LOpt own = q; own.pad2 = PipboyConstant(0, 0);
    // (a) shadows seen from the eye
    {
        SetLamps({ atEye }); Pic refEye = Reference(cam, q, 1); albedoImg = RB(gAlbedo.Get()); Pic litEye = run({ atEye }, noRays, 2);
        SetLamps({ beside }); Pic refBeside = Reference(cam, q, 1); Pic litBeside = run({ beside }, noRays, 2);
        double mean = sum(litBeside) / px; long nEye = 0, nBeside = 0; std::vector<unsigned char> mEye((size_t)W * H, 0), mBeside((size_t)W * H, 0);
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) {
            const float a = Shown(litEye.d, litEye.s, x, y), b = Shown(litBeside.d, litBeside.s, x, y);
            if (a > 0.05 * mean && Shown(refEye.d, refEye.s, x, y) < 0.3f * a) { ++nEye; mEye[(size_t)y * W + x] = 1; } if (b > 0.05 * mean && Shown(refBeside.d, refBeside.s, x, y) < 0.3f * b) { ++nBeside; mBeside[(size_t)y * W + x] = 1; } }
        // (a ray's start offset leaves lines one pixel wide along inner corners and outlines, whatever the lamp: a shadow is counted where the pixel and its four neighbours are dark)
        auto solid = [&](const std::vector<unsigned char>& m) { long n = 0; for (int y = 1; y + 1 < (int)H; ++y) for (int x = 1; x + 1 < (int)W; ++x) { const size_t i = (size_t)y * W + x; if (m[i] && m[i - 1] && m[i + 1] && m[i - W] && m[i + W]) ++n; } return n; };
        const long sEye = solid(mEye), sBeside = solid(mBeside);
        Pic p = run({ beside }, own, 32); Diff d = Compare(p, refBeside);
        SaveShown(out + "pipboy_beside_the_eye.png", p, 1); SaveShown(out + "pipboy_at_the_eye_reference.png", refEye, 1);
        Expect(sBeside > 10 * sEye + px / 20000, "brute force: with the light %.1f units beside the eye %ld pixels of the picture lie inside a shadow (under 30 %% of the unshadowed light, and their four neighbours too; %ld without the neighbours); with the light at the eye %ld (%ld): its shadows are behind their casters", offset, sBeside, nBeside, sEye, nEye);
        Expect(d.rel < 0.03, "the pass after 32 frames, the light marked as the player's own: %.2f %% from brute force (limit 3 %%)", 100 * d.rel);
    }
    // (b) the player's instances
    {
        Pic open = run({ beside }, own, 32); const double sOpen = sum(open);
        objects[iPlayer].on = true;
        Pic through = run({ beside }, own, 32), blocked = run({ beside }, q, 32);
        double apart = 0; for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) apart += std::fabs(Shown(through.d, through.s, x, y) - Shown(open.d, open.s, x, y));
        SaveShown(out + "pipboy_player_excluded.png", through, 1); SaveShown(out + "pipboy_player_in_the_way.png", blocked, 1);
        Expect(apart / sOpen < 0.005, "the player's box around the light (mask MASK_PLAYER): with the light marked as the player's own the picture is %.3f %% from the one without the box (limit 0.5 %%)", 100 * apart / sOpen);
        Expect(sum(blocked) / sOpen < 0.02, "the same light not marked: the box keeps the light in, %.2f %% of it reaches the room (limit 2 %%: this is what the mark prevents)", 100 * sum(blocked) / sOpen);
        // every other lamp is still shadowed by the player's instances
        Light behind = PointLight({ -585, -585, 200 }, 1400, 1.3f, 1.2f, 1.1f); behind.flags = LIGHT_SPECULAR;
        SetLamps({ behind }); Pic refOn = Reference(cam, q, 1); objects[iPlayer].on = false; Pic refOff = Reference(cam, q, 1); objects[iPlayer].on = true;
        Pic pBehind = run({ behind }, q, 32); Diff db = Compare(pBehind, refOn);
        Expect(sum(refOn) < 0.9 * sum(refOff) && db.rel < 0.03, "another lamp behind the player: brute force gives the room %.1f %% of its light with the box in the way; the pass is %.2f %% from that (limit 3 %%)", 100 * sum(refOn) / sum(refOff), 100 * db.rel);
        // both lamps in one list, the player's second: its index is what the pass is told
        objects[iPlayer].on = false; SetLamps({ beside }); Pic refBeside = Reference(cam, q, 1); objects[iPlayer].on = true;
        Pic both; Accumulate(both.d, refOn.d); Accumulate(both.d, refBeside.d); Accumulate(both.s, refOn.s); Accumulate(both.s, refBeside.s);
        LOpt second = q; second.pad2 = PipboyConstant(1, 0); Pic pBoth = run({ behind, beside }, second, 32); Diff d2 = Compare(pBoth, both);
        LOpt wrong = q; wrong.pad2 = PipboyConstant(0, 0); Pic pWrong = run({ behind, beside }, wrong, 32);
        Expect(d2.rel < 0.04 && Compare(pWrong, both).rel > 3 * d2.rel, "both lamps: the pass is %.2f %% from (the lamp behind, shadowed by the box) + (the player's light, not) (limit 4 %%); with the other lamp marked instead it is %.1f %% from it", 100 * d2.rel, 100 * Compare(pWrong, both).rel);
        objects[iPlayer].on = false;
    }
    // (c) steadiness, and the cost
    PipboyParams tp; tp.mode = 2;
    auto flicker = [&](LOpt o, const std::vector<Light>& base, int kind) {   // the mean change from one frame to the next over 12 frames, as a share of the picture. kind: 0 nothing moves, 1 the light's place sways, 2 the torch's wanted direction sways (through PipboyAxis)
        SetLamps(base); passes.ResetHistory(); frameIndex = 120000; Pic prev; double s = 0, m = 0; float axis[3] = { 0, 0, 0 };
        for (int i = 0; i < 37; ++i) {
            std::vector<Light> l = base; Light& p = l.back(); const float ph = 6.2831853f * i / 12;
            if (kind == 1) { const V3 dlt = right * (0.4f * std::sin(ph)) + up * (0.25f * std::cos(ph)); p.pos[0] += dlt.x; p.pos[1] += dlt.y; p.pos[2] += dlt.z; }
            if (kind == 2) { const V3 want = Norm(fwd + right * (0.004f * std::sin(ph)) + up * (0.003f * std::cos(ph))); PipboyAxis(axis, &want.x, 1.0f / 60, tp); memcpy(p.axis, axis, 12); }
            SetLamps(l); LFrame(cam, cam, o);
            if (i >= 24) { Pic now = Result(); if (i >= 25) for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float a = Shown(now.d, now.s, x, y); s += std::fabs(a - Shown(prev.d, prev.s, x, y)); m += a; } prev = now; }
        }
        return s / (std::max)(m, 1e-9); };
    {
        LOpt soft = q; soft.pad2 = PipboyConstant(0, pp.size); LOpt raw = soft; raw.raw = true;
        const double still = flicker(soft, { beside }, 0), sway = flicker(soft, { beside }, 1), stillRaw = flicker(raw, { beside }, 0), swayRaw = flicker(raw, { beside }, 1), plain = flicker(q, { beside }, 0);
        Expect(sway <= still * 1.25 + 0.002, "12 frames, a source of radius %.0f: the picture changes %.3f %% a frame with the light still and %.3f %% with its place swaying 0.4 units (limit: a quarter more + 0.2 %%; a fixed lamp that is a point: %.3f %%)", pp.size, 100 * still, 100 * sway, 100 * plain);
        Expect(swayRaw <= stillRaw * 1.25 + 0.002, "the same raw (one-ray estimates, as handed to Ray Reconstruction): %.3f %% still, %.3f %% swaying", 100 * stillRaw, 100 * swayRaw);
        // the soft edge: more pixels in a half shadow than with a point
        // the soft edge: the player's own source radius against brute force with every lamp given that radius (16 rays, 4 passes), and against a point
        LOpt asAll = q; asAll.lightSize = pp.size; SetLamps({ beside }); Pic refSoft = Reference(cam, asAll, 16, 4), refHard = Reference(cam, q, 1); Pic softP = run({ beside }, soft, 32);
        const Diff ds = Compare(softP, refSoft), dh = Compare(softP, refHard), apart = Compare(refSoft, refHard);
        Expect(ds.rel < 0.03 && ds.rel <= dh.rel + 0.002, "a source of radius %.0f for this light alone (the lamps' own stays 0): the pass is %.2f %% from brute force with that source and %.2f %% from brute force with a point (the two are %.2f %% apart)", pp.size, 100 * ds.rel, 100 * dh.rel, 100 * apart.rel);
        if (!warp) { std::vector<Light> l = RoomLamps(200, true); l.push_back(beside); SetLamps(l); double ms[2], tr[2]; LOpt mark = q; mark.pad2 = PipboyConstant((UINT)l.size() - 1, pp.size);
            for (int k = 0; k < 2; ++k) { passes.LightsRelease(); passes.ResetHistory(); LTime(cam, k ? mark : q, 30); ms[k] = LTotal(false); tr[k] = passBest.count("lights trace") ? passBest["lights trace"] : 0; }
            Expect(tr[1] < tr[0] * 1.1 + 0.05, "cost at %ux%u, 200 lamps and the player's: the trace %.3f ms with the light marked as the player's own against %.3f ms without (limit: a tenth more + 0.05 ms); the whole pass %.3f against %.3f ms", W, H, tr[1], tr[0], ms[1], ms[0]);
            passes.LightsRelease(); passes.ResetHistory(); }
        else printf("    (the software adapter: no timing)\n");
    }
    // (d) the flashlight
    {
        const float d2r = 0.01745329252f, co = std::cos(tp.outerDeg * d2r), ci = std::cos(tp.innerDeg * d2r);
        PipboyParams free = tp; free.gain = 1000; float worstStep = 0; bool rising = true;
        for (int i = 1; i <= 2000; ++i) { const float a = PipboyCone((i - 1) / 2000.0f, co, ci, tp.spill), b = PipboyCone(i / 2000.0f, co, ci, tp.spill); if (b < a - 1e-6f) rising = false; worstStep = (std::max)(worstStep, b - a); }
        Expect(rising && worstStep < 0.02f && PipboyCone(1, co, ci, tp.spill) == 1 && PipboyCone(-0.01f, co, ci, tp.spill) == 0 && PipboyCone(0, co, ci, tp.spill) == 0 && std::fabs(PipboyCone(co, co, ci, tp.spill) - tp.spill) < 1e-4f,
               "the cone (%.0f degrees, full inside %.0f, spill %.2f): never falls toward the axis, the largest step over 1/2000 of the cosine is %.4f (limit 0.02: no hard edge), 1 on the axis, the spill's level at the edge, 0 at the side and behind", tp.outerDeg, tp.innerDeg, tp.spill, worstStep);
        Expect(PipboyGain(tp) == tp.gain && PipboyGain(free) > 6 && PipboyGain(free) < 20, "strength: x %.2f (the switch's most); the same output as the sphere would be x %.1f", PipboyGain(tp), PipboyGain(free));
        { float axis[3] = { 0, 1, 0 }; const float want[3] = { 0.1736f, 0.9848f, 0 }; PipboyAxis(axis, want, tp.follow, tp); const float part = std::asin(axis[0]) / (10 * d2r);   // a turn of 10 degrees, one time constant later
          float cut[3] = { 0, 1, 0 }; const float back[3] = { 0, -1, 0 }; PipboyAxis(cut, back, 0.016f, tp); float first[3] = { 0, 0, 0 }; PipboyAxis(first, want, 0.016f, tp);
          Expect(part > 0.55f && part < 0.7f && cut[1] == -1 && std::fabs(first[0] - want[0]) < 1e-4f, "the axis: %.0f %% of a 10-degree turn after %.2f s, a half turn at once, the first frame at the view direction", 100 * part, tp.follow); }
        // the pass against the same formula on the CPU: a torch with no N.L (attenuation only), unshadowed, in the middle of the room
        Light t = PointLight({ -200, -100, 150 }, 500, 1.0f, 0.9f, 0.8f); const float ax[3] = { 0.6f, 0.8f, 0 }; PipboyTorch(t, ax, tp); t.flags |= LIGHT_FLAT; t.flags &= ~(UINT)LIGHT_SPECULAR;
        Pic p = run({ t }, noRays, 2); Img dp = RB(gDepth.Get()); albedoImg = RB(gAlbedo.Get());
        double err = 0, total = 0; long behind = 0, behindLit = 0, edge = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (!(d > kDepthMin && d < 0.99999f)) continue;
            const V3 w = cam.Unproject(x + 0.5f, y + 0.5f, d), to = w - V3{ t.pos[0], t.pos[1], t.pos[2] }; const float dist = std::sqrt(Dot(to, to)), c = Dot(to, V3{ ax[0], ax[1], ax[2] }) / (std::max)(dist, 1e-3f);
            const float v = Shown(p.d, p.s, x, y); if (c < -0.02f) { ++behind; if (v > 1e-6f) ++behindLit; }
            if (dist > t.radius * 0.98f || std::fabs(c) < 0.02f) continue;   // (the edge of the reach and of the half space: a pixel's centre is not its depth sample to the last digit)
            const float xr = dist / t.radius, att = std::pow(1 - xr, 2.2f) * PipboyCone(c, co, ci, tp.spill); const float* a = albedoImg.at(x, y);
            const float want = att > 0.001f ? att * (0.2126f * a[0] * t.color[0] + 0.7152f * a[1] * t.color[1] + 0.0722f * a[2] * t.color[2]) : 0;
            err += std::fabs(v - want); total += want; if (c > co && c < ci) ++edge; }
        SaveShown(out + "pipboy_flashlight_cone.png", p, 1);
        Expect(behind > px / 200 && behindLit == 0, "the flashlight in the middle of the room: %ld pixels of the picture lie behind it, %ld of them get light", behind, behindLit);
        Expect(total > 0 && err / total < 0.02 && edge > px / 400, "the pass against the cone's formula on the CPU (rtp::PipboyCone, the game's falloff, no N.L): %.2f %% apart over the lit pixels (limit 2 %%); %ld pixels lie in the soft edge between the two angles", 100 * err / (std::max)(total, 1e-9), edge);
        // the player's light as a flashlight from beside the eye: shadows against brute force, and steadiness with the view direction swaying a quarter of a degree
        Light torch = beside; PipboyTorch(torch, &fwd.x, tp);
        SetLamps({ torch }); Pic ref = Reference(cam, q, 1); Pic pt = run({ torch }, own, 32); Diff d = Compare(pt, ref);
        SaveShown(out + "pipboy_flashlight.png", pt, 1); SaveShown(out + "pipboy_flashlight_reference.png", ref, 1);
        Expect(d.rel < 0.03, "the flashlight from beside the eye, after 32 frames: %.2f %% from brute force (limit 3 %%)", 100 * d.rel);
        LOpt soft = q; soft.pad2 = PipboyConstant(0, tp.size); LOpt raw = soft; raw.raw = true;
        const double still = flicker(soft, { torch }, 0), sway = flicker(soft, { torch }, 2), stillRaw = flicker(raw, { torch }, 0), swayRaw = flicker(raw, { torch }, 2);
        Expect(sway <= still * 1.25 + 0.002 && swayRaw <= stillRaw * 1.25 + 0.002, "12 frames: the picture changes %.3f %% a frame with the flashlight still and %.3f %% with the view direction swaying (raw: %.3f %% and %.3f %%; limit: a quarter more + 0.2 %%)", 100 * still, 100 * sway, 100 * stillRaw, 100 * swayRaw);
    }
    // (e) first-person pixels (the arms, the weapon: here the ball before the camera) and the light: rtp::PipboyOptions
    {
        enum { kGameRec = 3000 };   // a record of the light buffer no list holds: the light where and as the game has it
        Light game = PointLight(cam.eye - fwd * 300 + up * 60, 1600, 0.9f, 1.0f, 0.8f); game.flags = LIGHT_SPECULAR;
        LOpt fb = noRays; fb.fpBall = true; fb.pad2 = PipboyConstant(0, 0);   // (no rays: the pictures are exact, frame for frame)
        LOpt asPlaced = fb; asPlaced.pad1 = PipboyOptions(2, 1, 0); LOpt none = fb; none.pad1 = PipboyOptions(0, 1, 0); LOpt asGame = fb; asGame.pad1 = PipboyOptions(1, 1, kGameRec);
        LOpt plain = noRays; plain.fpBall = true;
        memcpy(lightAt + kGameRec, &game, sizeof game);
        Pic pPlaced = run({ beside }, asPlaced, 2), pNone = run({ beside }, none, 2), pGame = run({ beside }, asGame, 2), pAlone = run({ game }, plain, 2);
        Img dp = RB(gDepth.Get()); albedoImg = RB(gAlbedo.Get());
        long fp = 0; double sPlaced = 0, sNone = 0, sGame = 0, sAlone = 0, dGame = 0, dWorld = 0, sWorld = 0; float topPlaced = 0, topGame = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (d >= 0.99999f) continue;
            const float a = Shown(pPlaced.d, pPlaced.s, x, y), n = Shown(pNone.d, pNone.s, x, y), g = Shown(pGame.d, pGame.s, x, y), al = Shown(pAlone.d, pAlone.s, x, y);
            if (d <= kDepthMin) { ++fp; sPlaced += a; sNone += n; sGame += g; sAlone += al; dGame += std::fabs(g - al); topPlaced = (std::max)(topPlaced, a); topGame = (std::max)(topGame, g); }
            else { sWorld += a; dWorld += std::fabs(n - a) + std::fabs(g - a); } }
        SaveShown(out + "pipboy_fp_as_placed.png", pPlaced, 1); SaveShown(out + "pipboy_fp_as_the_game.png", pGame, 1); SaveShown(out + "pipboy_fp_none.png", pNone, 1);
        Expect(fp > px / 2000 && sPlaced > 0 && sNone == 0, "%ld first-person pixels: lit from the pass's place they show %.4f a pixel (the brightest %.3f); with rtp::PipboyOptions 0 the player's light gives them nothing (sum %.6f)", fp, sPlaced / (std::max)(fp, 1L), topPlaced, sNone);
        Expect(sAlone > 0 && dGame / sAlone < 1e-4, "with PipboyOptions 1 they show what the light gives them where the game has it (record %d, a lamp 300 units behind): %.5f %% from a picture of that lamp alone; %.4f a pixel, the brightest %.3f", (int)kGameRec, 100 * dGame / (std::max)(sAlone, 1e-9), sGame / (std::max)(fp, 1L), topGame);
        Expect(dWorld / sWorld < 1e-6, "every other pixel is the same in all three (%.7f %% apart)", 100 * dWorld / (std::max)(sWorld, 1e-9));
    }
    // (f) the light's rays every other frame where it is the pixel's main lamp (PipboyOptions' stride 2): denoised and raw
    {
        LOpt each = q; each.pad2 = PipboyConstant(0, pp.size); each.pad1 = PipboyOptions(2, 1, 0); LOpt half2 = each; half2.pad1 = PipboyOptions(2, 2, 0);
        LOpt eachRaw = each; eachRaw.raw = true; LOpt halfRaw = half2; halfRaw.raw = true;
        LOpt asAll = q; asAll.lightSize = pp.size; SetLamps({ beside }); Pic refSoft = Reference(cam, asAll, 16, 4);
        Pic pEach = run({ beside }, each, 32), pHalf = run({ beside }, half2, 32); const Diff de = Compare(pEach, refSoft), dh = Compare(pHalf, refSoft);
        Expect(dh.rel < 0.03 && dh.rel < de.rel + 0.005, "denoised, 32 frames: %.2f %% from brute force with the ray every other frame, %.2f %% with it every frame (limits 3 %%, and half a point more)", 100 * dh.rel, 100 * de.rel);
        auto mean = [&](const LOpt& o) { SetLamps({ beside }); passes.ResetHistory(); frameIndex = 130000; for (int i = 0; i < 4; ++i) LFrame(cam, cam, o);
            Pic sum2; for (int i = 0; i < 64; ++i) { LFrame(cam, cam, o); Pic p = Result(); Accumulate(sum2.d, p.d); Accumulate(sum2.s, p.s); } Scale(sum2.d, 1 / 64.0f); Scale(sum2.s, 1 / 64.0f); return sum2; };
        const Diff me = Compare(mean(eachRaw), refSoft), mh = Compare(mean(halfRaw), refSoft);
        Expect(mh.rel < 0.03 && mh.rel < me.rel + 0.005, "raw (as handed to Ray Reconstruction): the mean of 64 frames is %.2f %% from brute force with the ray every other frame, %.2f %% with it every frame (limits 3 %%, and half a point more): handing last frame's estimate on leaves the mean where it was", 100 * mh.rel, 100 * me.rel);
        const double fe = flicker(each, { beside }, 0), fh = flicker(half2, { beside }, 0), fer = flicker(eachRaw, { beside }, 0), fhr = flicker(halfRaw, { beside }, 0), fhs = flicker(half2, { beside }, 1), fhrs = flicker(halfRaw, { beside }, 1);
        Expect(fh <= fe * 1.25 + 0.002 && fhr <= fer * 1.25 + 0.002 && fhs <= fh * 1.25 + 0.002 && fhrs <= fhr * 1.25 + 0.002, "12 frames: the picture changes %.3f %% a frame with the ray every other frame against %.3f %% (raw: %.3f %% against %.3f %%); with the light's place swaying %.3f %% (raw %.3f %%) (limit: a quarter more + 0.2 %%)", 100 * fh, 100 * fe, 100 * fhr, 100 * fer, 100 * fhs, 100 * fhrs);
        if (!warp) { double tr[4], ms[4]; const LOpt* o4[4] = { &each, &half2, &eachRaw, &halfRaw }; SetLamps({ beside });
            for (int k = 0; k < 4; ++k) { passes.LightsRelease(); passes.ResetHistory(); LTime(cam, *o4[k], 30); ms[k] = LTotal(false); tr[k] = passBest.count("lights trace") ? passBest["lights trace"] : 0; }
            LOpt off = q; off.raw = true; SetLamps(RoomLamps(20, false)); passes.LightsRelease(); passes.ResetHistory(); LTime(cam, off, 30); const double base = LTotal(false);
            printf("    cost at %ux%u, the player's light alone in the room (every pixel's main lamp): denoised, the trace %.3f ms every frame and %.3f ms every other (whole pass %.3f and %.3f ms); raw, the trace %.3f and %.3f ms (whole pass %.3f and %.3f ms); for scale, 20 room lamps raw: %.3f ms\n", W, H, tr[0], tr[1], ms[0], ms[1], tr[2], tr[3], ms[2], ms[3], base);
            Expect(tr[1] < tr[0] + 0.02 && ms[3] < ms[2] + 0.05, "every other frame is not dearer than every frame by more than the looking-up costs here (this room's rays are cheap: the game has to say what is saved): denoised trace %.3f against %.3f ms (limit + 0.02), raw pass %.3f against %.3f ms (limit + 0.05)", tr[1], tr[0], ms[3], ms[2]);
            passes.LightsRelease(); passes.ResetHistory(); }
        else printf("    (the software adapter: no timing)\n");
    }
    objects[iPlayer].on = false; SetLamps(RoomLamps(20, false)); passes.ResetHistory(); LFrame(cam, cam, LOpt()); albedoImg = RB(gAlbedo.Get());
}
#include "lights_test_gobo.inl"   // check 24
int main(int argc, char** argv)
{
    std::string out = ".local\\lights_test"; bool timeOnly = false, pipOnly = false, goboOnly = false;   // -pipboy: check 23 alone (with RT_WARP=1 and a small -size it runs on the software adapter)
    W = 2560; H = 1440;   // the default: 3840 x 2160 at DLSS quality (rt_test.cpp's own default is the full 3840 x 2160)
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-time")) timeOnly = true; else if (!strcmp(argv[i], "-pipboy")) pipOnly = true; else if (!strcmp(argv[i], "-gobo")) goboOnly = true; else if (!strcmp(argv[i], "-size") && i + 2 < argc) { W = (UINT)atoi(argv[i + 1]); H = (UINT)atoi(argv[i + 2]); i += 2; }
        else if (!strcmp(argv[i], "-target") && i + 2 < argc) { TW = (UINT)atoi(argv[i + 1]); TH = (UINT)atoi(argv[i + 2]); i += 2; } else out = argv[i]; }
    if (TW < W) TW = W; if (TH < H) TH = H;   RW = W; RH = H;   // (rt_test.cpp's helpers: here W x H is the rendered rectangle and the camera's picture, TW x TH the targets)
    CreateDirectoryA(".local", nullptr); CreateDirectoryA(out.c_str(), nullptr); out += "\\"; setvbuf(stdout, nullptr, _IONBF, 0);
    {
        ComPtr<IDXGIFactory6> factory; Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory"); ComPtr<IDXGIAdapter1> adapter, pick;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) { DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d); if (wcsstr(d.Description, getenv("RT_WARP") ? L"Microsoft Basic Render" : L"NVIDIA")) { pick = adapter; gCard = d.Description; printf("adapter: %ls\n", d.Description); break; } }
        if (!pick) { printf("FAILED: no adapter named NVIDIA\n"); return 2; }
        Check(D3D12CreateDevice(pick.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&dev)), "device");
        D3D12_COMMAND_QUEUE_DESC q = {}; Check(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "queue");
        Check(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)), "allocator");
        Check(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)), "list");
        Check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence"); fenceEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }
    if (!passes.Init(dev.Get(), TW, TH, 16)) { printf("FAILED: passes.Init: %s\n", passes.Error()); return 2; }
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = passes.RootSignature();
        d.CS.pShaderBytecode = kLtGbufferCs; d.CS.BytecodeLength = sizeof kLtGbufferCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoG1)), "g-buffer pipeline");
        d.CS.pShaderBytecode = kLtGbuffer2Cs; d.CS.BytecodeLength = sizeof kLtGbuffer2Cs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoG2)), "g-buffer 2 pipeline");
        d.CS.pShaderBytecode = kLtReferenceCs; d.CS.BytecodeLength = sizeof kLtReferenceCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoRef)), "reference pipeline");
        d.CS.pShaderBytecode = kLtGarbageCs; d.CS.BytecodeLength = sizeof kLtGarbageCs; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&psoGarbage)), "garbage pipeline");
        D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 64; Check(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&queryHeap)), "query heap");
        queryBuffer = Buffer(64 * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        passes.mark = [](ID3D12GraphicsCommandList4* l, const char* name) { if (timing && queryCount && queryCount < 64) { l->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryCount++); queryNames.push_back(name); } };
    }
    const D3D12_RESOURCE_FLAGS UA = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS; const DXGI_FORMAT F = DXGI_FORMAT_R16G16B16A16_FLOAT;
    gDepth = Texture(TW, TH, DXGI_FORMAT_R32_FLOAT, UA, kRead); gNormal = Texture(TW, TH, DXGI_FORMAT_R16G16_UNORM, UA, kRead); gMotion = Texture(TW, TH, DXGI_FORMAT_R16G16_FLOAT, UA, kRead);
    gAlbedo = Texture(TW, TH, F, UA, kRead); gMaterial = Texture(TW, TH, F, UA, kRead); gRef0 = Texture(W, H, F, UA, kRead); gRef1 = Texture(W, H, F, UA, kRead); gRef2 = Texture(W, H, F, UA, kRead);
    BuildRoom(); InitGamePs();
    Camera cam = RoomCamera();
    Garbage();
    printf("scene: %zu objects; rendered rectangle %ux%u, the top-left of targets %ux%u (which hold garbage elsewhere)\n", objects.size(), W, H, TW, TH);
    auto timings = [&]() {
        const bool quality = (UINT64)W * H <= 2560ull * 1440; const double limit = quality ? CardLimit(1.5, 2.15) : CardLimit(4.0, 5.0);   // (4090, quality: 1.18, 1.91, 1.94 ms)
        printf("\n10. GPU time, rectangle %ux%u of targets %ux%u, one shadow ray a pixel (8 rounds of 30 frames; of each round a pass's median, of those the least - the game and other tests share the card; the geometry pass 'prep' is shared with the other ray tracing passes and left out). As shipped: both shares denoised at half resolution\n", W, H, TW, TH);
        double ms[3] = {}; const UINT counts[3] = { 20, 200, 1000 };
        for (int k = 0; k < 3; ++k) { SetLamps(RoomLamps(counts[k], true)); passes.LightsRelease(); passes.ResetHistory(); LOpt o; LTime(cam, o, 30);
            for (int again = 0; again < 3 && LTotal(false) > limit; ++again) LTime(cam, o, 30);   // (something else had the card: measured again)
            printf("    %u lamps (+3 in the closet); most lights in one grid cell %u; %s\n", counts[k], maxCell, maxCell > o.candidates ? "32 looked at a pixel, the unshadowed light averaged over frames" : "every light of the cell looked at");
            ms[k] = LTotal(true); printf("        all of the lights' pass    %6.3f ms; its textures %.0f MB\n", ms[k], passes.LightsBytes() / 1048576.0); }
        SetLamps(RoomLamps(200, true));
        struct V { const char* name; LOpt o; } v[7]; 
        v[0].name = "as shipped"; v[1].name = "shares denoised at full resolution (as before)"; v[1].o.half = false;
        v[2].name = "half resolution, one chain (specular follows diffuse)"; v[2].o.specular = false;
        v[3].name = "half resolution, two filter steps instead of three"; v[3].o.atrous = 2;
        v[4].name = "half resolution, one chain, two filter steps"; v[4].o.specular = false; v[4].o.atrous = 2;
        v[5].name = "full resolution, one chain"; v[5].o.half = false; v[5].o.specular = false;
        v[6].name = "raw (no denoiser, nothing carried over)"; v[6].o.raw = true;
        printf("    200 lamps, each way of denoising:\n");
        for (V& x : v) { passes.LightsRelease(); passes.ResetHistory(); LTime(cam, x.o, 30); printf("        %-52s %6.3f ms; textures %4.0f MB\n", x.name, LTotal(false), passes.LightsBytes() / 1048576.0); }
        { LOpt sg; sg.signal = true; sg.lightSize = 6; passes.LightsRelease(); passes.ResetHistory(); LTime(cam, sg, 30); double tr = passBest.count("lights trace") ? passBest["lights trace"] : 0;
          LOpt pl; pl.lightSize = 6; passes.LightsRelease(); passes.ResetHistory(); LTime(cam, pl, 30);
          printf("        the trace when it also writes the signal for SIGMA (the nearest occluder is found, not the first): %.3f ms against %.3f ms\n", tr, passBest.count("lights trace") ? passBest["lights trace"] : 0); }
        passes.LightsRelease(); passes.ResetHistory();
        Expect(ms[0] < limit && ms[1] < limit && ms[2] < limit, "the pass costs %.2f / %.2f / %.2f ms with 20 / 200 / 1,000 lamps (at this size: %s)", ms[0], ms[1], ms[2], LimitText(limit).c_str());
        Expect(ms[2] < ms[0] * 3, "50 times the lamps cost %.2f times the time (the cost follows lights a pixel, not lights)", ms[2] / ms[0]);
    };
    if (pipOnly || goboOnly) { if (pipOnly) PipboyCheck(cam, out); if (goboOnly) GoboCheck(cam, out); printf("\n%s (%d failed). Pictures in %s\n", failures ? "FAILED" : "ALL PASSED", failures, out.c_str()); return failures ? 1 : 0; }
    if (timeOnly) { timings(); printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures); return failures ? 1 : 0; }

    // ---- 1. the look: against the game's lamp shader -----------------------------------------------------------------
    printf("\n1. the look, no rays: the pass against the game's own lamp pixel shader (df_light.hlsl, parity build), light by light\n");
    Img depth, material;
    {
        std::vector<rtp::Light> set; unsigned seed = 99; auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; };
        for (int i = 0; i < 16; ++i) { V3 p = { -560 + rnd() * 700, -560 + rnd() * 1100, 100 + rnd() * 180 }; if (i == 0) p = cam.eye + V3{ 30, 40, 20 }; if (i == 1) p = cam.eye + V3{ -20, 60, -30 };   // two near the camera: they light the first-person ball
            rtp::Light a = PointLight(p, 500 + 300 * rnd(), 0.4f + rnd(), 0.4f + rnd(), 0.4f + rnd());
            if (i & 1) a = Spot(a, { rnd() - 0.5f, rnd() - 0.5f, -0.3f - rnd() }, 0.3f + 0.5f * rnd(), 0.5f + 3 * rnd());
            const UINT kinds[4] = { 0, rtp::LIGHT_SPECULAR, rtp::LIGHT_SPECULAR | rtp::LIGHT_NOROUGH, rtp::LIGHT_SPECULAR | rtp::LIGHT_NORIM }; a.flags |= kinds[(i / 2) % 4];
            if (i >= 8) { a.atten[0] = 0.05f * (i - 8); a.atten[1] = 1 - a.atten[0]; a.atten[2] = 0.5f + 0.4f * (i - 8); }
            set.push_back(a); }
        SetLamps(set); passes.ResetHistory();
        LOpt o; o.lsFlags |= rtp::LS_NOSHADOW; o.fpBall = true; LFrame(cam, cam, o);
        Pic mine = Result(); albedoImg = RB(gAlbedo.Get()); depth = RB(gDepth.Get()); material = RB(gMaterial.Get());
        DrawGameLamps(cam); Pic game; game.d = RB(ref33.Get()); game.s = RB(ref34.Get());
        SaveShown(out + "look_pass.png", mine, 1); SaveShown(out + "look_game_shader.png", game, 1);
        // per pixel: |difference| of each target, against the game's value there plus 1 % of the picture's mean
        double meanD = 0, meanS = 0; long n = 0; for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (depth.at(x, y)[0] >= 0.99999f) continue; meanD += Lum(game.d.at(x, y)); meanS += Lum(game.s.at(x, y)); ++n; }
        meanD /= n; meanS /= n;
        struct Group { const char* name; std::vector<float> e; double sum = 0, ref = 0; int shown = 0; } g[3] = { { "world pixels" }, { "the hair material" }, { "first-person pixels" } };
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { float dp = depth.at(x, y)[0]; if (dp >= 0.99999f) continue;
            int k = dp <= kDepthMin ? 2 : std::fabs(material.at(x, y)[3] * 255 - 1) < 0.25f ? 1 : 0; float worst = 0;
            for (int c = 0; c < 3; ++c) { float a = mine.d.at(x, y)[c], b = game.d.at(x, y)[c], e = std::fabs(a - b) / (b + 0.01f * (float)meanD); worst = (std::max)(worst, e); g[k].sum += std::fabs(a - b); g[k].ref += b;
                                          a = mine.s.at(x, y)[c]; b = game.s.at(x, y)[c]; e = std::fabs(a - b) / (b + 0.01f * (float)meanS + 1e-4f); worst = (std::max)(worst, e); g[k].sum += std::fabs(a - b); g[k].ref += b; }
            g[k].e.push_back(worst);
            if (worst > 0.05f && g[k].shown < 6 && (x * 7 + y * 13) % 97 == 0) { ++g[k].shown; printf("    (%s, pixel %d %d: diffuse %.5f %.5f %.5f against %.5f %.5f %.5f, specular %.5f against %.5f; gloss %.3f, depth %.6f)\n", g[k].name, x, y,
                mine.d.at(x, y)[0], mine.d.at(x, y)[1], mine.d.at(x, y)[2], game.d.at(x, y)[0], game.d.at(x, y)[1], game.d.at(x, y)[2], mine.s.at(x, y)[1], game.s.at(x, y)[1], material.at(x, y)[0], dp); } }
        for (Group& q : g) { if (q.e.empty()) { Expect(false, "%s: none in the picture", q.name); continue; }
            size_t at = (size_t)(q.e.size() * 0.999); std::nth_element(q.e.begin(), q.e.begin() + at, q.e.end()); float p999 = q.e[at], mx = *std::max_element(q.e.begin(), q.e.end());
            Expect(q.sum / q.ref < 0.002 && p999 < 0.02, "%s (%zu): summed difference %.4f %% of the game's light; 99.9 %% of pixels within %.2f %%, the worst %.1f %% (limits 0.2 %%, 2 %%)", q.name, q.e.size(), 100 * q.sum / q.ref, 100 * p999, 100 * mx); }
        // an attenuation-only lamp (the game's technique bit 0x800: colour x falloff, a third of it into target 33, no specular)
        rtp::Light flat = PointLight({ -200, 0, 200 }, 700, 0.9f, 0.6f, 0.3f); flat.flags = rtp::LIGHT_FLAT; flat.atten[0] = 0.1f; flat.atten[1] = 0.9f; flat.atten[2] = 1.5f; SetLamps({ flat }); passes.ResetHistory(); o.fpBall = false; LFrame(cam, cam, o);
        Pic fl = Result(); Img dp2 = RB(gDepth.Get()); double worst = 0; int used = 0;
        for (int y = 40; y < (int)H; y += 97) for (int x = 40; x < (int)W; x += 131) { float d = dp2.at(x, y)[0]; if (d >= 0.99999f) continue; V3 p = cam.Unproject(x + 0.5f, y + 0.5f, d) - V3{ -200, 0, 200 }; float dist = std::sqrt(Dot(p, p));
            float att = dist >= 700 ? 0 : std::pow(1 - (std::min)(1.0f, 0.9f * std::pow(dist / 700, 1.5f) + 0.1f), 2.2f); if (att <= 0.001f) att = 0;
            for (int c = 0; c < 3; ++c) worst = (std::max)(worst, (double)std::fabs(fl.d.at(x, y)[c] * 3 - flat.color[c] * att)); worst = (std::max)(worst, (double)fl.s.at(x, y)[0]); ++used; }
        Expect(used > 50 && worst < 0.003, "an attenuation-only lamp is colour x falloff with no specular: worst difference %.5f at %d pixels (limit 0.003)", worst, used);
    }

    // ---- 2. shadows against brute force, 20 lamps --------------------------------------------------------------------
    printf("\n2. 20 lamps (every light of a pixel's cell looked at): against every light with its own ray. Numbers: sum |difference| / sum of the reference, of what the composite shows\n");
    SetLamps(RoomLamps(20, false)); LOpt o; Pic ref20 = Reference(cam, o, 1); Pic unsh; { LOpt n = o; n.lsFlags |= rtp::LS_NOSHADOW; unsh = Reference(cam, n, 1); }
    SaveShown(out + "20_reference.png", ref20, 1); SaveShown(out + "20_unshadowed.png", unsh, 1);
    printf("    most lights in one grid cell: %u\n", maxCell);
    Pic still20; Diff d1 = {}, d32 = {};
    { LOpt r = o; r.denoise = false; passes.ResetHistory(); LFrame(cam, cam, r); Pic raw = Result(); SaveShown(out + "20_1ray_raw.png", raw, 1); Diff d = Compare(raw, ref20); printf("    1 frame, no denoiser      %.4f\n", d.rel); }
    passes.ResetHistory();
    for (int i = 1; i <= 32; ++i) { LFrame(cam, cam, o); if (i == 1 || i == 2 || i == 4 || i == 8 || i == 16 || i == 32) { Pic p = Result(); Diff d = Compare(p, ref20); printf("    denoised, %2d frame%s      %.4f   worst 16x16 block %.4f\n", i, i > 1 ? "s" : " ", d.rel, d.worstBlock);
        if (i == 1) { d1 = d; SaveShown(out + "20_denoised_1.png", p, 1); } if (i == 32) { d32 = d; still20 = p; SaveShown(out + "20_denoised_32.png", p, 1); } } }
    Expect(d32.rel < 0.02 && d32.worstBlock < 0.15, "after 32 frames: %.2f %% from brute force, worst block %.1f %% of the mean (limits 2 %%, 15 %%)", 100 * d32.rel, 100 * d32.worstBlock);
    Expect(d1.rel < 0.06, "the first frame after a cut: %.2f %% (limit 6 %%)", 100 * d1.rel);
    { LFrame(cam, cam, o); Pic next = Result(); Diff d = Compare(next, still20); Expect(d.rel < 0.004, "a still view is steady: frame to frame %.3f %% (limit 0.4 %%)", 100 * d.rel); }

    // ---- 3. where nothing is in the way --------------------------------------------------------------------------------
    {
        // which pixels have a shadow of the reference within 32 pixels of them (every pixel looked at: a crease's shadow is one pixel wide)
        const int w = (int)W, h = (int)H; std::vector<int> row((size_t)w * h), sum((size_t)w * h);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { float a = Shown(ref20.d, ref20.s, x, y), b = Shown(unsh.d, unsh.s, x, y); row[(size_t)y * w + x] = std::fabs(a - b) > 1e-4f * (b + 1e-3f) ? 1 : 0; }
        for (int y = 0; y < h; ++y) { int run = 0; for (int x = 0; x < w + 32; ++x) { if (x < w) run += row[(size_t)y * w + x]; if (x - 65 >= 0 && x - 65 < w) run -= row[(size_t)y * w + x - 65]; if (x - 32 >= 0 && x - 32 < w) sum[(size_t)y * w + x - 32] = run; } }
        for (int x = 0; x < w; ++x) { int run = 0; for (int y = 0; y < h + 32; ++y) { if (y < h) run += sum[(size_t)y * w + x]; if (y - 65 >= 0 && y - 65 < h) run -= sum[(size_t)(y - 65) * w + x]; if (y - 32 >= 0 && y - 32 < h) row[(size_t)(y - 32) * w + x] = run; } }
        long n = 0, exact = 0; double worst = 0;
        for (int y = 32; y < h - 32; ++y) for (int x = 32; x < w - 32; ++x) { if (depth.at(x, y)[0] >= 0.99999f || row[(size_t)y * w + x]) continue;
            ++n; float a = Shown(still20.d, still20.s, x, y), b = Shown(unsh.d, unsh.s, x, y), e = std::fabs(a - b) / (b + 1e-3f); worst = (std::max)(worst, (double)e); if (e < 0.002f) ++exact; }
        Expect(n > 10000 && exact > n * 0.99 && worst < 0.03, "%ld pixels have every lamp in view for 32 pixels around: %.3f %% of them show the unshadowed light to 0.2 %%, the worst is %.2f %% off (limits 99 %%, 3 %%)", n, 100.0 * exact / n, 100 * worst);
    }
    // ---- soft edges ------------------------------------------------------------------------------------------------------
    { LOpt s = o; s.lightSize = 8; Pic refSoft = Reference(cam, s, 16, 4); passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, s); Pic p = Result(); Diff d = Compare(p, refSoft); SaveShown(out + "20_soft_32.png", p, 1); SaveShown(out + "20_soft_reference.png", refSoft, 1);
      Expect(d.rel < 0.02, "lamps of radius 8 (soft edges), 32 frames: %.2f %% from 64 rays a light (limit 2 %%)", 100 * d.rel); }

    // ---- 4. the thin wall ------------------------------------------------------------------------------------------------
    printf("\n4. only the closet's lamps lit (their reach covers the room; the thin wall is all that stops them)\n");
    {
        std::vector<rtp::Light> all = RoomLamps(0, true); SetLamps(all); passes.ResetHistory(); for (int i = 0; i < 8; ++i) LFrame(cam, cam, o);
        Pic p = Result(); LOpt n = o; n.lsFlags |= rtp::LS_NOSHADOW; Pic un = Reference(cam, n, 1); Pic rf = Reference(cam, o, 1);
        double got = 0, would = 0, refSum = 0; float mx = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { float v = Shown(p.d, p.s, x, y); got += v; mx = (std::max)(mx, v); would += Shown(un.d, un.s, x, y); refSum += Shown(rf.d, rf.s, x, y); }
        SaveShown(out + "closet_only.png", p, 1);
        Expect(would > 0 && got / would < 1e-4 && refSum / would < 1e-4, "of the light that would arrive without the wall, %.5f %% arrives (brute force: %.5f %%); brightest pixel %.5f (limit 0.01 %%)", 100 * got / would, 100 * refSum / would, mx);
    }

    // ---- 5. many lamps ---------------------------------------------------------------------------------------------------
    printf("\n5. many lamps, with the closet's three brighter ones behind the wall\n");
    Pic ref200, still200; Diff still200d = {};
    for (UINT count : { 200u, 1000u }) {
        SetLamps(RoomLamps(count, true)); Pic rf = Reference(cam, o, 1); passes.ResetHistory();
        printf("    %u lamps: most lights in one grid cell %u (%s)\n", count, maxCell, maxCell > o.candidates ? "more than the 32 looked at a pixel: the unshadowed light is an estimate, averaged over frames" : "every one looked at");
        Diff last = {}; Pic p;
        for (int i = 1; i <= 32; ++i) { LFrame(cam, cam, o); if (i == 1 || i == 4 || i == 8 || i == 16 || i == 32) { p = Result(); last = Compare(p, rf); printf("        %2d frame%s  %.4f   worst block %.4f\n", i, i > 1 ? "s" : " ", last.rel, last.worstBlock); } }
        SaveShown(out + (count == 200 ? "200_denoised_32.png" : "1000_denoised_32.png"), p, 1); SaveShown(out + (count == 200 ? "200_reference.png" : "1000_reference.png"), rf, 1);
        Expect(last.rel < (count == 200 ? 0.03 : 0.06), "%u lamps after 32 frames: %.2f %% from brute force, worst block %.1f %% (limit %d %%)", count, 100 * last.rel, 100 * last.worstBlock, count == 200 ? 3 : 6);
        if (count == 200) { ref200 = rf; still200 = p; still200d = last; }
        if (count == 1000) { LOpt c = o; c.candidates = 128; passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, c); Diff d = Compare(Result(), rf); printf("        with 128 lights looked at a pixel: %.4f after 32 frames\n", d.rel); }
    }

    // ---- 6. a moving camera ------------------------------------------------------------------------------------------------
    printf("\n6. 200 lamps, the camera moving 10 units a frame sideways for 16 frames (things come out from behind the pillars)\n");
    SetLamps(RoomLamps(200, true));
    {
        passes.ResetHistory(); Camera prev = cam, c = cam; for (int i = 0; i < 8; ++i) LFrame(cam, cam, o);
        for (int i = 1; i <= 16; ++i) { c = cam; c.eye = cam.eye + V3{ 10.0f * i, -4.0f * i, 0 }; c.target = cam.target + V3{ 10.0f * i, -4.0f * i, 0 }; c.Update(); LFrame(c, prev, o); prev = c; }
        Pic p = Result(); Pic rf = Reference(c, o, 1); albedoImg = RB(gAlbedo.Get()); Diff d = Compare(p, rf); SaveShown(out + "200_moving_camera.png", p, 1);
        Expect(d.rel < still200d.rel * 2.5 + 0.01, "on the last moving frame: %.2f %% from brute force at that camera, worst block %.1f %% (still: %.2f %%; limit 2.5 x still + 1 %%)", 100 * d.rel, 100 * d.worstBlock, 100 * still200d.rel);
        LFrame(cam, cam, o); albedoImg = RB(gAlbedo.Get());
    }
    // ---- 7. a moving occluder ----------------------------------------------------------------------------------------------
    printf("\n7. 20 lamps, the green box moving 25 units a frame for 6 frames, then standing\n");
    SetLamps(RoomLamps(20, false));
    {
        passes.ResetHistory(); for (int i = 0; i < 16; ++i) LFrame(cam, cam, o);
        LOpt m = o; for (int i = 1; i <= 6; ++i) { m.was = m.shift; m.shift = { 25.0f * i, 10.0f * i, 0 }; LFrame(cam, cam, m); }
        Pic moving = Result(); Img alb = albedoImg; albedoImg = RB(gAlbedo.Get());
        LOpt st = m; st.was = st.shift; Pic rf = Reference(cam, st, 1); Diff d0 = Compare(moving, rf);
        Diff dk = {}; passes.ResetHistory();   // (the reference ran in between: build the same history again)
        for (int i = 0; i < 16; ++i) LFrame(cam, cam, o); m = o; for (int i = 1; i <= 6; ++i) { m.was = m.shift; m.shift = { 25.0f * i, 10.0f * i, 0 }; LFrame(cam, cam, m); }
        for (int i = 1; i <= 8; ++i) { LFrame(cam, cam, st); if (i == 1 || i == 2 || i == 4 || i == 8) { dk = Compare(Result(), rf); printf("    %d frame%s after it stops: %.4f, worst block %.4f\n", i, i > 1 ? "s" : " ", dk.rel, dk.worstBlock); } }
        SaveShown(out + "20_box_moved.png", Result(), 1);
        Expect(d0.rel < d32.rel * 2 + 0.01, "while it moves: %.2f %% from brute force, worst block %.1f %% (still: %.2f %%; limit 2 x still + 1 %%)", 100 * d0.rel, 100 * d0.worstBlock, 100 * d32.rel);
        Expect(dk.rel < d32.rel * 1.5 + 0.003 && dk.worstBlock < 0.2, "8 frames after it stops no shadow is left where it was: %.2f %%, worst block %.1f %% (limit 1.5 x still + 0.3 %%, 20 %%)", 100 * dk.rel, 100 * dk.worstBlock);
        albedoImg = alb;
    }
    // ---- 8. a lamp taken away ----------------------------------------------------------------------------------------------
    printf("\n8. 20 lamps, then the brightest is taken out of the list (the others change places in it)\n");
    {
        std::vector<rtp::Light> all = RoomLamps(20, false); SetLamps(all); passes.ResetHistory(); for (int i = 0; i < 16; ++i) LFrame(cam, cam, o);
        size_t best = 0; for (size_t i = 0; i < all.size(); ++i) if (all[i].color[1] * all[i].radius > all[best].color[1] * all[best].radius) best = i;
        std::vector<rtp::Light> fewer; std::vector<int> nowOfPrev(all.size(), -1);
        for (size_t i = 0; i < all.size(); ++i) if (i != best) fewer.push_back(all[i]);
        std::reverse(fewer.begin(), fewer.end());   // and the list's order changes
        for (size_t i = 0, k = 0; i < all.size(); ++i) if (i != best) { nowOfPrev[i] = (int)(fewer.size() - 1 - k); ++k; }
        SetLamps(fewer, &nowOfPrev); LFrame(cam, cam, o); Pic p = Result(); Pic rf = Reference(cam, o, 1); Diff d = Compare(p, rf);
        Expect(d.rel < d32.rel * 2 + 0.01, "the very next frame: %.2f %% from brute force without it, worst block %.1f %% (limit 2 x still + 1 %%)", 100 * d.rel, 100 * d.worstBlock);
    }
    // ---- 9. each part switched off -------------------------------------------------------------------------------------------
    printf("\n9. 200 lamps after 32 frames with parts switched on and off (as shipped - neighbours' reservoirs reused, last frame's not: %.4f)\n", still200d.rel);
    SetLamps(RoomLamps(200, true));
    {
        struct Case { const char* name; LOpt o; } cases[10]; for (Case& c : cases) c.o = o;
        cases[0].name = "reuse over frames too"; cases[0].o.lsFlags |= rtp::LS_TEMPORAL; cases[1].name = "no reuse"; cases[1].o.lsFlags &= ~rtp::LS_SPATIAL;
        cases[2].name = "reuse over frames alone"; cases[2].o.lsFlags = (o.lsFlags & ~rtp::LS_SPATIAL) | rtp::LS_TEMPORAL; cases[3].name = "no denoiser"; cases[3].o.denoise = false;
        cases[4].name = "one denoising chain"; cases[4].o.specular = false; cases[5].name = "8 lights looked at a pixel"; cases[5].o.candidates = 8;
        cases[6].name = "8 looked at, no reuse"; cases[6].o.candidates = 8; cases[6].o.lsFlags &= ~rtp::LS_SPATIAL;
        cases[7].name = "frames too, reservoirs of 4"; cases[7].o.lsFlags |= rtp::LS_TEMPORAL; cases[7].o.maxM = 4;
        cases[8].name = "8 looked at, frames too"; cases[8].o.candidates = 8; cases[8].o.lsFlags |= rtp::LS_TEMPORAL;
        cases[9].name = "estimates not centred"; cases[9].o.lsFlags &= ~rtp::LS_CENTRE;        for (Case& c : cases) { passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, c.o); Diff d = Compare(Result(), ref200); printf("    %-28s %.4f   worst block %.4f\n", c.name, d.rel, d.worstBlock);
            Expect(d.rel < 0.5 && d.rel == d.rel, "%s still gives a picture (%.1f %% from brute force)", c.name, 100 * d.rel); }
        LOpt v = o; v.view = 2; passes.ResetHistory(); for (int i = 0; i < 8; ++i) LFrame(cam, cam, v); LOpt n = o; n.lsFlags |= rtp::LS_NOSHADOW; Pic p = Result(); Pic un = Reference(cam, n, 1); Diff d = Compare(p, un);
        Expect(d.rel < 0.03, "the unshadowed view (the look alone) with 200 lamps: %.2f %% from the brute-force unshadowed light (limit 3 %%)", 100 * d.rel);
    }
    // ---- 11. the render scale ----------------------------------------------------------------------------------------------
    auto maxDiff = [](const Pic& a, const Pic& b) { double m = 0; if (a.d.p.size() != b.d.p.size()) return 1e9; for (size_t i = 0; i < a.d.p.size(); ++i) { m = (std::max)(m, (double)std::fabs(a.d.p[i] - b.d.p[i])); m = (std::max)(m, (double)std::fabs(a.s.p[i] - b.s.p[i])); } return m; };
    printf("\n11. the render scale: the picture is the top-left %ux%u of targets %ux%u; outside it the targets hold garbage (depth of a surface, bright albedo, random normals and motion)\n", W, H, TW, TH);
    SetLamps(RoomLamps(20, false));
    if (TW > W || TH > H) {
        auto run = [&]() { passes.LightsRelease(); passes.ResetHistory(); frameIndex = 7000; for (int i = 0; i < 6; ++i) LFrame(cam, cam, o); return Result(); };
        Pic scaled = run();
        static rtp::Passes native; if (!native.Init(dev.Get(), W, H, 16)) { printf("FAILED: passes.Init: %s\n", native.Error()); return 2; }
        const D3D12_RESOURCE_FLAGS ua = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> n[5] = { Texture(W, H, DXGI_FORMAT_R32_FLOAT, ua, kRead), Texture(W, H, DXGI_FORMAT_R16G16_UNORM, ua, kRead), Texture(W, H, DXGI_FORMAT_R16G16_FLOAT, ua, kRead), Texture(W, H, F, ua, kRead), Texture(W, H, F, ua, kRead) };
        auto swapAll = [&]() { std::swap(passes, native); std::swap(gDepth, n[0]); std::swap(gNormal, n[1]); std::swap(gMotion, n[2]); std::swap(gAlbedo, n[3]); std::swap(gMaterial, n[4]); };
        swapAll(); Pic nat = run(); swapAll();
        double m = maxDiff(scaled, nat); Diff d = Compare(scaled, nat);
        Expect(m <= 1e-6, "6 frames in the corner of the larger targets against the same 6 frames with %ux%u targets: the largest difference of any value is %.3g, summed %.5f %% (tolerance 1e-6: the same picture)", W, H, m, 100 * d.rel);
        Expect(scaled.d.w == (int)W && scaled.d.h == (int)H, "the two results have the rectangle's size (%dx%d): there is nothing of them to write outside the corner", scaled.d.w, scaled.d.h);
    } else printf("    (the targets are no larger than the rectangle in this run: nothing to compare)\n");
    {   // the rectangle changes (the game's render scale is changed): the next frame is what a fresh start gives
        const UINT w0 = W, h0 = H; passes.ResetHistory(); for (int i = 0; i < 6; ++i) LFrame(cam, cam, o);
        W = (w0 * 3 / 4) & ~1u; H = (h0 * 3 / 4) & ~1u; Camera c2 = RoomCamera();
        frameIndex = 7100; LFrame(c2, c2, o); Pic a = Result(); passes.ResetHistory(); frameIndex = 7100; LFrame(c2, c2, o); Pic b = Result();
        double m = maxDiff(a, b);
        Expect(m <= 1e-6 && a.d.w == (int)W, "the rectangle changed to %ux%u: the first frame at the new size is the one a start from nothing gives (largest difference %.3g): no history of the other size is used", W, H, m);
        W = w0; H = h0; passes.ResetHistory(); LFrame(cam, cam, o); albedoImg = RB(gAlbedo.Get());
    }

    // ---- 12. the projection shifted each frame (temporal jitter) -----------------------------------------------------------
    printf("\n12. 20 lamps, a still camera whose projection is shifted by up to half a pixel each frame (eight steps, as the game's)\n");
    {
        static const float hal[8][2] = { { 0.5f, 1 / 3.0f }, { 0.25f, 2 / 3.0f }, { 0.75f, 1 / 9.0f }, { 0.125f, 4 / 9.0f }, { 0.625f, 7 / 9.0f }, { 0.375f, 2 / 9.0f }, { 0.875f, 5 / 9.0f }, { 0.0625f, 8 / 9.0f } };
        auto shown = [&](const Pic& p, const Img& alb) { std::vector<float> v((size_t)W * H); Img held = albedoImg; albedoImg = alb; for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) v[(size_t)y * W + x] = Shown(p.d, p.s, x, y); albedoImg = held; return v; };
        auto delta = [](const std::vector<float>& a, const std::vector<float>& b) { double s = 0, r = 0; for (size_t i = 0; i < a.size(); ++i) { s += std::fabs(a[i] - b[i]); r += b[i]; } return s / r; };
        auto shareDelta = [&](const Img& a, const Img& b) { double s = 0; for (size_t i = 0; i < a.p.size(); i += 4) s += std::fabs(a.p[i + 1] - b.p[i + 1]); return s / (a.p.size() / 4); };
        double still = 0, stillShares = 0;
        { passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, o); Pic a = Result(); Img sa = ReadBack(passes.LightsShares()); LFrame(cam, cam, o); Pic b = Result(); Img sb = ReadBack(passes.LightsShares());
          still = delta(shown(b, albedoImg), shown(a, albedoImg)); stillShares = shareDelta(sb, sa); }
        LOpt j = o, j32, j33; Pic p32, p33; Img a32, a33, s32, s33; passes.ResetHistory();
        for (int i = 1; i <= 33; ++i) { memcpy(j.prevJitter, j.jitter, 8); j.jitter[0] = hal[i & 7][0] - 0.5f; j.jitter[1] = hal[i & 7][1] - 0.5f; LFrame(cam, cam, j);
            if (i == 32) { p32 = Result(); a32 = RB(gAlbedo.Get()); s32 = ReadBack(passes.LightsShares()); j32 = j; } if (i == 33) { p33 = Result(); a33 = RB(gAlbedo.Get()); s33 = ReadBack(passes.LightsShares()); j33 = j; } }
        Pic r32 = Reference(cam, j32, 1), r33 = Reference(cam, j33, 1);
        Img held = albedoImg; albedoImg = a32; Diff dj = Compare(p32, r32); albedoImg = held;
        const double dPass = delta(shown(p33, a33), shown(p32, a32)), dRef = delta(shown(r33, a33), shown(r32, a32)), dShares = shareDelta(s33, s32);
        printf("    after 32 shifted frames: %.4f from brute force drawn with the same shift (unshifted: %.4f), worst block %.4f\n", dj.rel, d32.rel, dj.worstBlock);
        printf("    frame to frame: the pass's picture changes by %.4f, the brute-force picture by %.4f (the shift moves every edge of the G-buffer); unshifted the pass's changes by %.5f\n", dPass, dRef, still);
        printf("    frame to frame, the denoised share of the diffuse light alone: %.5f a pixel shifted, %.5f unshifted\n", dShares, stillShares);
        Expect(dj.rel < d32.rel * 1.25 + 0.003, "the shift does not cost accuracy: %.2f %% from brute force against %.2f %% unshifted (limit 1.25 x + 0.3 %%)", 100 * dj.rel, 100 * d32.rel);
        Expect(dPass < dRef * 1.1 + 0.004, "nor steadiness: frame to frame the picture changes by %.2f %%, of which the shifted G-buffer itself accounts for %.2f %% (limit 1.1 x that + 0.4 %%)", 100 * dPass, 100 * dRef);
        LFrame(cam, cam, o); albedoImg = RB(gAlbedo.Get());
    }

    // ---- 13. raw output and the denoiser hook --------------------------------------------------------------------------------
    printf("\n13. 20 lamps, raw output (for a denoiser of the composed frame: DLSS Ray Reconstruction) and the denoiser hook\n");
    {
        LOpt r = o; r.raw = true;
        passes.ResetHistory(); frameIndex = 9000; LFrame(cam, cam, r); Pic a = Result(); Diff d1r = Compare(a, ref20);
        for (int i = 0; i < 5; ++i) LFrame(cam, cam, o);
        frameIndex = 9000; LFrame(cam, cam, r); Pic b = Result();
        Expect(maxDiff(a, b) <= 1e-6, "a raw frame is the same whatever ran before it (after a reset, and after five denoised frames): largest difference %.3g; one frame is %.1f %% from brute force", maxDiff(a, b), 100 * d1r.rel);
        Pic sum; for (int i = 0; i < 64; ++i) { LFrame(cam, cam, r); Pic p = Result(); Accumulate(sum.d, p.d); Accumulate(sum.s, p.s); } Scale(sum.d, 1 / 64.0f); Scale(sum.s, 1 / 64.0f);
        Diff dm = Compare(sum, ref20);
        Expect(dm.rel < 0.03 && dm.worstBlock < 0.15, "the mean of 64 raw frames is %.2f %% from brute force, worst block %.1f %% (limits 3 %%, 15 %%): the estimates are right on average", 100 * dm.rel, 100 * dm.worstBlock);
        passes.denoiser = [](ID3D12GraphicsCommandList4*, const rtp::DenoiseJob&) { return (int)rtp::DENOISE_RAW; };
        passes.ResetHistory(); LFrame(cam, cam, o); frameIndex = 9000; LFrame(cam, cam, o); Pic h = Result();
        Expect(maxDiff(a, h) <= 1e-6, "a hook that answers DENOISE_RAW gives that same raw frame from its second frame on (largest difference %.3g)", maxDiff(a, h));
        static int jobs; jobs = 0; passes.denoiser = [](ID3D12GraphicsCommandList4*, const rtp::DenoiseJob& jb) { if (jb.noisy && jb.out && jb.geo && jb.width == W && jb.height == H) ++jobs; return (int)rtp::DENOISE_BUILTIN; };
        passes.ResetHistory(); frameIndex = 9100; for (int i = 0; i < 4; ++i) LFrame(cam, cam, o); Pic hb = Result();
        passes.denoiser = nullptr; LOpt f = o; f.half = false; passes.ResetHistory(); frameIndex = 9100; for (int i = 0; i < 4; ++i) LFrame(cam, cam, f); Pic fb = Result();
        Expect(jobs == 8 && maxDiff(hb, fb) <= 1e-6, "a hook that answers DENOISE_BUILTIN was offered %d jobs in 4 frames (8: two shares a frame, at the rectangle's size) and the result is the built-in denoiser's at full resolution (largest difference %.3g)", jobs, maxDiff(hb, fb));
        passes.ResetHistory();
    }
    // ---- 14. the signal for NVIDIA's SIGMA ---------------------------------------------------------------------------------
    printf("\n14. one lamp of radius 6: the signal the trace writes for NVIDIA's SIGMA (light through, penumbra radius from the nearest occluder) against occluder distances found on the CPU, triangle by triangle\n");
    {
        const V3 L = { -150, 50, 250 }; rtp::Light one = PointLight(L, 1500, 1, 1, 1); one.flags = rtp::LIGHT_SPECULAR; SetLamps({ one });
        LOpt s = o; s.lightSize = 6; s.signal = true; sigJobs = 0; passes.ResetHistory(); LFrame(cam, cam, s);
        Img sig = ReadBack(sigTex.Get()), dep = RB(gDepth.Get()), nrm = RB(gNormal.Get());
        long n = 0, away = 0, awayOk = 0, hit = 0, hitOk = 0, miss = 0, missOk = 0, pen = 0, penOk = 0; double worstT = 0;
        for (int y = 9; y < (int)H; y += 23) for (int x = 11; x < (int)W; x += 31) { float d = dep.at(x, y)[0]; if (d >= 0.99999f) continue;
            V3 pos = cam.Unproject(x + 0.5f, y + 0.5f, d); float ex = nrm.at(x, y)[0] * 4 - 2, ey = nrm.at(x, y)[1] * 4 - 2, f = ex * ex + ey * ey, k = std::sqrt((std::max)(0.0f, 1 - f / 4));
            V3 nv = { ex * k, ey * k, f / 2 - 1 }, N = Norm(V3{ cam.viewToWorld[0] * nv.x + cam.viewToWorld[1] * nv.y + cam.viewToWorld[2] * nv.z, cam.viewToWorld[4] * nv.x + cam.viewToWorld[5] * nv.y + cam.viewToWorld[6] * nv.z, cam.viewToWorld[8] * nv.x + cam.viewToWorld[9] * nv.y + cam.viewToWorld[10] * nv.z });
            V3 to = L - pos; float dist = std::sqrt(Dot(to, to)), nl = Dot(N, to) / dist; const float* g = sig.at(x, y); ++n;
            if (std::fabs(nl) < 0.05f || dist > 1100) continue;                      // (too near the terminator, or the lamp's reach, to say which side the pass put it)
            if (nl < 0) { ++away; if (g[3] == 0 && g[0] == 0) ++awayOk; continue; }
            V3 e = pos - cam.eye; float bias = (std::min)(1 + std::sqrt(Dot(e, e)) * 0.002f, 4.0f); V3 from = pos + N * bias; float len = 0;
            auto nearest = [&](V3 target) { V3 dir = target - from; len = std::sqrt(Dot(dir, dir)); dir = dir * (1 / len);
            float tMax = len - (std::min)(16.0f, 0.25f * len), best = 1e30f;
            for (const Object& ob : objects) for (size_t t = 0; ob.on && t + 2 < ob.idx.size(); t += 3) {   // Moller-Trumbore, both sides (what is in the scene: not the body and the shade of checks 18 to 20)
                V3 a = ob.v[ob.idx[t]], e1 = ob.v[ob.idx[t + 1]] - a, e2 = ob.v[ob.idx[t + 2]] - a, pv = Cross(dir, e2); float det = Dot(e1, pv); if (std::fabs(det) < 1e-9f) continue;
                V3 tv = from - a; float u = Dot(tv, pv) / det; if (u < 0 || u > 1) continue; V3 qv = Cross(tv, e1); float v = Dot(dir, qv) / det; if (v < 0 || u + v > 1) continue;
                float tt = Dot(e2, qv) / det; if (tt > 0 && tt < tMax && tt < best) best = tt; }
            return best; };
            // the pass aims at a random point of the lamp: six points just outside it tell the CPU whether the pixel is in the half shadow, where either answer is right
            int blocked = 0; const float R = 7; for (int i = 0; i < 6; ++i) { V3 off = { i == 0 ? R : i == 1 ? -R : 0, i == 2 ? R : i == 3 ? -R : 0, i == 4 ? R : i == 5 ? -R : 0 }; if (nearest(L + off) < 1e29f) ++blocked; }
            float best = nearest(L); bool isMiss = g[3] >= 65000 && g[0] == 1 && g[1] == 1 && g[2] == 1, isHit = g[0] == 0 && g[1] == 0 && g[2] == 0 && g[3] < 65000;
            if (blocked != 0 && blocked != 6 || (best < 1e29f) != (blocked == 6)) { ++pen; if (isMiss || isHit) ++penOk; continue; }
            if (best < 1e29f) { ++hit; float tg = g[3] < 65000 ? g[3] * len / (0.5f * 12 + g[3]) : -1; if (g[0] == 0 && tg >= 0 && std::fabs(tg - best) <= 0.03f * best + 8) ++hitOk; else if (tg >= 0) worstT = (std::max)(worstT, (double)std::fabs(tg - best)); }
            else { ++miss; if (g[3] >= 65000 && g[0] == 1 && g[1] == 1 && g[2] == 1) ++missOk; } }
        printf("    %ld pixels looked at: %ld face away from the lamp, %ld are wholly behind something, %ld see the whole lamp, %ld are in the half shadow; \"lights signal\" jobs offered in the frame: %d\n", n, away, hit, miss, pen, sigJobs);
        Expect(sigJobs == 1 && away > 50 && awayOk == away, "where the surface faces away the signal is 0 0 0 with radius 0: %ld of %ld", awayOk, away);
        Expect(miss > 500 && missOk >= miss * 0.995, "where nothing is in the way it is 1 1 1 with radius 65504 (no occluder): %ld of %ld (limit 99.5 %%)", missOk, miss);
        Expect(hit > 300 && hitOk >= hit * 0.995, "behind something it is 0 0 0 and the radius gives back the nearest occluder's distance to 3 %% + 8 units: %ld of %ld (limit 99.5 %%; the largest other difference %.0f units)", hitOk, hit, worstT);
        Expect(penOk == pen, "in the half shadow (the pass aims at a random point of the lamp, so either answer is right) it is one of those two forms: %ld of %ld", penOk, pen);
        passes.ResetHistory();
    }

    // ---- 15. which lights are fills, and what is done with them --------------------------------------------------------
    printf("\n15. light classes (rt_lightclass.h): the classifier's rules, the four fill modes on 20 lamps of which 7 are called fills, the class view, the census\n");
    {
        using namespace rtp;
        // (a) the rules, on made-up facts
        int cases = 0, bad = 0; LightClassRules R;
        auto is = [&](const LightFacts& f, const LightClassRules& r, LightClass want, int wantRule, const char* what, const LightOverride* l = nullptr, size_t n = 0) {
            int rule = 0; LightClass c = ClassifyLight(f, r, l, n, &rule); ++cases;
            if (c != want || rule != wantRule) { ++bad; printf("    (case \"%s\": %s by the rule \"%s\"; expected %s by \"%s\")\n", what, LightClassName(c), LightRuleName(rule), LightClassName(want), LightRuleName(wantRule)); } };
        LightFacts bare; bare.parentKnown = bare.ownerKnown = true; bare.refFormType = FORM_REFR; bare.baseFormType = FORM_LIGH; bare.lighKnown = true; bare.emissiveKnown = true;
        bare.radius = 400; bare.intensity = 0.3f; bare.refFormId = 0x1a2b3; bare.baseFormId = 0x55; bare.shape = 2;
        { LightFacts f = bare; is(f, R, LC_FILL, LR_BARE, "a standalone light, nothing glowing anywhere"); }
        { LightFacts f = bare; f.emissiveDistance = 30; is(f, R, LC_FIXTURE, LR_EMISSIVE_NEAR, "a glowing shape 30 units away"); }
        { LightFacts f = bare; f.emissiveDistance = 300; is(f, R, LC_FILL, LR_BARE, "a glowing shape 300 units away (radius 400: the reach is 100)"); }
        { LightFacts f = bare; f.radius = 800; f.emissiveDistance = 150; is(f, R, LC_FIXTURE, LR_EMISSIVE_NEAR, "radius 800, glow at 150 (reach 200)");
          LightClassRules r = R; r.emissiveReach = 0.1f; is(f, r, LC_FILL, LR_BARE, "the same with the reach at a tenth of the radius (80)"); }
        { LightFacts f = bare; f.radius = 4000; f.emissiveDistance = 300; is(f, R, LC_FILL, LR_BARE, "a huge light: the reach stops at 256"); }
        { LightFacts f = bare; f.radius = 60; f.emissiveDistance = 40; is(f, R, LC_FIXTURE, LR_EMISSIVE_NEAR, "a small light: the reach is never under 48"); }
        { LightFacts f = bare; f.baseFormType = 0x24; f.lighKnown = false; is(f, R, LC_FIXTURE, LR_FOREIGN_OWNER, "a light inside a lamp object's own model");
          LightClassRules r = R; r.foreignIsSource = false; is(f, r, LC_UNKNOWN, LR_FOREIGN_OWNER, "the same with that rule switched off"); }
        { LightFacts f = bare; f.lighModel = true; f.ownerGeometry = 3; is(f, R, LC_FIXTURE, LR_MODEL, "a light form with a drawn model");
          f.ownerGeometry = 0; is(f, R, LC_FILL, LR_BARE, "a light form whose model draws nothing (a marker)"); }
        { LightFacts f = bare; f.ownerGeometry = 1; f.ownerEmissive = true; is(f, R, LC_FIXTURE, LR_OWN_EMISSIVE, "its own shape glows"); }
        { LightFacts f = bare; f.refFormType = FORM_ACHR; is(f, R, LC_EFFECT, LR_ACTOR_OR_EFFECT_REF, "a light on an actor");
          f.refFormType = 0x42; is(f, R, LC_EFFECT, LR_ACTOR_OR_EFFECT_REF, "a light on a projectile"); }
        { LightFacts f; f.temporary = true; is(f, R, LC_EFFECT, LR_TEMPORARY, "a muzzle flash (nothing else known)"); }
        { LightFacts f; f.playerLight = true; is(f, R, LC_EFFECT, LR_PLAYER, "the first-person Pip-Boy light, hanging nowhere"); }
        { LightFacts f; is(f, R, LC_UNKNOWN, LR_NO_PARENT, "a light that hangs nowhere yet"); f.parentKnown = true; is(f, R, LC_UNKNOWN, LR_NO_OWNER, "no reference above it"); }
        { LightFacts f = bare; f.emissiveKnown = false; is(f, R, LC_UNKNOWN, LR_NO_EMISSIVE_DATA, "a bare light while the scene knows nothing of glow"); }
        { LightFacts f = bare; f.lighFlags = LIGH_FLICKER; is(f, R, LC_FIXTURE, LR_SIGNS, "a flickering light"); LightClassRules r = R; r.signs = false; is(f, r, LC_FILL, LR_BARE, "the same with that rule off"); }
        { LightFacts f = bare; f.lensFlare = true; is(f, R, LC_FIXTURE, LR_SIGNS, "a lens flare"); }
        { LightFacts f = bare; f.shadowInGame = true; is(f, R, LC_FIXTURE, LR_SHADOW, "a light with a shadow map"); LightClassRules r = R; r.shadowIsSource = false; is(f, r, LC_FILL, LR_BARE, "the same with that rule off"); }
        { LightFacts f = bare; LightClassRules r = R; r.fillMinRadius = 500; is(f, r, LC_UNKNOWN, LR_TOO_SMALL_OR_BRIGHT, "a bare light under the radius set for fills");
          r = R; r.fillMaxIntensity = 0.2f; is(f, r, LC_UNKNOWN, LR_TOO_SMALL_OR_BRIGHT, "a bare light brighter than set for fills"); }
        { LightOverride tab[3]; int parsed = 0;
          parsed += ParseLightOverride("0x0001A2B3 fixture   # the desk lamp's helper", &tab[0]) ? 1 : 0; parsed += ParseLightOverride("55 fill", &tab[1]) ? 1 : 0; parsed += ParseLightOverride("  77\teffect\r\n", &tab[2]) ? 1 : 0;
          LightOverride junk; int refused = 0; for (const char* s : { "", "# a comment", "fill 55", "55", "55 lamp", "0 fill" }) if (!ParseLightOverride(s, &junk)) ++refused;
          ++cases; if (parsed != 3 || refused != 6 || tab[0].id != 0x1a2b3 || tab[0].cls != LC_FIXTURE || tab[1].id != 0x55 || tab[1].cls != LC_FILL || tab[2].id != 0x77 || tab[2].cls != LC_EFFECT) { ++bad; printf("    (the list's lines: %d of 3 read, %d of 6 refused)\n", parsed, refused); }
          LightFacts f = bare; is(f, R, LC_FIXTURE, LR_OVERRIDE_REF, "listed by reference (the base form is listed as a fill: the reference wins)", tab, 3);
          f.refFormId = 0x999; is(f, R, LC_FILL, LR_OVERRIDE_BASE, "listed by base form", tab, 3);
          f.emissiveDistance = 10; is(f, R, LC_FILL, LR_OVERRIDE_BASE, "the list beats a glowing shape", tab, 3);
          f.temporary = true; is(f, R, LC_FILL, LR_OVERRIDE_BASE, "and everything else", tab, 3); }
        Expect(bad == 0, "the classifier: %d of %d cases give the expected class by the expected rule", cases - bad, cases);

        // (b) the fill modes: the pass against brute force over the list each mode makes
        std::vector<Light> base = RoomLamps(20, false); const UINT n = (UINT)base.size(); std::vector<unsigned char> cls(n); UINT fills = 0;
        for (UINT i = 0; i < n; ++i) { cls[i] = i == 0 ? LC_EFFECT : i == 5 ? LC_UNKNOWN : (i % 3 == 1) ? LC_FILL : LC_FIXTURE; if (cls[i] == LC_FILL) ++fills; }
        auto made = [&](int mode, float scale, std::vector<int>* keys) { std::vector<Light> l = base; std::vector<int> k(n); for (UINT i = 0; i < n; ++i) k[i] = (int)i;
            l.resize(ApplyLightFill(l.data(), k.data(), cls.data(), n, mode, scale)); k.resize(l.size()); if (keys) *keys = k; return l; };
        LOpt fo; Pic ref[4]; double err[4], mean[4]; bool listsOk = true; std::vector<int> keys;
        for (int mode = 0; mode < 4; ++mode) {
            std::vector<Light> l = made(mode, 0.25f, &keys);
            for (size_t i = 0; i < l.size(); ++i) { const int k = keys[i]; const bool fill = cls[k] == LC_FILL;
                if (((l[i].flags >> LIGHT_CLASS_SHIFT) & 3) != cls[k] || (fill && mode == 3) || ((l[i].flags & LIGHT_NOSHADOW) != 0) != (fill && mode == 1) ||
                    std::fabs(l[i].color[1] - base[k].color[1] * (fill && mode == 2 ? 0.25f : 1.0f)) > 1e-6f || l[i].pos[0] != base[k].pos[0]) listsOk = false; }
            if (l.size() != (mode == 3 ? n - fills : n)) listsOk = false;
            SetLamps(l); passes.ResetHistory(); ref[mode] = Reference(cam, fo, 1);
            passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, fo); Pic p = Result(); Diff d = Compare(p, ref[mode]); err[mode] = d.rel; mean[mode] = d.mean;
            SaveShown(out + "fill_mode" + std::to_string(mode) + ".png", p, 1);
        }
        Expect(listsOk, "the lists: every light carries its class; mode 1 marks the %u fills unshadowed, mode 2 scales their colour, mode 3 leaves %u lights of %u, keys in step; nothing else is changed", fills, n - fills, n);
        Expect(err[0] < 0.02 && err[1] < 0.02 && err[2] < 0.02 && err[3] < 0.02, "the pass after 32 frames against brute force over the same list: mode 0 %.2f %%, 1 (fills unshadowed) %.2f %%, 2 (fills x 0.25) %.2f %%, 3 (fills removed) %.2f %% (limit 2 %%)",
               err[0] * 100, err[1] * 100, err[2] * 100, err[3] * 100);
        printf("    mean brightness of the picture against mode 0: mode 1 %+.1f %%, mode 2 %+.1f %%, mode 3 %+.1f %% (this room; the fills are 7 of its 20 lamps)\n", (mean[1] / mean[0] - 1) * 100, (mean[2] / mean[0] - 1) * 100, (mean[3] / mean[0] - 1) * 100);
        {   // brute force's own pictures: mode 1 only adds light; mode 2 lies a quarter of the way from mode 3 to mode 0 (only where no fill is shadowed is that exact, so: in the mean)
            long darker = 0, px = 0; for (int y = 0; y < (int)H; y += 3) for (int x = 0; x < (int)W; x += 3) { ++px; if (Shown(ref[1].d, ref[1].s, x, y) < Shown(ref[0].d, ref[0].s, x, y) - 1e-4f) ++darker; }
            const double want = mean[3] + 0.25 * (mean[0] - mean[3]);
            Expect(darker == 0 && mean[1] > mean[0] && mean[3] < mean[2] && mean[2] < mean[0] && std::fabs(mean[2] - want) < 0.002 * mean[0],
                   "brute force: unshadowed fills darken no pixel of %ld and brighten the picture; scaled fills give %.5f where a quarter of the way from none to all is %.5f", px, mean[2], want);
        }
        // (c) the class view
        {
            auto hues = [&](const std::vector<unsigned char>& c, long* count) { std::vector<Light> l = base; ApplyLightFill(l.data(), (int*)nullptr, c.data(), n, 0, 1); SetLamps(l); passes.ResetHistory();
                LOpt v; v.view = 4; LFrame(cam, cam, v); Img d = RB(passes.LightsDiffuse()); for (int k = 0; k < 6; ++k) count[k] = 0;
                for (int y = 0; y < d.h; ++y) for (int x = 0; x < d.w; ++x) { const float* p = d.at(x, y); const float m = (std::max)(p[0], (std::max)(p[1], p[2]));
                    if (m <= 0) { ++count[5]; continue; } const float r = p[0] / m, g = p[1] / m, b = p[2] / m;
                    ++count[std::fabs(r - 1) < 0.02f && std::fabs(g - 1) < 0.02f && std::fabs(b - 1) < 0.02f ? 0 : g == 1 && r < 0.12f && b < 0.12f ? 1 : b == 1 && r < 0.12f && std::fabs(g - 0.3f) < 0.03f ? 2 : r == 1 && g < 0.12f && b < 0.12f ? 3 : 4]; } };
            long all[6], fx[6], fl[6]; hues(cls, all); hues(std::vector<unsigned char>(n, (unsigned char)LC_FIXTURE), fx); hues(std::vector<unsigned char>(n, (unsigned char)LC_FILL), fl);
            Expect(all[4] == 0 && all[0] > 0 && all[1] > 0 && all[2] > 0 && all[3] > 0 && fx[0] + fx[2] + fx[3] + fx[4] == 0 && fx[1] > 0 && fl[0] + fl[1] + fl[2] + fl[4] == 0 && fl[3] == fx[1] && fl[5] == fx[5],
                   "the class view: with the mixed classes %ld pixels grey (unknown), %ld green (fixture), %ld blue (effect), %ld red (fill), %ld of another colour; all fixtures: all %ld lit pixels green; all fills: the same %ld red", all[0], all[1], all[2], all[3], all[4], fx[1], fl[3]);
        }
        // (d) the census: each lamp's share of the unshadowed local light in the picture, against that lamp drawn alone
        {
            SetLamps(base); passes.ResetHistory(); LOpt u; u.lsFlags |= LS_NOSHADOW; LFrame(cam, cam, u);
            auto total = [&](const Pic& p) { double s = 0; for (int y = 0; y < p.d.h; ++y) for (int x = 0; x < p.d.w; ++x) s += Shown(p.d, p.s, x, y); return s; };
            const double whole = total(Result());
            std::vector<float> w(n), lit(n); rtp::Frame f = MakeFrame(cam, cam, u); LightsIn in; in.albedo = gAlbedo.Get(); in.material = gMaterial.Get();
            const bool asked = passes.LightsCensus(list.Get(), f, in); Run(); const bool read = asked && passes.LightsCensusRead(w.data(), lit.data(), n);
            double sum = 0; for (float v : w) sum += v; double worst = 0; int worstAt = -1; std::string shown;
            for (UINT i : { 0u, 4u, 7u, 13u, 19u }) { SetLamps({ base[i] }); passes.ResetHistory(); LFrame(cam, cam, u); const double alone = total(Result()) / whole, census = sum > 0 ? w[i] / sum : 0;
                char t[96]; sprintf_s(t, " lamp %u %.2f %% (alone %.2f %%)", i, census * 100, alone * 100); shown += t;
                const double e = std::fabs(census - alone) / (alone + 0.005); if (e > worst) { worst = e; worstAt = (int)i; } }
            Expect(read && sum > 0 && worst < 0.1, "the census (%d x %d points): shares of the picture's unshadowed lamp light:%s; the largest difference %.1f %% of the share (lamp %d; limit 10 %%)",
                   (int)Passes::kCensusCols, (int)Passes::kCensusRows, shown.c_str(), worst * 100, worstAt);
            Expect(!passes.LightsCensusRead(w.data(), lit.data(), n), "a census is read once: a second read without a new census gives nothing");
        }
        SetLamps(base); passes.ResetHistory();
    }

    // ---- 16. first-person pixels without the game's first-person projection -------------------------------------------
    printf("\n16. the first-person ball when no first-person projection is handed over (LS_FP_MATRIX missing): lit from a place taken at arm's length, no rays from it\n");
    {
        // (a view from the middle of the room with three lamps 400 to 500 units behind the camera: they light the side of the ball that is seen, as a room's lamps light a weapon.
        //  A lamp within reach of the hands lights a place 10 units off differently, which no stand-in place can mend.)
        Camera mid = RoomCamera(); mid.eye = { -200, 300, 170 }; mid.target = { -200, 560, 150 }; mid.Update();
        { std::vector<rtp::Light> l; const V3 at[3] = { { -300, -100, 220 }, { -100, -200, 200 }, { -450, 0, 250 } }; for (const V3& q : at) { rtp::Light x = PointLight(q, 1200, 1.2f, 1.1f, 1.0f); x.flags = rtp::LIGHT_SPECULAR; l.push_back(x); } SetLamps(l); }
        LOpt a; a.fpBall = true; LOpt b = a; b.lsFlags = (b.lsFlags & ~rtp::LS_FP_MATRIX) | rtp::LS_FP_TRACE;   // (rays asked for: without the matrix none may be sent all the same)
        auto run = [&](const LOpt& q) { passes.ResetHistory(); frameIndex = 60000; for (int i = 0; i < 8; ++i) LFrame(mid, mid, q); return Result(); };
        Pic pa = run(a), pb = run(b); Img dp = RB(gDepth.Get()); albedoImg = RB(gAlbedo.Get());
        Pic rb = Reference(mid, b, 1); LOpt bu = b; bu.lsFlags |= rtp::LS_NOSHADOW; Pic ru = Reference(mid, bu, 1);
        long fp = 0, black = 0; double sa = 0, sb = 0, sd = 0, su = 0, wa = 0, wd = 0; float least = 1e9f;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (d >= 0.99999f) continue; const float va = Shown(pa.d, pa.s, x, y), vb = Shown(pb.d, pb.s, x, y);
            if (d <= kDepthMin) { ++fp; sa += va; sb += vb; sd += std::fabs(va - vb); su += std::fabs(vb - Shown(ru.d, ru.s, x, y)); } else { wa += va; wd += std::fabs(va - vb); } }
        const double meanA = fp ? sa / fp : 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (dp.at(x, y)[0] > kDepthMin) continue; const float va = Shown(pa.d, pa.s, x, y), vb = Shown(pb.d, pb.s, x, y);
            if (vb <= 0 && va > 0.05 * meanA) ++black; }
        // (the stand-in place lies on the WORLD camera's line of sight, the ball was drawn through its own, narrower projection: the
        //  direction to the eye is a few degrees off, so highlights sit elsewhere. Measured: the diffuse light pixel by pixel, and all of it 16 x 16 pixels at a time.)
        double dA = 0, dD = 0; long blocks = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (dp.at(x, y)[0] > kDepthMin) continue; const float la = Lum(pa.d.at(x, y)), lb = Lum(pb.d.at(x, y)); dA += la; dD += std::fabs(la - lb); }
        for (int by = 0; by + 16 <= (int)H; by += 16) for (int bx = 0; bx + 16 <= (int)W; bx += 16) { double ba = 0, bb = 0; bool all = true;
            for (int j = 0; j < 16 && all; ++j) for (int i = 0; i < 16; ++i) { if (dp.at(bx + i, by + j)[0] > kDepthMin) { all = false; break; } ba += Shown(pa.d, pa.s, bx + i, by + j); bb += Shown(pb.d, pb.s, bx + i, by + j); }
            if (all && ba > 0.25 * meanA * 256) { ++blocks; least = (std::min)(least, (float)(bb / ba)); } }
        SaveShown(out + "fp_with_matrix.png", pa, 1); SaveShown(out + "fp_no_matrix.png", pb, 1);
        Expect(fp > 1000 && meanA > 0 && black == 0 && blocks > 8 && least > 0.25f && dD / dA < 0.15 && sb / sa > 0.7 && sb / sa < 1.4,
               "%ld first-person pixels: no lit one is black; of %ld blocks of 16 x 16 with a quarter of the ball's mean light or more the darkest has %.0f %% of its light with the matrix (limit 25 %%: the ball's rim, where the stand-in's direction to the eye is furthest off); the diffuse light is %.2f %% from the picture with the matrix (limit 15 %%); brightness %.1f %% of it (highlights sit elsewhere: %.0f %% summed difference with them)",
               fp, blocks, 100.0 * least, 100 * dD / dA, 100 * sb / sa, 100 * sd / sa);
        Expect(su / sb < 0.005, "they are lit unshadowed, though rays from first-person pixels are asked for: %.3f %% from brute force without rays there (limit 0.5 %%)", 100 * su / sb);
        Diff d = Compare(pb, rb);
        Expect(wd / wa < 0.01 && d.rel < 0.03, "the rest of the picture is as with the matrix (%.3f %% apart, limit 1 %%); the whole picture against brute force %.2f %% (8 frames; limit 3 %%)", 100 * wd / wa, 100 * d.rel);
    }
    LFrame(cam, cam, LOpt()); albedoImg = RB(gAlbedo.Get());

    // ---- 17. box lights ------------------------------------------------------------------------------------------------
    printf("\n17. box lights (LIGHT_BOX: a point light that lights only inside a box, as the game clips them with a box-shaped stencil volume)\n");
    {
        // (a) one lamp, no rays: outside its box nothing, inside what the same lamp gives without a box. The box's test is redone here on the CPU.
        const V3 centre = { -150, 50, 100 }, half = { 260, 180, 130 }; const float turn = 0.5236f;
        rtp::Light plain = PointLight({ -200, 0, 200 }, 900, 0.9f, 0.8f, 0.7f); plain.flags = rtp::LIGHT_SPECULAR; std::vector<rtp::Light> recs; rtp::Light boxed = BoxLight(plain, recs, centre, half, turn);
        LOpt u; u.lsFlags |= rtp::LS_NOSHADOW;
        SetLamps({ plain }); passes.ResetHistory(); LFrame(cam, cam, u); Pic whole = Result(); Img dp = RB(gDepth.Get());
        SetLamps({ boxed }, nullptr, &recs); passes.ResetHistory(); LFrame(cam, cam, u); Pic cut = Result(); SaveShown(out + "box_light.png", cut, 1); SaveShown(out + "box_light_without_box.png", whole, 1);
        long in = 0, outside = 0, wrongIn = 0, wrongOut = 0; const float c = std::cos(turn), s = std::sin(turn);
        for (int y = 2; y < (int)H; y += 5) for (int x = 2; x < (int)W; x += 5) { const float d = dp.at(x, y)[0]; if (d >= 0.99999f || d <= kDepthMin) continue;
            const V3 q = cam.Unproject(x + 0.5f, y + 0.5f, d) - centre; const float loc[3] = { q.x * c + q.y * s, -q.x * s + q.y * c, q.z }, hv[3] = { half.x, half.y, half.z };
            bool inside = true, clear = false; for (int k = 0; k < 3; ++k) { if (std::fabs(loc[k]) > hv[k] - 3) inside = false; if (std::fabs(loc[k]) > hv[k] + 3) clear = true; }
            const float vw = Shown(whole.d, whole.s, x, y), vc = Shown(cut.d, cut.s, x, y);
            if (inside) { ++in; if (std::fabs(vc - vw) > 1e-4f * (vw + 1e-3f)) ++wrongIn; } else if (clear) { ++outside; if (vw > 0) { if (vc != 0) ++wrongOut; } } }
        Expect(in > 2000 && outside > 2000 && wrongIn == 0 && wrongOut == 0, "one boxed lamp, no rays: %ld pixels inside the box (3 units or more from its faces) show what the lamp gives without a box, %ld differ; %ld outside show nothing, %ld do", in, wrongIn, outside, wrongOut);
        // (b) 20 lamps of which every third is boxed (spots and the game's variants among them): the pass against brute force
        std::vector<rtp::Light> l = RoomLamps(20, false); recs.clear(); int boxes = 0;
        for (size_t i = 0; i < l.size(); i += 3) { if (l[i].flags & rtp::LIGHT_SPOT) continue; ++boxes;
            l[i] = BoxLight(l[i], recs, { l[i].pos[0] + 40.0f * (i % 4), l[i].pos[1] - 30.0f, l[i].pos[2] - 90.0f }, { 150.0f + 20 * (i % 5), 240.0f, 110.0f }, 0.3f * i); }
        SetLamps(RoomLamps(20, false)); Pic refPlain = Reference(cam, LOpt(), 1);
        SetLamps(l, nullptr, &recs); Pic rf = Reference(cam, LOpt(), 1); passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, LOpt()); Pic p = Result(); Diff d = Compare(p, rf), dPlain = Compare(refPlain, rf);
        SaveShown(out + "box_lights_20.png", p, 1); SaveShown(out + "box_lights_20_reference.png", rf, 1);
        Expect(d.rel < 0.02 && dPlain.rel > 0.05, "20 lamps, %d of them boxed, after 32 frames: %.2f %% from brute force (limit 2 %%); the boxes matter: the same lamps without them are %.1f %% away", boxes, 100 * d.rel, 100 * dPlain.rel);
    }

    // ---- 18. the player's own body (MASK_PLAYERBODY) -----------------------------------------------------------------
    printf("\n18. the player's body in first person: a box around the camera with the body's mask bit alone, one lamp behind the player; first-person pixels send rays (LS_FP_TRACE)\n");
    {
        rtp::Light behind = PointLight({ -585, -585, 200 }, 1400, 1.3f, 1.2f, 1.1f); behind.flags = rtp::LIGHT_SPECULAR; SetLamps({ behind });
        LOpt t; t.fpBall = true; t.lsFlags |= rtp::LS_FP_TRACE;
        objects[iBody].on = false; Pic refOff = Reference(cam, t, 1); Img dp = RB(gDepth.Get()); albedoImg = RB(gAlbedo.Get());
        objects[iBody].on = true;  Pic refOn = Reference(cam, t, 1);
        objects[iBody].mask = rtp::MASK_OPAQUE; Pic refOrdinary = Reference(cam, t, 1); objects[iBody].mask = rtp::MASK_PLAYERBODY;   // the same box as an ordinary caster: what the mask bit prevents
        auto run = [&](bool on) { objects[iBody].on = on; passes.ResetHistory(); frameIndex = 70000; for (int i = 0; i < 32; ++i) LFrame(cam, cam, t); return Result(); };
        Pic pOff = run(false), pOn = run(true);
        long fp = 0, fpDiffer = 0, shadow = 0, world = 0; double fOn = 0, fOrd = 0, fPass = 0, fPassD = 0, shOff = 0, shPass = 0, meanW = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (d > kDepthMin && d < 0.99999f) { meanW += Shown(refOff.d, refOff.s, x, y); ++world; } }
        meanW /= (std::max)(world, 1L);
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (d >= 0.99999f) continue; const float on = Shown(refOn.d, refOn.s, x, y), off = Shown(refOff.d, refOff.s, x, y);
            if (d <= kDepthMin) { ++fp; if (on != off) ++fpDiffer; fOn += on; fOrd += Shown(refOrdinary.d, refOrdinary.s, x, y); const float a = Shown(pOn.d, pOn.s, x, y), b = Shown(pOff.d, pOff.s, x, y); fPass += b; fPassD += std::fabs(a - b); }
            else if (off > 0.05 * meanW && on < 0.5f * off) { ++shadow; shOff += off; shPass += Shown(pOn.d, pOn.s, x, y); } }
        SaveShown(out + "body_reference.png", refOn, 1); SaveShown(out + "body_pass.png", pOn, 1); SaveShown(out + "body_absent.png", pOff, 1);
        Expect(fp > 1000 && fOn > 0 && fpDiffer == 0, "brute force: the %ld first-person pixels (the lamp behind the player lights them) are identical with the body present and absent: %ld differ", fp, fpDiffer);
        Expect(fOrd < 0.5 * fOn, "(the same box as an ordinary caster would leave them %.1f %% of their light: the rays from them do cross it)", 100 * fOrd / fOn);
        Expect(fPassD / fPass < 0.005, "the pass: the first-person pixels with the body present and absent are %.3f %% apart (limit 0.5 %%; the denoiser's neighbours differ)", 100 * fPassD / fPass);
        Diff d = Compare(pOn, refOn);
        Expect(shadow > 2000 && shPass / shOff < 0.15 && d.rel < 0.02, "world pixels: %ld lie in the body's shadow in brute force; the pass gives them %.1f %% of the light they have without the body (limit 15 %%); the picture is %.2f %% from brute force (limit 2 %%)", shadow, 100 * shPass / shOff, 100 * d.rel);
        objects[iBody].on = false; LFrame(cam, cam, LOpt()); albedoImg = RB(gAlbedo.Get());
    }

    // ---- 19. the body's shadow through a source of its own size ---------------------------------------------------------
    printf("\n19. the body's shadow with lsBodySize 8 while the lamps are points (lsLightSize 0): soft for the body, as before for everything else\n");
    {
        rtp::Light behind = PointLight({ -585, -585, 200 }, 1400, 1.3f, 1.2f, 1.1f); behind.flags = rtp::LIGHT_SPECULAR; SetLamps({ behind });
        LOpt hard, soft; soft.bodySize = 8;
        objects[iBody].on = false; Pic refOff = Reference(cam, hard, 1); Img dp = RB(gDepth.Get());
        auto run = [&](const LOpt& q, int frames) { passes.ResetHistory(); frameIndex = 80000; for (int i = 0; i < frames; ++i) LFrame(cam, cam, q); return Result(); };
        Pic offHard = run(hard, 8), offSoft = run(soft, 8); double same = 0, sum = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float a = Shown(offHard.d, offHard.s, x, y), b = Shown(offSoft.d, offSoft.s, x, y); same += std::fabs(a - b); sum += a; }
        Expect(same / sum < 1e-6, "without a body in the scene the picture is the same with and without the body's source size: %.6f %% apart", 100 * same / sum);
        objects[iBody].on = true; Pic refHard = Reference(cam, hard, 1), refSoft = Reference(cam, soft, 16, 4); Pic pSoft = run(soft, 32), pHard = run(hard, 32);
        long partHard = 0, partSoft = 0, partPass = 0; double meanW = 0; long world = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (d < 0.99999f) { meanW += Shown(refOff.d, refOff.s, x, y); ++world; } }
        meanW /= (std::max)(world, 1L);
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float off = Shown(refOff.d, refOff.s, x, y); if (dp.at(x, y)[0] >= 0.99999f || off < 0.05 * meanW) continue;
            const float h = Shown(refHard.d, refHard.s, x, y) / off, s = Shown(refSoft.d, refSoft.s, x, y) / off, q = Shown(pSoft.d, pSoft.s, x, y) / off;
            if (h > 0.1f && h < 0.9f) ++partHard; if (s > 0.1f && s < 0.9f) ++partSoft; if (q > 0.1f && q < 0.9f) ++partPass; }
        Diff d = Compare(pSoft, refSoft), dh = Compare(pHard, refHard), apart = Compare(refSoft, refHard);
        SaveShown(out + "body_soft_pass.png", pSoft, 1); SaveShown(out + "body_soft_reference.png", refSoft, 1); SaveShown(out + "body_hard_pass.png", pHard, 1);
        Expect(partSoft > 3 * partHard + 2000, "brute force: %ld pixels lie in the body's half shadow (10 to 90 %% of the lamp) with the source of radius 8, %ld with a point (the pass: %ld)", partSoft, partHard, partPass);
        Expect(d.rel < 0.02 && dh.rel < 0.02 && partPass > partSoft / 2, "the pass after 32 frames: %.2f %% from 64 rays a light with the body's source, %.2f %% from brute force without (limits 2 %%); the two references are %.2f %% apart", 100 * d.rel, 100 * dh.rel, 100 * apart.rel);
        // what the second ray costs: 200 lamps and the one behind the player, the body in the scene
        { std::vector<rtp::Light> l = RoomLamps(200, true); l.push_back(behind); SetLamps(l); double ms[2], tr[2];
          for (int k = 0; k < 2; ++k) { passes.LightsRelease(); passes.ResetHistory(); LTime(cam, k ? soft : hard, 30); ms[k] = LTotal(false); tr[k] = passBest.count("lights trace") ? passBest["lights trace"] : 0; }
          printf("    cost at %ux%u, 200 lamps, the body in the scene: the trace %.3f ms with the body's source size against %.3f ms without; the whole pass %.3f against %.3f ms\n", W, H, tr[1], tr[0], ms[1], ms[0]);
          Expect(tr[1] < tr[0] * 1.5 + 0.1, "the second ray (it can meet the body alone) adds %.3f ms to the trace (limit: half as much again + 0.1 ms)", tr[1] - tr[0]); }
        objects[iBody].on = false; passes.LightsRelease(); passes.ResetHistory(); SetLamps(RoomLamps(20, false));
    }
    // ---- 20. a bulb inside its shade ---------------------------------------------------------------------------------
    printf("\n20. a bulb in the middle of a closed shade 40 units across (the game's lamps are modelled so, and its unshadowed lights shine through): the light's flags say how far from it the rays stop\n");
    {
        rtp::Light bulb = PointLight({ -200, 0, 240 }, 1100, 1.3f, 1.2f, 1.0f); bulb.flags = rtp::LIGHT_SPECULAR; rtp::Light past = bulb; past.flags |= 10u << rtp::LIGHT_SKIP_SHIFT;   // 40 units
        objects[iShade].on = false; SetLamps({ bulb }); Pic open = Reference(cam, LOpt(), 1); Img dpOpen = RB(gDepth.Get());
        objects[iShade].on = true; Pic shut = Reference(cam, LOpt(), 1); Img dp = RB(gDepth.Get());
        SetLamps({ past }); passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, LOpt()); Pic p = Result(); Pic pastRef = Reference(cam, LOpt(), 1);
        double sOpen = 0, sShut = 0, sDiff = 0, sRefDiff = 0; long px = 0, shade = 0;
        for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (std::fabs(dp.at(x, y)[0] - dpOpen.at(x, y)[0]) > 1e-7f) { ++shade; continue; }   // (the shade itself is in the way of the view there)
            const float a = Shown(open.d, open.s, x, y); ++px; sOpen += a; sShut += Shown(shut.d, shut.s, x, y); sDiff += std::fabs(Shown(p.d, p.s, x, y) - a); sRefDiff += std::fabs(Shown(pastRef.d, pastRef.s, x, y) - a); }
        SaveShown(out + "shade_rays_stop_past_it.png", p, 1); SaveShown(out + "shade_blocks.png", shut, 1); SaveShown(out + "shade_absent.png", open, 1);
        Expect(shade > 100 && sShut / sOpen < 0.02, "with rays that stop 16 units from the bulb the shade keeps %.2f %% of its light in (the room is dark; %ld pixels show the shade)", 100 - 100 * sShut / sOpen, shade);
        Expect(sDiff / sOpen < 0.03 && sRefDiff / sOpen < 0.02, "with rays that stop 40 units from it the room is lit as without the shade: the pass after 32 frames is %.2f %% from brute force without the shade, brute force with it %.2f %% (limits 3 %%, 2 %%; pillars and table shadow as before)", 100 * sDiff / sOpen, 100 * sRefDiff / sOpen);
        objects[iShade].on = false; SetLamps(RoomLamps(20, false)); passes.ResetHistory();
    }
    // ---- 21. fills shadowed softly (F4RHI_LIGHTFILL=4) ---------------------------------------------------------------
    printf("\n21. fill mode 4, fills shadowed softly: a fill's rays stop short of it by what its flags say plus its source radius (lsFillSize), fixtures are as before\n");
    {
        using namespace rtp;
        auto same = [&](const Pic& a, const Pic& b) { long bad = 0; for (int y = 0; y < a.d.h; ++y) for (int x = 0; x < a.d.w; ++x) if (memcmp(a.d.at(x, y), b.d.at(x, y), 12) || memcmp(a.s.at(x, y), b.s.at(x, y), 12)) ++bad; return bad; };
        LOpt hard, soft; soft.fillSize = 32;
        // (a) a fill in the middle of check 20's closed shade (its corners 34.6 units away), stop 48: the room is lit as without the shade, the pillars' shadows are broad
        {
            Light bulb = PointLight({ -200, 0, 240 }, 1100, 1.3f, 1.2f, 1.0f); bulb.flags = LIGHT_SPECULAR; unsigned char fillCls = LC_FILL; Light fill = bulb;
            ApplyLightFill(&fill, (int*)nullptr, &fillCls, 1, 4, 1.0f, 48.0f);
            Expect(((fill.flags >> LIGHT_SKIP_SHIFT) & 63) == 12 && ((fill.flags >> LIGHT_CLASS_SHIFT) & 3) == LC_FILL && fill.color[0] == bulb.color[0] && !(fill.flags & LIGHT_NOSHADOW) && LightFillNear(1100, -1) == 192 && LightFillNear(60, -1) == 32 && LightFillNear(400, -1) == 100 && LightFillNear(400, 300) == 252,
                   "the list: the fill keeps its colour and its shadow, carries its class and a stop of 48 units; unset, the stop is a quarter of the radius kept to 32..192 (radius 60: %.0f, 400: %.0f, 1100: %.0f)", LightFillNear(60, -1), LightFillNear(400, -1), LightFillNear(1100, -1));
            objects[iShade].on = false; SetLamps({ fill }); Pic open = Reference(cam, soft, 16, 4), openHard = Reference(cam, hard, 1); Img dpOpen = RB(gDepth.Get());
            objects[iShade].on = true; Pic shut = Reference(cam, soft, 16, 4); Img dp = RB(gDepth.Get());
            passes.ResetHistory(); for (int i = 0; i < 32; ++i) LFrame(cam, cam, soft); Pic p = Result();
            double sOpen = 0, sDiff = 0, sRefDiff = 0, meanW = 0; long px = 0, partHard = 0, partSoft = 0, partPass = 0;
            SetLamps({ fill }); LOpt un = soft; un.lsFlags |= LS_NOSHADOW; Pic lit = Reference(cam, un, 1);
            for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (std::fabs(dp.at(x, y)[0] - dpOpen.at(x, y)[0]) > 1e-7f) continue; meanW += Shown(lit.d, lit.s, x, y); ++px; }
            meanW /= (std::max)(px, 1L);
            for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (std::fabs(dp.at(x, y)[0] - dpOpen.at(x, y)[0]) > 1e-7f) continue;
                const float a = Shown(open.d, open.s, x, y); sOpen += a; sDiff += std::fabs(Shown(p.d, p.s, x, y) - a); sRefDiff += std::fabs(Shown(shut.d, shut.s, x, y) - a);
                const float u = Shown(lit.d, lit.s, x, y); if (u < 0.05 * meanW) continue;
                const float h = Shown(openHard.d, openHard.s, x, y) / u, s = a / u, q = Shown(p.d, p.s, x, y) / u;
                if (h > 0.1f && h < 0.9f) ++partHard; if (s > 0.1f && s < 0.9f) ++partSoft; if (q > 0.1f && q < 0.9f) ++partPass; }
            SaveShown(out + "fill4_in_shade_pass.png", p, 1); SaveShown(out + "fill4_in_shade_reference.png", shut, 1); SaveShown(out + "fill4_no_shade_reference.png", open, 1); SaveShown(out + "fill4_no_shade_point.png", openHard, 1);
            Expect(sRefDiff / sOpen < 0.02 && sDiff / sOpen < 0.03, "a fill inside the closed shade, stop 48 and source radius 32: brute force (64 rays) with the shade is %.2f %% from brute force without it, the pass after 32 frames %.2f %% (limits 2 %%, 3 %%): the room has the fill's full light", 100 * sRefDiff / sOpen, 100 * sDiff / sOpen);
            Expect(partSoft > 2 * partHard + 2000 && partPass > partSoft / 2 && partPass < partSoft * 2, "the pillars and the table still shadow it, softly: %ld pixels lie in half shadow (10 to 90 %% of the lamp) in brute force, %ld in the pass, %ld with the same lamp as a point", partSoft, partPass, partHard);
            objects[iShade].on = false;
        }
        std::vector<Light> base = RoomLamps(20, false); const UINT n = (UINT)base.size(); std::vector<unsigned char> mixed(n), fixtures(n, (unsigned char)LC_FIXTURE);
        for (UINT i = 0; i < n; ++i) mixed[i] = i == 0 ? LC_EFFECT : i == 5 ? LC_UNKNOWN : (i % 3 == 1) ? LC_FILL : LC_FIXTURE;
        auto made = [&](const std::vector<unsigned char>& c, int mode) { std::vector<Light> l = base; l.resize(ApplyLightFill(l.data(), (int*)nullptr, c.data(), n, mode, 1.0f)); return l; };
        auto run = [&](const std::vector<Light>& l, const LOpt& q, int frames) { SetLamps(l); passes.ResetHistory(); frameIndex = 90000; for (int i = 0; i < frames; ++i) LFrame(cam, cam, q); return Result(); };
        // (b) fixtures: the same picture, bit for bit
        { std::vector<Light> l0 = made(fixtures, 0), l4 = made(fixtures, 4); const bool lists = l0.size() == l4.size() && !memcmp(l0.data(), l4.data(), l0.size() * sizeof(Light));
          Pic a = run(l0, hard, 8), b = run(l4, soft, 8); const long bad = same(a, b);
          std::vector<Light> m0 = made(mixed, 0), m4 = made(mixed, 4); bool others = m0.size() == m4.size(); UINT fills = 0;
          for (UINT i = 0; others && i < n; ++i) { if (mixed[i] == LC_FILL) { ++fills; if (((m4[i].flags >> LIGHT_SKIP_SHIFT) & 63) != (unsigned)((LightFillNear(base[i].radius, -1) + 3.999f) / 4) || (m4[i].flags & LIGHT_NOSHADOW) || m4[i].color[1] != base[i].color[1]) others = false; }
                                                     else if (memcmp(&m0[i], &m4[i], sizeof(Light))) others = false; }
          Expect(lists && bad == 0 && others, "20 fixtures: mode 4's list is mode 0's byte for byte and the picture after 8 frames (lsFillSize 32 against 0) differs in %ld pixels; in the mixed list only the %u fills change (their stop), the other lights are byte for byte the same", bad, fills); }
        // (c) the mixed list against brute force
        { std::vector<Light> m4 = made(mixed, 4); SetLamps(m4); Pic ref = Reference(cam, soft, 16, 4); Pic p = run(m4, soft, 32); Diff d = Compare(p, ref);
          std::vector<Light> m0 = made(mixed, 0); SetLamps(m0); Pic ref0 = Reference(cam, hard, 1); Diff apart = Compare(ref, ref0);
          SaveShown(out + "fill_mode4.png", p, 1); SaveShown(out + "fill_mode4_reference.png", ref, 1);
          Expect(d.rel < 0.02 && apart.rel > 0, "the 20 lamps, 7 of them fills (stop a quarter of their radius, source radius 32), after 32 frames: %.2f %% from brute force with 64 rays a light (limit 2 %%); mode 4 is %.2f %% from mode 0 in brute force, mean brightness %+.1f %%", 100 * d.rel, 100 * apart.rel, (Compare(ref, ref).mean / (std::max)(Compare(ref0, ref0).mean, 1e-9) - 1) * 100); }
        // (d) the class view
        { LOpt v0; v0.view = 4; LOpt v4 = v0; v4.fillSize = 32; Pic a = run(made(mixed, 0), v0, 1), b = run(made(mixed, 4), v4, 1); const long bad = same(a, b);
          Expect(bad == 0, "the class view (view 4) of the mixed list is the same picture in mode 0 and mode 4: %ld pixels differ", bad); }
        // (e) hitch-s1d: a grid that is not this frame's (in the game the processor rewrote the buffer under a list in flight:
        // a cell's count of billions, a dispatch without end, the device lost). The shader must end whatever the buffer holds.
        { std::vector<Light> l = RoomLamps(200, false); SetLamps(l); passes.ResetHistory(); frameIndex = 95000; for (int i = 0; i < 2; ++i) LFrame(cam, cam, soft);
          unsigned seed = 99; const size_t words = gridData.size();
          for (size_t i = 0; i < words; ++i) { seed = seed * 1664525u + 1013904223u; gridAt[i] = i % 3 == 0 ? seed : i % 3 == 1 ? seed % 100000u : gridData[(i * 7919) % words]; }
          const ULONGLONG t0 = GetTickCount64(); for (int i = 0; i < 4; ++i) LFrame(cam, cam, soft); Result(); /* (reads the picture back: the GPU is through) */ const ULONGLONG ms = GetTickCount64() - t0; const HRESULT alive = dev->GetDeviceRemovedReason();
          Expect(alive == S_OK && ms < 3000, "200 lamps with a light grid of random numbers (%zu entries: a third anything, a third offsets up to 100000, a third entries of the real grid out of place): 4 frames end in %llu ms, device 0x%08lx", words, ms, (unsigned long)alive);
          SetLamps(l); }
        // what it costs: 200 lamps, a third of them fills: mode 0 (all send rays), mode 1 (fills send none), mode 4
        { std::vector<Light> big = RoomLamps(200, true); const UINT bn = (UINT)big.size(); std::vector<unsigned char> c(bn); for (UINT i = 0; i < bn; ++i) c[i] = (i % 3 == 1) ? LC_FILL : LC_FIXTURE; double ms[3], tr[3]; const int modes[3] = { 0, 1, 4 };
          for (int k = 0; k < 3; ++k) { std::vector<Light> l = big; ApplyLightFill(l.data(), (int*)nullptr, c.data(), bn, modes[k], 1.0f); SetLamps(l); passes.LightsRelease(); passes.ResetHistory(); LTime(cam, modes[k] == 4 ? soft : hard, 30); ms[k] = LTotal(false); tr[k] = passBest.count("lights trace") ? passBest["lights trace"] : 0; }
          printf("    cost at %ux%u, 200 lamps, a third of them fills: the trace %.3f ms in mode 4, %.3f ms in mode 0, %.3f ms in mode 1 (fills send no ray); the whole pass %.3f, %.3f, %.3f ms\n", W, H, tr[2], tr[0], tr[1], ms[2], ms[0], ms[1]);
          Expect(tr[2] < tr[0] * 1.5 + 0.1, "mode 4's trace costs %+.3f ms against mode 0 (limit: half as much again + 0.1 ms)", tr[2] - tr[0]); }
        passes.LightsRelease(); SetLamps(RoomLamps(20, false)); passes.ResetHistory();
    }
    // ---- 22. a glowing shape without a lamp as a light (F4RHI_EMISSIVE_LIGHTS) ----------------------------------------
    printf("\n22. a glowing panel 60 x 40 units on the far wall, no lamp near it: the light rt_emissive.h makes of it, through the pass\n");
    {
        using namespace rtp;
        EmissiveRules rules; EmissiveShapeIn panel = {}; const float pc[3] = { -150, 598, 110 }, ph[3] = { 30, 2, 20 };
        for (int k = 0; k < 3; ++k) { panel.centre[k] = pc[k]; panel.half[k] = ph[k]; panel.axis[k][k] = 1; } panel.area = 2400; panel.normal[1] = -1; panel.emissive[0] = 4; panel.emissive[1] = 3.2f; panel.emissive[2] = 2;
        Light made[4]; int why = -1; float radius = 0; const unsigned n = EmissiveLightsFor(panel, rules, made, &why, &radius);
        const float lum = 0.2126f * made[0].color[0] + 0.7152f * made[0].color[1] + 0.0722f * made[0].color[2];
        Expect(n == 1 && why == ER_NONE && (made[0].flags & LIGHT_HEMI) && made[0].axis[1] == -1 && std::fabs(made[0].pos[1] - 594) < 0.01f && made[0].pos[0] == -150 && made[0].pos[2] == 110 && radius == rules.maxRadius && made[0].radius == radius && lum <= rules.cap * 1.001f && lum > 0.1f,
               "the panel (emit 4 3.2 2, one-sided, facing the room) is %u light, one-sided, 4 units before its middle (y %.1f), reach %.0f (the most allowed), colour %.3f %.3f %.3f (luma %.3f, cap %.2f)", n, made[0].pos[1], radius, made[0].color[0], made[0].color[1], made[0].color[2], lum, rules.cap);
        {   // the rules alone: a long tube, a speck, something dark, the scale
            EmissiveShapeIn tube = {}; tube.half[0] = 150; tube.half[1] = tube.half[2] = 3; for (int k = 0; k < 3; ++k) tube.axis[k][k] = 1; tube.area = 5655; tube.emissive[0] = 2; tube.emissive[1] = tube.emissive[2] = 0.2f;
            Light t4[4]; float tr = 0; const unsigned tn = EmissiveLightsFor(tube, rules, t4, nullptr, &tr);
            const bool spaced = tn == 4 && std::fabs(t4[0].pos[0] + 112.5f) < 0.01f && std::fabs(t4[1].pos[0] + 37.5f) < 0.01f && std::fabs(t4[3].pos[0] - 112.5f) < 0.01f && !(t4[0].flags & LIGHT_HEMI) && ((t4[0].flags >> LIGHT_SKIP_SHIFT) & 63) == 2;
            EmissiveShapeIn speck = tube; speck.half[0] = 2; speck.half[1] = speck.half[2] = 2; speck.area = 96; int w1 = 0, w2 = 0; const unsigned sn = EmissiveLightsFor(speck, rules, t4, &w1);
            EmissiveShapeIn dark = panel; dark.emissive[0] = dark.emissive[1] = dark.emissive[2] = 0; const unsigned dn = EmissiveLightsFor(dark, rules, t4, &w2);
            EmissiveShapeIn dim = panel; for (float& c : dim.emissive) c *= 0.05f; float r1 = 0, r4 = 0; EmissiveRules x4 = rules; x4.scale = 4; EmissiveLightsFor(dim, rules, t4, nullptr, &r1); const float l1 = Lum(t4[0].color); EmissiveLightsFor(dim, x4, t4, nullptr, &r4); const float l4 = Lum(t4[0].color);
            Expect(spaced && sn == 0 && w1 == ER_SMALL && dn == 0 && w2 == ER_DARK && r1 > rules.minRadius && std::fabs(r4 / r1 - 2) < 0.01f && std::fabs(l4 / l1 - 1) < 0.01f,
                   "the rules: a tube 300 units long is %u point lights 75 apart whose rays stop 8 units short of them (reach %.0f); a 4-unit speck gets none (too small), a shape that gives off nothing none; the panel 20 times dimmer reaches %.0f units, and with the power x 4 %.0f (twice as far, the same colour: %.3f, %.3f)", tn, tr, r1, r4, l1, l4);
        }
        const Light glow = made[0]; LOpt q;
        auto inBox = [](const V3& p, float x0, float x1, float y0, float y1, float z0, float z1) { return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1 && p.z >= z0 && p.z <= z1; };
        struct Mean { double front = 0, shadow = 0, wall = 0; long nFront = 0, nShadow = 0, nWall = 0; };
        auto measure = [&](const Pic& p, const Img& dp) { Mean m;
            for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { const float d = dp.at(x, y)[0]; if (!(d > 0 && d < 1)) continue; const V3 w = cam.Unproject(x + 0.5f, y + 0.5f, d); const float v = Shown(p.d, p.s, x, y);
                if (inBox(w, -110, -80, 400, 480, -1, 1)) { m.front += v; ++m.nFront; }                                    // the floor before the panel, beside the box's shadow
                else if (inBox(w, -160, -140, 430, 480, -1, 1)) { m.shadow += v; ++m.nShadow; }                           // the floor behind the box, seen from the panel
                else if (inBox(w, -260, -40, 599, 601, 40, 180) && !inBox(w, -182, -118, 590, 601, 88, 132)) { m.wall += v; ++m.nWall; } }   // the wall the panel hangs on, around it
            m.front /= (std::max)(m.nFront, 1L); m.shadow /= (std::max)(m.nShadow, 1L); m.wall /= (std::max)(m.nWall, 1L); return m; };
        // brute force (the light's own ray at every pixel): with the panel and the box, without the box, without the panel
        objects[iPanel].on = true; objects[iBlock].on = true; SetLamps({ glow });
        Pic full = Reference(cam, q, 1); albedoImg = RB(gAlbedo.Get()); Img dpFull = RB(gDepth.Get()); Mean mf = measure(full, dpFull);
        objects[iBlock].on = false; Pic open = Reference(cam, q, 1); albedoImg = RB(gAlbedo.Get()); Img dpOpen = RB(gDepth.Get()); Mean mo = measure(open, dpOpen);
        objects[iPanel].on = false; Pic bare = Reference(cam, q, 1); Img dpBare = RB(gDepth.Get());
        Expect(mf.nFront > 100 && mf.nShadow > 50 && mf.nWall > 500 && mf.front > 1e-4 && mf.wall <= 1e-6 * mf.front,
               "it lights the floor before it (mean %.5f over %ld pixels) and not the wall it hangs on (mean %.7f over %ld pixels around the panel)", mf.front, mf.nFront, mf.wall, mf.nWall);
        Expect(mf.shadow < 0.05 * mf.front && mo.shadow > 0.5 * mo.front, "the box before it casts a shadow: the floor behind the box has %.1f %% of the light of the floor beside it (%ld pixels; limit 5 %%), and %.0f %% with the box away", 100 * mf.shadow / mf.front, mf.nShadow, 100 * mo.shadow / (std::max)(mo.front, 1e-12));
        { double s = 0, dsum = 0; long px = 0; albedoImg = RB(gAlbedo.Get());
          for (int y = 0; y < (int)H; ++y) for (int x = 0; x < (int)W; ++x) { if (std::fabs(dpOpen.at(x, y)[0] - dpBare.at(x, y)[0]) > 1e-7f) continue; const float a = Shown(bare.d, bare.s, x, y); s += a; dsum += std::fabs(Shown(open.d, open.s, x, y) - a); ++px; }
          Expect(px > 1000 && s > 0 && dsum / s < 0.005, "the panel does not shadow its own light: with the panel in the scene the picture is %.3f %% from the one without it (limit 0.5 %%; the pixels that show the panel left out)", 100 * dsum / (std::max)(s, 1e-12)); }
        // the pass: against brute force after 32 frames, then 12 more frames - each against the one before - and the same for an ordinary lamp of the same place, reach and colour
        objects[iPanel].on = true; objects[iBlock].on = true;
        auto steady = [&](const Light& l, double* worst, double* toRef, const char* picture) { SetLamps({ l }); Pic rf = Reference(cam, q, 1); albedoImg = RB(gAlbedo.Get());
            passes.ResetHistory(); frameIndex = 97000; for (int i = 0; i < 32; ++i) LFrame(cam, cam, q); Pic prev = Result(); *toRef = Compare(prev, rf).rel; if (picture) SaveShown(out + picture, prev, 4);
            *worst = 0; for (int i = 0; i < 12; ++i) { LFrame(cam, cam, q); Pic p = Result(); *worst = (std::max)(*worst, Compare(p, prev).rel); prev = p; } };
        Light lamp = glow; lamp.flags &= ~(unsigned)LIGHT_HEMI; double wGlow = 0, wLamp = 0, rGlow = 0, rLamp = 0;
        steady(glow, &wGlow, &rGlow, "emissive_panel.png"); steady(lamp, &wLamp, &rLamp, "emissive_panel_as_lamp.png");
        Expect(rGlow < 0.03, "the pass after 32 frames is %.2f %% from brute force (limit 3 %%; the ordinary lamp: %.2f %%)", 100 * rGlow, 100 * rLamp);
        Expect(wGlow <= wLamp * 1.1 + 0.0005, "steadiness over 12 frames of a still view, the largest change from one frame to the next: %.3f %% with the panel's light, %.3f %% with an ordinary lamp of the same place, reach and colour (limit: the lamp's + 10 %% + 0.05 %%)", 100 * wGlow, 100 * wLamp);
        objects[iPanel].on = false; objects[iBlock].on = false; SetLamps(RoomLamps(20, false)); passes.ResetHistory();
    }
    PipboyCheck(cam, out);
    GoboCheck(cam, out);
    timings();    printf("\n%s (%d failed). Pictures in %s\n", failures ? "FAILED" : "ALL PASSED", failures, out.c_str());
    return failures ? 1 : 0;
}
