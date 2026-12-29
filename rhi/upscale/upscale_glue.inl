// F4RHI_UPSCALER=dlss | fsr | xess (menu row "Upscaler"; default dlss): whose upscaler sits in the anti-aliasing slot.
// F4RHI_DLSS stays the switch for the mode (quality, balanced, performance, native) whoever's it is. docs\port\upscalers.md
//   F4RHI_UPSCALER_SHARPEN=<0..1>   FSR's own sharpening pass (default 0: none)
//   F4RHI_UPSCALER_CHECK=1          the maker's checks of its inputs, in the log (diagnostic)
// Included into rhi\f4rhi.cpp in two parts: this one above ProbeDlss, the second (UP_GLUE_RUN) above DlssNative.
#ifndef UP_GLUE_RUN
static f4up::Upscaler g_up; static f4up::Camera g_upCamera;
static int g_upKind = -1;   // f4up::Kind: what was asked for, and after UpscalerStart what is used
static int UpKind() { if (g_upKind < 0) g_upKind = EnvIs("F4RHI_UPSCALER", "fsr") ? f4up::kFsr : EnvIs("F4RHI_UPSCALER", "xess") ? f4up::kXess : f4up::kDlss; return g_upKind; }
#else
static int FgAsked();
// Which upscaler this run uses. The one asked for; when it cannot run here, DLSS; when that cannot either (any card but NVIDIA's), Intel's on an Intel card and AMD's elsewhere, then the other.
static void UpscalerStart(ID3D11Device* device, UINT width, UINT height)
{
    const bool off = EnvIs("F4RHI_DLSS", "0"); const int asked = UpKind(); static const char* const names[] = { "DLSS", "FSR", "XeSS" };
    auto use = [&](int kind) -> bool { if (g_up.Init(g.device12.Get(), (f4up::Kind)kind, [](const char* line) { Log("%s", line); })) { g_upKind = kind; return true; } Log("upscaler: %s cannot be used: %s", names[kind], g_up.Why()); return false; };
    if (asked && !off && !use(asked)) g_upKind = f4up::kDlss;
    if (!g_upKind || FgAsked()) ProbeDlss(device, width, height);   // (NGX: frame generation needs it whoever upscales)
    const bool noDlss = EnvIs("F4RHI_UPSCALER_TEST", "nodlss"), asIntel = EnvIs("F4RHI_UPSCALER_TEST", "intel");   // for trying the choice below on an NVIDIA card (NGX finds copies of its files elsewhere on the PC, so hiding them shows nothing)
    if (!g_upKind && (noDlss || asIntel)) { g_dlss = 0; Log("upscaler: test: as if DLSS could not run%s", asIntel ? " and the card were Intel's" : ""); }
    if (!g_upKind && !g_dlss && !off) {
        const LUID id = g.device12->GetAdapterLuid(); UINT vendor = 0; ComPtr<IDXGIFactory4> f; ComPtr<IDXGIAdapter1> a; DXGI_ADAPTER_DESC1 d = {};
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumAdapterByLuid(id, IID_PPV_ARGS(&a))) && SUCCEEDED(a->GetDesc1(&d))) vendor = d.VendorId;
        const int first = vendor == 0x8086 || asIntel ? f4up::kXess : f4up::kFsr, second = first == f4up::kFsr ? f4up::kXess : f4up::kFsr;
        if (!(first != asked && use(first)) && second != asked) use(second);
    }
    if (g_upKind) { g_dlss = 1; for (int i = 0; i < 4; ++i) f4up::RenderSize(i, width, height, &g_dlssOptimal[i][0], &g_dlssOptimal[i][1]); g_dlssOptimal[4][0] = width; g_dlssOptimal[4][1] = height;
        char e[16]; if (GetEnvironmentVariableA("F4RHI_UPSCALER_SHARPEN", e, sizeof e)) { const float s = (float)atof(e); g_up.SetSharpness(s < 0 ? 0 : s > 1 ? 1 : s); } }
    if (off) g_dlss = 0;
    Log("upscaler: %s%s", off ? "none (F4RHI_DLSS=0)" : !g_dlss ? "none can run here" : names[g_upKind], !off && g_dlss && g_upKind != asked ? " (not the one asked for: see above)" : "");
}
// 1: the picture was written; 0: not this frame (the game's own picture stays). begin / run: DlssNative's.
static int UpNative(const F4RHI_DlssArgs* a, const D3D11_TEXTURE2D_DESC& out, UINT inW, UINT inH, ID3D12Resource* color, ID3D12Resource* depth, ID3D12Resource* motion, ID3D12Resource* target, const std::function<bool()>& begin, const std::function<bool()>& run, UINT64* last12, int test)
{
    static double before = 0; static double spent = 0; static long frames = 0, failed = 0; const double t0 = NowMs();
    f4dlss::Inputs in; in.color = color; in.depth = depth; in.motion = motion; in.output = target; in.renderW = inW; in.renderH = inH; in.outW = out.Width; in.outH = out.Height;
    in.jitterX = a->jitterX; in.jitterY = a->jitterY; in.mvScaleX = a->mvScaleX; in.mvScaleY = a->mvScaleY; in.reset = a->reset != 0;
    in.hdr = (a->flags & 1) != 0; in.mvJittered = (a->flags & 2) != 0; in.depthInverted = (a->flags & 4) != 0; in.autoExposure = (a->flags & 8) != 0; in.mvAtOutputSize = false;
    if (HdrOutOn() && g_out.peak > g_out.paper) in.rrHeadroom = (float)pow(g_out.peak / g_out.paper, 1 / 2.2);   // the signal goes above 1 (paper white)
    in.frameMs = before > 0 ? (float)(t0 - before) : 16.6f; if (in.frameMs < 1) in.frameMs = 1; if (in.frameMs > 100) in.frameMs = 100; before = t0;
    if (!g_up.Fits(in)) {
        WaitForD3D12(*last12);
        if (!g_up.Ensure(in)) { Log("upscaler: %s; the game's own anti-aliasing from here on", g_up.Why()); g_dlssRun.failed = true; return 0; }
        in.reset = true; Log("upscaler: %s ready in %.0f ms, its library holds %.0f MB, colour format %d (%s), depth range %.0f to %.0f, vertical angle %.1f degrees", g_up.Name(), NowMs() - t0, g_up.VramBytes() / 1048576.0, (int)color->GetDesc().Format,
            in.hdr ? "linear" : in.rrHeadroom > 1 ? "display-encoded, above paper white too" : "display-encoded", g_upCamera.nearZ, g_upCamera.farZ, g_upCamera.fovY * 57.29578f);
    }
    if (!begin()) { Log("upscaler: no command allocator"); g_dlssRun.failed = true; return 0; }
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Transition(color, D3D12_RESOURCE_STATE_COMMON, read); Transition(depth, D3D12_RESOURCE_STATE_COMMON, read); Transition(motion, D3D12_RESOURCE_STATE_COMMON, read); Transition(target, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const char* const label = g_upKind == f4up::kFsr ? "fsr" : "xess"; g_gpuTime.Begin(g.list.Get(), label); const bool ok = g_up.Evaluate(g.list.Get(), in, g_upCamera); g_gpuTime.End(g.list.Get(), label);
    Transition(color, read, D3D12_RESOURCE_STATE_COMMON); Transition(depth, read, D3D12_RESOURCE_STATE_COMMON); Transition(motion, read, D3D12_RESOURCE_STATE_COMMON); Transition(target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    g_gpuTime.Resolve(g.list.Get());
    const bool ran = run(); HRESULT hr;
    if (ran && FAILED(hr = g.device12->GetDeviceRemovedReason())) { Log("upscaler: Direct3D 12 device lost, 0x%08lx", hr); g_dlssRun.failed = true; return 0; }
    if (!ok || !ran) { if (failed++ < 5) Log("upscaler: %s", g_up.Why()); if (failed == 5) { Log("upscaler: given up; the game's own anti-aliasing from here on"); g_dlssRun.failed = true; } return 0; }
    if (test != 2 && g_dlssRun.writable) g.context11->CopyResource(a->output, g_dlssRun.writable.Get());   // (none: `target` is the output itself, DlssNative)
    spent += NowMs() - t0; if (++frames % 600 == 30) { Log("upscaler: %s: %.2f ms a frame on the CPU side (%ld frames, %ld failed), jitter %.3f %.3f", g_up.Name(), spent / (frames < 600 ? 30 : 600), frames, failed, a->jitterX, a->jitterY); spent = 0; }
    return 1;
}
#endif
