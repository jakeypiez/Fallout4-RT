// Where the upscaler sits: before the post effects on linear HDR colour (F4RHI_DLSS_HDR, docs\port\dlss_hdr.md)
// against after them on tone-mapped colour (the game's anti-aliasing slot, where DLSS runs today). On the real
// graphics card with NVIDIA's real libraries. Standalone: no game, no window.
//
// Everything but the order is rr_test.cpp's (branch w3-rr): its scene, traces, G-buffer, upscaler calls, reference and
// measures. build_hdr.ps1 cuts that file at its main() into rr_test_body.h, which is included here. rr_test already has
// the two orders as a property of a pipeline (Mode::toneMapFirst): its "display transform" pipeline state runs at render
// size in front of the upscaler when the flag is set, and at output size behind it when not, and the reference gets it
// at output size on the converged linear picture. This test swaps that pipeline state for a stand-in of the game's HDR
// effect (hdr_test.hlsl: bloom, then the same tone map), so "tone map first" becomes "bloom and tone map first":
//
//     SR, today's order      own denoiser, post effects at render size, Super Resolution on the 0..1 result (R11G11B10)
//     SR, HDR first          own denoiser, Super Resolution on linear colour with the HDR flag, post effects at output size
//     RR, today's order      raw traces, post effects at render size, Ray Reconstruction with f4rr's tone-map detour
//     RR, HDR first          raw traces, Ray Reconstruction on linear colour, post effects at output size
//
// each with the plain tone map (what the order alone costs) and with bloom in front of it (what post-processing at
// render size on unresolved colour costs on top), 2560 x 1440 -> 3840 x 2160, against a converged reference at
// 3840 x 2160 that had the same post effects applied at output size.
//
//   hdr_test.exe [folder] [-quick] [-light <factor>]     pictures and NGX's logs go to the folder (default .local\hdr_test)
// -light: the scene's light times this, and the display transform takes it back (a dark room, which the game's exposure
// brings up after the upscaler): shows whether the upscalers mind how dim the linear picture is.
#include "rr_test_body.h"
#include "hdr_test_post_cs.h"

static ComPtr<ID3D12PipelineState> psoPlain, psoPost;

// A reference again in another display transform: refTex still holds the converged linear picture of the last Reference().
static Img ReferenceDisplay(Size& full)
{
    rtp::Frame f; f.c.size[0] = (float)kOutW; f.c.size[1] = (float)kOutH; f.c.invSize[0] = 1.0f / kOutW; f.c.invSize[1] = 1.0f / kOutH;
    full.p.Bind(list.Get(), f);
    ID3D12Resource* in[6] = { nullptr, nullptr, refTex.Get() }; ID3D12Resource* out[3] = { outDisplay.Get() };
    Transition(out[0], kRead, kWrite); full.p.Custom(list.Get(), psoTonemap.Get(), "(test) display", kOutW, kOutH, in, out, 0, gLight, false); Transition(out[0], kWrite, kRead);
    return ReadBack(outDisplay.Get());
}

int main(int argc, char** argv)
{
    std::string out = ".local\\hdr_test"; bool quick = false;
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-quick")) quick = true; else if (!strcmp(argv[i], "-light") && i + 1 < argc) { const float f = (float)atof(argv[++i]); if (f > 0 && f != 1) memcpy(&gLight, &f, 4); } else out = argv[i]; }
    CreateDirectoryA(".local", nullptr); CreateDirectoryA(out.c_str(), nullptr); out += "\\"; setvbuf(stdout, nullptr, _IONBF, 0);
    W = kOutW; H = kOutH; RW = W; RH = H;
    {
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
    {
        wchar_t dir[MAX_PATH]; MultiByteToWideChar(CP_ACP, 0, out.c_str(), -1, dir, MAX_PATH);
        NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID("7d1c2b7e-6a54-4e0f-9b0e-f4a1c0de0001", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.1", dir, dev.Get());
        if (NVSDK_NGX_FAILED(r)) { printf("FAILED: NGX init 0x%08x\n", (unsigned)r); return 3; }
        if (NVSDK_NGX_FAILED(r = NVSDK_NGX_D3D12_GetCapabilityParameters(&ngx)) || !ngx) { printf("FAILED: NGX capability parameters 0x%08x\n", (unsigned)r); return 3; }
        int sr = 0; ngx->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &sr);
        if (!sr) { printf("FAILED: DLSS Super Resolution is not available (nvngx_dlss.dll beside the executable?)\n"); return 3; }
    }
    {
        D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 64; Check(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&queryHeap)), "query heap");
        queryBuffer = Buffer(64 * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    BuildScene();
    ComPtr<ID3D12Resource> cardTex, floorTex;
    {
        const UINT S = 64; std::vector<unsigned char> card(S * S * 4), floor(S * S * 4);
        for (UINT y = 0; y < S; ++y) for (UINT x = 0; x < S; ++x) { float cx = (x % 16) - 7.5f, cy = (y % 16) - 7.5f; bool hole = cx * cx + cy * cy < 5.5f * 5.5f;
            unsigned char* c = &card[(y * S + x) * 4]; c[0] = 190; c[1] = 170; c[2] = 120; c[3] = hole ? 0 : 255;
            unsigned char* f = &floor[(y * S + x) * 4]; unsigned char v = ((x / 8 + y / 8) & 1) ? 190 : 150; f[0] = f[1] = f[2] = v; f[3] = 255; }
        cardTex = MakeTexture(card, S); floorTex = MakeTexture(floor, S); Run();
    }
    static Size quality, native;   // 2560 x 1440 (the pipelines) and 3840 x 2160 (the reference)
    MakeSize(quality, 2560, 1440, cardTex.Get(), floorTex.Get()); MakeSize(native, kOutW, kOutH, cardTex.Get(), floorTex.Get());
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = native.p.RootSignature();
        auto make = [&](const unsigned char* code, size_t size, ComPtr<ID3D12PipelineState>& pso, const char* what) { d.CS.pShaderBytecode = code; d.CS.BytecodeLength = size; Check(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)), what); };
        make(kRrTestGbufferCs, sizeof kRrTestGbufferCs, psoGb, "g-buffer pipeline"); make(kRrTestMaterialCs, sizeof kRrTestMaterialCs, psoGbMaterial, "material pipeline");
        make(kRtTestCompositeCs, sizeof kRtTestCompositeCs, psoComposite, "composite pipeline"); make(kRrTestTonemapCs, sizeof kRrTestTonemapCs, psoPlain, "tone map pipeline");
        make(kRrTestAccumulateCs, sizeof kRrTestAccumulateCs, psoAccumulate, "sum pipeline"); make(kRrTestResolveCs, sizeof kRrTestResolveCs, psoResolve, "resolve pipeline");
        make(kHdrTestPostCs, sizeof kHdrTestPostCs, psoPost, "bloom and tone map pipeline");
    }
    const D3D12_RESOURCE_FLAGS ua = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    outTex = Texture(kOutW, kOutH, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead); outDisplay = Texture(kOutW, kOutH, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);
    accumTex = Texture(kOutW, kOutH, DXGI_FORMAT_R32G32B32A32_FLOAT, ua, kRead); refTex = Texture(kOutW, kOutH, DXGI_FORMAT_R16G16B16A16_FLOAT, ua, kRead);

    // ---- references: each scene converged once in linear light, then shown through both display transforms ----------
    struct Post { const char* name; ID3D12PipelineState* pso; Refs ref; } posts[2] = { { "tone map only", psoPlain.Get() }, { "bloom + tone map", psoPost.Get() } };
    const int refFrames = quick ? 24 : 128; const UINT refSpp = 64;
    printf("\nreference at %ux%u: %d frames x %u shadow and %u indirect rays a pixel; post effects applied to it at output size\n", kOutW, kOutH, refFrames, refSpp, refSpp);
    psoTonemap = psoPlain;
    { Img half = Reference(native, CameraAt(0), { 0, 0, 0 }, refFrames / 2, refSpp); Img halfPost; psoTonemap = psoPost; halfPost = ReferenceDisplay(native); psoTonemap = psoPlain;
      posts[0].ref.still = Reference(native, CameraAt(0), { 0, 0, 0 }, refFrames, refSpp); psoTonemap = psoPost; posts[1].ref.still = ReferenceDisplay(native); psoTonemap = psoPlain;
      const Diff a = Compare(half, posts[0].ref.still), b = Compare(halfPost, posts[1].ref.still);
      printf("    the reference against one of half as many frames: %.3f grey levels (tone map only), %.3f (bloom + tone map)\n", a.mae, b.mae);
      Expect(a.mae < 0.7 && b.mae < 0.7, "the reference has converged (%.3f, %.3f < 0.7 grey levels)", a.mae, b.mae);
      const Diff bloom = Compare(posts[1].ref.still, posts[0].ref.still);
      printf("    what the bloom stand-in adds to the reference: %.2f grey levels mean, %.1f at the 99th percentile\n", bloom.mae, bloom.p99);
      Expect(bloom.mae > 0.3, "the bloom stand-in changes the picture (%.2f grey levels mean)", bloom.mae); }
    if (!quick) {
        posts[0].ref.camera = Reference(native, CameraAt(-120 + 2.5f * 48), { 0, 0, 0 }, refFrames, refSpp); psoTonemap = psoPost; posts[1].ref.camera = ReferenceDisplay(native); psoTonemap = psoPlain;
        posts[0].ref.object = Reference(native, CameraAt(0), kBarEnd, refFrames, refSpp); psoTonemap = psoPost; posts[1].ref.object = ReferenceDisplay(native); psoTonemap = psoPlain;
    }
    for (Post& p : posts) { p.ref.stillEdges = EdgeMask(p.ref.still); if (!quick) { p.ref.cameraEdges = EdgeMask(p.ref.camera); p.ref.moved = ChangedMask(p.ref.still, p.ref.object); } }
    SavePng(out + "reference_plain_still.png", posts[0].ref.still, 2); SavePng(out + "reference_bloom_still.png", posts[1].ref.still, 2);

    // ---- jitter sign: measured by rr_test (NGX's offset is minus the sample's offset from the pixel centre) ----------
    jitterSign = -1.0f;

    // ---- the pipelines -------------------------------------------------------------------------------------------------
    static const Mode kSrNow = { "SR, today's order", true, false, false, false, true, false }, kSrHdr = { "SR, HDR first", true, false, false, false, false, false },
                      kRrNow = { "RR, today's order", false, true, true, true, true, true }, kRrHdr = { "RR, HDR first", false, true, true, true, false, false };
    const Mode* modes[4] = { &kSrNow, &kSrHdr, &kRrNow, &kRrHdr };
    struct Row { const char* post; const Mode* m; Result r; }; std::vector<Row> rows;
    for (int pi = 0; pi < 2; ++pi) {
        printf("\n2560x1440 -> 3840x2160, post effects: %s\n", posts[pi].name);
        psoTonemap = posts[pi].pso;
        for (int mi = 0; mi < 4; ++mi) { char tag[64]; snprintf(tag, sizeof tag, "%s_%d", pi ? "bloom" : "plain", mi);
            Row row = { posts[pi].name, modes[mi], RunMode(quality, *modes[mi], posts[pi].ref, out, tag, quick) };
            Expect(row.r.ok, "%s, %s: every evaluate succeeded", posts[pi].name, modes[mi]->name); rows.push_back(row); }
    }
    if (quality.sr) { NVSDK_NGX_D3D12_ReleaseFeature(quality.sr); quality.sr = nullptr; }
    quality.rr.Release(); native.rr.Release();

    printf("\nerror against the reference in display space, grey levels of 255 (mean | 99th percentile | PSNR dB)\n");
    printf("%-18s %-20s %-22s %-22s %-22s %-8s %-22s %-22s %-22s %-22s\n", "post effects", "pipeline", "still, frame 8", "still, frame 64", "  on edges", "flicker", "camera moving", "  on edges", "object moving", "  where it moved");
    for (const Row& w : rows) { const Result& r = w.r; auto cell = [](const Diff& d) { static char b[16][40]; static int k = 0; char* s = b[k++ & 15]; snprintf(s, 40, "%5.2f | %5.1f | %4.1f", d.mae, d.p99, d.psnr); return s; };
        printf("%-18s %-20s %-22s %-22s %-22s %-8.3f %-22s %-22s %-22s %-22s\n", w.post, w.m->name, cell(r.still8), cell(r.still64), cell(r.stillEdges), r.flicker.mae, cell(r.camera), cell(r.cameraEdges), cell(r.object), cell(r.objectArea)); }
    printf("\nGPU time of the upscaler a frame, ms (timestamps over 30 still frames; mean, and the least-disturbed frame; the card may be shared)\n");
    for (const Row& w : rows) printf("%-18s %-20s %8.2f %8.2f\n", w.post, w.m->name, w.r.ms[3], w.r.msMin[3]);

    // what must hold: with post effects in the picture, the upscaler in front of them is not worse than behind them
    for (int pi = 0; pi < 2; ++pi) for (int k = 0; k < 2; ++k) { const Result& now = rows[pi * 4 + k * 2].r, &hdr = rows[pi * 4 + k * 2 + 1].r;
        Expect(now.ok && hdr.ok && hdr.still64.mae <= now.still64.mae * 1.05, "%s, %s: HDR first is at least as near the reference standing still (%.2f against %.2f)", posts[pi].name, k ? "RR" : "SR", hdr.still64.mae, now.still64.mae);
        if (!quick) Expect(now.ok && hdr.ok && hdr.camera.mae <= now.camera.mae * 1.05, "%s, %s: and with the camera moving (%.2f against %.2f)", posts[pi].name, k ? "RR" : "SR", hdr.camera.mae, now.camera.mae); }
    printf("\n%d check(s) failed\n", failures);
    NVSDK_NGX_D3D12_Shutdown1(dev.Get());
    return failures ? 1 : 0;
}
