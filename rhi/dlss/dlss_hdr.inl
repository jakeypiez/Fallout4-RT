// DLSS on the linear HDR scene colour, before the game's image-space effects (docs/port/dlss_hdr.md).
//
// Included into rhi\f4rhi.cpp just above F4RHI_DlssGame, after the mv includes. Uses from there: g, Log, EnvIs, ComPtr,
// ContextState11, game::, g_dlss, g_dlssOn, g_presentIndex, F4RHI_DlssArgs / F4RHI_Dlss, FgTake, MvWanted / MvBefore /
// MvAfter, ReadCameraCache / FgReadCamera, fg.
//
//   F4RHI_DLSS_HDR=1           the switch (default off). Native mode, DLSS on (F4RHI_DLSS=...), and a game executable
//                              that calls the export below; anything missing and DLSS stays in the anti-aliasing slot.
//   F4RHI_DLSS_HDR_FLAGS=<n>   the DLSS create flags instead of 25 (1 HDR + 8 auto-exposure + 16 vectors at render size)
//   F4RHI_DLSS_HDR_STRETCH=<m> which render-size buffers are stretched to the whole target after the upscale:
//                              1 depth (depth target 1), 2 motion (target 32), 4 mask (target 30), 8 the VATS target (15).
//                              Default 15.
//   F4RHI_DLSS_HDR_KEEPJITTER=1  the game's jitter offsets are not zeroed for the passes after the upscale (comparison)
//
// The game calls   int F4RHI_DlssHdr(int stage, void* rendererData, void* renderTargetManager, float* offsets)
//   stage 0  end of DrawWorld::Render_PreUI: the scene colour (target 1, R11G11B10 float, linear, in the top-left
//            render-size rectangle) is complete. DLSS turns the rectangle into the whole of target 1; depth, motion and
//            the mask are stretched likewise. Returns 1 when target 1 now holds an output-size picture.
//   stage 1  before image-space effects read target 1 (DrawWorld::Imagespace, the pause blur): when target 1 holds an
//            output-size picture, the engine's dynamic-resolution ratios become 1, "use the dynamic viewport" is cleared
//            and the jitter offsets are zeroed. Returns 1 when it changed them (the caller then refreshes the dynamic
//            triangle's texture coordinates).
//   stage 2  after those effects: everything stage 1 changed is put back. Returns 1 when it put something back.
// offsets: BSGraphics::State fOffsetX, fOffsetY (two floats, the frame's jitter in clip units of the output size).
//
// From stage 0 to stage 2 two 16-bit float textures of ours stand in for the game's targets 1 and 2 (N11_StandIns): those
// keep 6, 6 and 5 bits below the leading one, which was hidden as long as the upscaler came after them and averaged many
// jittered frames. With nothing behind them any more the steps would stay in the picture, as contour lines in skies and
// dark rooms. Everything of the game's that names the two targets in that stretch reads and writes the 16-bit ones.
// The switch is read again every quarter of a second (a menu row; the two orders can be compared on the spot).

static struct DlssHdr {
    int asked = -1; bool full = false, inside = false, said = false; UINT64 lastRun = 0, readAt = 0;
    float savedRatio[4] = {}; char savedFlag = 0; float savedOffsets[2] = {}; bool saved = false;
    bool tried = false, ready = false; long frames = 0, passes = 0;
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> loadPs, stretchPs, depthPs, noisePs; ComPtr<ID3D11Buffer> args;
    ComPtr<ID3D11SamplerState> point, linear; ComPtr<ID3D11RasterizerState> raster; ComPtr<ID3D11DepthStencilState> noDepth, writeDepth; ComPtr<ID3D11BlendState> noBlend;
    ComPtr<ID3D11Texture2D> depthScratch; ComPtr<ID3D11RenderTargetView> depthScratchRtv; ComPtr<ID3D11ShaderResourceView> depthScratchSrv;
    // The stand-ins: [0] for target 1, [1] for target 2. deepAll: [1] with its fourth channel (srv reads 1 there, as an R11G11B10 texture does).
    ComPtr<ID3D11Texture2D> deep[2]; ComPtr<ID3D11RenderTargetView> deepRtv[2]; ComPtr<ID3D11ShaderResourceView> deepSrv[2], deepAll; ComPtr<ID3D11UnorderedAccessView> deepUav[2];
    UINT deepW = 0, deepH = 0; bool deepFailed = false, open = false; long leftOpen = 0, held = 0;
    float camWas[6] = {}; bool camHave = false; long cuts = 0;
} g_hdr;

static bool DlssHdrAsked()
{
    if (g_hdr.asked < 0) { g_hdr.asked = EnvIs("F4RHI_DLSS_HDR", "1") ? 1 : 0; g_hdr.readAt = g_presentIndex;
        if (g_hdr.asked && g.mode != 3) { g_hdr.asked = 0; Log("DLSS before post-processing (F4RHI_DLSS_HDR): native mode only; DLSS stays in the anti-aliasing slot"); } }
    return g_hdr.asked == 1;
}

extern "C" void N11_StandIns(ID3D11DeviceContext* context, unsigned n, IUnknown* const* was, IUnknown* const* now);
extern "C" void N11_ViewOpaque(ID3D11ShaderResourceView* view);
static bool DlssHdrDeep(ID3D11Device* device, UINT w, UINT h)   // the two textures, made at the first use
{
    if (g_hdr.deep[1] && g_hdr.deepW == w && g_hdr.deepH == h) return true;
    if (g_hdr.deepFailed) return false;
    for (int i = 0; i < 2; ++i) { g_hdr.deep[i].Reset(); g_hdr.deepRtv[i].Reset(); g_hdr.deepSrv[i].Reset(); g_hdr.deepUav[i].Reset(); } g_hdr.deepAll.Reset();
    D3D11_TEXTURE2D_DESC d = {}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1; d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; d.MiscFlags = D3D11_RESOURCE_MISC_SHARED;   // "shared": parked by the layer, so the upscaler writes it as it is
    HRESULT hr = S_OK;
    for (int i = 0; i < 2 && SUCCEEDED(hr); ++i) if (SUCCEEDED(hr = device->CreateTexture2D(&d, nullptr, &g_hdr.deep[i])) && SUCCEEDED(hr = device->CreateRenderTargetView(g_hdr.deep[i].Get(), nullptr, &g_hdr.deepRtv[i])) &&
        SUCCEEDED(hr = device->CreateShaderResourceView(g_hdr.deep[i].Get(), nullptr, &g_hdr.deepSrv[i]))) { N11_ViewOpaque(g_hdr.deepSrv[i].Get()); hr = device->CreateUnorderedAccessView(g_hdr.deep[i].Get(), nullptr, &g_hdr.deepUav[i]); }
    if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(g_hdr.deep[1].Get(), nullptr, &g_hdr.deepAll);
    if (FAILED(hr)) { g_hdr.deepFailed = true; g_hdr.deep[1].Reset(); g_hdr.deep[0].Reset(); Log("DLSS before post-processing: no 16-bit targets (%ux%u, 0x%08lx); DLSS stays in the anti-aliasing slot", w, h, hr); return false; }
    g_hdr.deepW = w; g_hdr.deepH = h;
    return true;
}
static void DlssHdrClose() { if (g_hdr.open) { N11_StandIns(g.context11.Get(), 0, nullptr, nullptr); g_hdr.open = false; } }
static void DlssHdrOpen(const game::RendererData* rd, const UINT* rtIds)
{
    IUnknown* was[6] = {}; IUnknown* now[6] = {}; unsigned n = 0;
    for (int i = 0; i < 2; ++i) { const UINT id = rtIds[1 + i]; if (id >= 101) continue; const game::RenderTarget& t = rd->renderTargets[id]; if (!t.texture) continue;
        D3D11_TEXTURE2D_DESC d; t.texture->GetDesc(&d); if (d.Width != g_hdr.deepW || d.Height != g_hdr.deepH) continue;
        if (t.rtView) { was[n] = t.rtView; now[n++] = g_hdr.deepRtv[i].Get(); } if (t.srView) { was[n] = t.srView; now[n++] = g_hdr.deepSrv[i].Get(); } if (t.uaView) { was[n] = t.uaView; now[n++] = g_hdr.deepUav[i].Get(); } }
    N11_StandIns(g.context11.Get(), n, was, now); g_hdr.open = true;
}
// F4RHI_Frame, once a present: a frame that never reached stage 2 (not expected), and the switch again.
static void DlssHdrPresent()
{
    if (g_hdr.open) { DlssHdrClose(); if (g_hdr.leftOpen++ < 5) Log("DLSS before post-processing: the 16-bit targets were still in place at present %llu: taken away", (unsigned long long)g_presentIndex); }
    if (g_hdr.saved) { g_hdr.saved = g_hdr.inside = false; if (g_hdr.leftOpen++ < 5) Log("DLSS before post-processing: stage 2 did not come before present %llu", (unsigned long long)g_presentIndex); }   // (F4RHI_Frame writes the ratios again right after this)
    if (g_hdr.asked >= 0 && g_presentIndex - g_hdr.readAt >= 15 && g.mode == 3) { const int was = g_hdr.asked; g_hdr.asked = -1;
        if ((DlssHdrAsked() ? 1 : 0) != was) Log("DLSS before post-processing: %s from here on", was ? "off (DLSS in the anti-aliasing slot, after the tone map)" : "on (DLSS on the scene's own light, before bloom and tone map)"); }
}

static const char kDlssHdrShader[] = R"f4rhi(
cbuffer Args : register(b0) { float4 scale; };   // xy: rendered rectangle / texture size, zw: the last texel centre inside it
Texture2D<float4> t : register(t0);
SamplerState sPoint : register(s0);
SamplerState sLinear : register(s1);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) { V o; o.uv = float2((id << 1) & 2, id & 2); o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
float4 load(V i) : SV_Target { return t.Load(int3(i.pos.xy, 0)); }
// The finished picture into an 8-bit one: less than one step of fine noise before the rounding, so that a dark smooth surface has no contour lines (as in rr_guides.hlsl).
// scale.x: the step (1 / 255), scale.y: 0..1, another number each frame
float4 noise(V i) : SV_Target
{
    float4 c = t.Load(int3(i.pos.xy, 0)); const float2 at = floor(i.pos.xy) + scale.y * float2(397, 211);
    const float3 n = frac(52.9829189 * frac(float3(dot(at, float2(0.06711056, 0.00583715)), dot(at + float2(47, 17), float2(0.06711056, 0.00583715)), dot(at + float2(19, 71), float2(0.06711056, 0.00583715)))));
    c.rgb = max(c.rgb, 0); c.rgb += (n - 0.5) * min(scale.x, 2 * c.rgb); return c;
}
float4 stretch(V i) : SV_Target { return t.SampleLevel(sLinear, min(i.uv * scale.xy, scale.zw), 0); }
float depth(V i) : SV_Depth { return t.SampleLevel(sPoint, min(i.uv * scale.xy, scale.zw), 0).r; }
)f4rhi";

static bool DlssHdrReady(ID3D11Device* device)
{
    if (g_hdr.tried) return g_hdr.ready;
    g_hdr.tried = true;
    ComPtr<ID3DBlob> v, a, b, c, e, err; HRESULT hr;
    if (FAILED(hr = D3DCompile(kDlssHdrShader, sizeof kDlssHdrShader - 1, "dlsshdr", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &err)) ||
        FAILED(hr = D3DCompile(kDlssHdrShader, sizeof kDlssHdrShader - 1, "dlsshdr", nullptr, nullptr, "load", "ps_5_0", 0, 0, &a, &err)) ||
        FAILED(hr = D3DCompile(kDlssHdrShader, sizeof kDlssHdrShader - 1, "dlsshdr", nullptr, nullptr, "stretch", "ps_5_0", 0, 0, &b, &err)) ||
        FAILED(hr = D3DCompile(kDlssHdrShader, sizeof kDlssHdrShader - 1, "dlsshdr", nullptr, nullptr, "noise", "ps_5_0", 0, 0, &e, &err)) ||
        FAILED(hr = D3DCompile(kDlssHdrShader, sizeof kDlssHdrShader - 1, "dlsshdr", nullptr, nullptr, "depth", "ps_5_0", 0, 0, &c, &err))) {
        Log("DLSS before post-processing: shader -> 0x%08lx %s", hr, err ? (const char*)err->GetBufferPointer() : ""); return false; }
    D3D11_BUFFER_DESC bd = {}; bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC s = {}; s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; s.MaxLOD = D3D11_FLOAT32_MAX; s.ComparisonFunc = D3D11_COMPARISON_NEVER;
    D3D11_SAMPLER_DESC l = s; l.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    D3D11_RASTERIZER_DESC r = {}; r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_NONE; r.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC d = {}; d.DepthEnable = FALSE; d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    D3D11_DEPTH_STENCIL_DESC w = {}; w.DepthEnable = TRUE; w.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; w.DepthFunc = D3D11_COMPARISON_ALWAYS;   // stencil off: left as it is
    D3D11_BLEND_DESC bl = {}; bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(hr = device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &g_hdr.vs)) ||
        FAILED(hr = device->CreatePixelShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &g_hdr.loadPs)) ||
        FAILED(hr = device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_hdr.stretchPs)) ||
        FAILED(hr = device->CreatePixelShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &g_hdr.depthPs)) || FAILED(hr = device->CreatePixelShader(e->GetBufferPointer(), e->GetBufferSize(), nullptr, &g_hdr.noisePs)) ||
        FAILED(hr = device->CreateBuffer(&bd, nullptr, &g_hdr.args)) || FAILED(hr = device->CreateSamplerState(&s, &g_hdr.point)) || FAILED(hr = device->CreateSamplerState(&l, &g_hdr.linear)) ||
        FAILED(hr = device->CreateRasterizerState(&r, &g_hdr.raster)) || FAILED(hr = device->CreateDepthStencilState(&d, &g_hdr.noDepth)) ||
        FAILED(hr = device->CreateDepthStencilState(&w, &g_hdr.writeDepth)) || FAILED(hr = device->CreateBlendState(&bl, &g_hdr.noBlend))) {
        Log("DLSS before post-processing: objects -> 0x%08lx", hr); return false; }
    return g_hdr.ready = true;
}

// One triangle with `ps` reading `srv` into `rtv` and/or `dsv`, viewport w x h. The caller keeps the context's state.
static void DlssHdrPass(ID3D11DeviceContext* c, ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv, ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv, UINT w, UINT h, float sx, float sy, UINT texW, UINT texH, UINT rw, UINT rh)
{
    D3D11_MAPPED_SUBRESOURCE map; if (FAILED(c->Map(g_hdr.args.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) return;
    float* a = static_cast<float*>(map.pData); a[0] = sx; a[1] = sy; a[2] = (rw - 0.5f) / (float)texW; a[3] = (rh - 0.5f) / (float)texH; c->Unmap(g_hdr.args.Get(), 0);
    ID3D11SamplerState* smp[2] = { g_hdr.point.Get(), g_hdr.linear.Get() }; ID3D11Buffer* cb = g_hdr.args.Get();
    D3D11_VIEWPORT v = { 0, 0, (float)w, (float)h, 0, 1 }; D3D11_RECT sc = { 0, 0, (LONG)w, (LONG)h }; const float factor[4] = {};
    ID3D11ShaderResourceView* none[1] = {}; c->PSSetShaderResources(0, 1, none);
    c->OMSetRenderTargets(rtv ? 1 : 0, rtv ? &rtv : nullptr, dsv); c->OMSetBlendState(g_hdr.noBlend.Get(), factor, 0xffffffff);
    c->OMSetDepthStencilState(dsv ? g_hdr.writeDepth.Get() : g_hdr.noDepth.Get(), 0);
    c->RSSetState(g_hdr.raster.Get()); c->RSSetViewports(1, &v); c->RSSetScissorRects(1, &sc);
    c->IASetInputLayout(nullptr); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(g_hdr.vs.Get(), nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->GSSetShader(nullptr, nullptr, 0); c->HSSetShader(nullptr, nullptr, 0); c->DSSetShader(nullptr, nullptr, 0);
    c->PSSetShaderResources(0, 1, &srv); c->PSSetSamplers(0, 2, smp); c->PSSetConstantBuffers(0, 1, &cb);
    c->Draw(3, 0);
    c->PSSetShaderResources(0, 1, none); ID3D11RenderTargetView* noRt = nullptr; c->OMSetRenderTargets(1, &noRt, nullptr);
    ++g_hdr.passes;
}

// A render-size colour target (the rectangle rw x rh at the top left) stretched over the whole of itself, by way of a copy.
static bool DlssHdrStretchColour(ID3D11Device* device, ID3D11DeviceContext* c, const game::RenderTarget& t, ComPtr<ID3D11Texture2D>& scratch, UINT rw, UINT rh)
{
    if (!t.texture || !t.rtView) return false;
    D3D11_TEXTURE2D_DESC want; t.texture->GetDesc(&want); D3D11_TEXTURE2D_DESC have = {}; if (scratch) scratch->GetDesc(&have);
    if (!scratch || have.Width != want.Width || have.Height != want.Height || have.Format != want.Format) {
        D3D11_TEXTURE2D_DESC m = want; m.MipLevels = 1; m.ArraySize = 1; m.SampleDesc.Count = 1; m.SampleDesc.Quality = 0; m.Usage = D3D11_USAGE_DEFAULT; m.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; m.CPUAccessFlags = 0; m.MiscFlags = 0;
        scratch.Reset(); if (FAILED(device->CreateTexture2D(&m, nullptr, &scratch))) return false; }
    ComPtr<ID3D11ShaderResourceView> srv; if (FAILED(device->CreateShaderResourceView(scratch.Get(), nullptr, &srv))) return false;
    D3D11_BOX box = { 0, 0, 0, rw, rh, 1 }; c->CopySubresourceRegion(scratch.Get(), 0, 0, 0, 0, t.texture, 0, &box);
    DlssHdrPass(c, g_hdr.stretchPs.Get(), srv.Get(), t.rtView, nullptr, want.Width, want.Height, (float)rw / want.Width, (float)rh / want.Height, want.Width, want.Height, rw, rh);
    return true;
}

// The same for the depth target: its rectangle is read into a 32-bit float copy, then written back over the whole
// target through SV_Depth (nearest sample; stencil is not touched, so outside the old rectangle it is whatever it was).
static bool DlssHdrStretchDepth(ID3D11Device* device, ID3D11DeviceContext* c, const game::DepthStencilTarget& t, UINT rw, UINT rh)
{
    if (!t.texture || !t.srViewDepth || !t.dsView[0]) return false;
    D3D11_TEXTURE2D_DESC want; t.texture->GetDesc(&want); D3D11_TEXTURE2D_DESC have = {}; if (g_hdr.depthScratch) g_hdr.depthScratch->GetDesc(&have);
    if (!g_hdr.depthScratch || have.Width != rw || have.Height != rh) {   // (only the rectangle)
        D3D11_TEXTURE2D_DESC m = {}; m.Width = rw; m.Height = rh; m.MipLevels = 1; m.ArraySize = 1; m.SampleDesc.Count = 1; m.Format = DXGI_FORMAT_R32_FLOAT; m.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        g_hdr.depthScratch.Reset(); g_hdr.depthScratchRtv.Reset(); g_hdr.depthScratchSrv.Reset();
        if (FAILED(device->CreateTexture2D(&m, nullptr, &g_hdr.depthScratch)) || FAILED(device->CreateRenderTargetView(g_hdr.depthScratch.Get(), nullptr, &g_hdr.depthScratchRtv)) ||
            FAILED(device->CreateShaderResourceView(g_hdr.depthScratch.Get(), nullptr, &g_hdr.depthScratchSrv))) { g_hdr.depthScratch.Reset(); return false; } }
    DlssHdrPass(c, g_hdr.loadPs.Get(), t.srViewDepth, g_hdr.depthScratchRtv.Get(), nullptr, rw, rh, 1, 1, rw, rh, rw, rh);
    DlssHdrPass(c, g_hdr.depthPs.Get(), g_hdr.depthScratchSrv.Get(), nullptr, t.dsView[0], want.Width, want.Height, 1, 1, rw, rh, rw, rh);
    return true;
}

// A colour target by way of the second stand-in, whose picture nobody needs at stage 0 (no copy of the target's size of its own; 16-bit floats hold what these targets hold).
static void DlssHdrStretchDeep(ID3D11DeviceContext* c, const game::RenderTarget& t, UINT rw, UINT rh)
{
    if (!t.texture || !t.rtView || !t.srView) return;
    D3D11_TEXTURE2D_DESC want; t.texture->GetDesc(&want); if (rw > g_hdr.deepW || rh > g_hdr.deepH) return;
    DlssHdrPass(c, g_hdr.loadPs.Get(), t.srView, g_hdr.deepRtv[1].Get(), nullptr, rw, rh, 1, 1, rw, rh, rw, rh);
    DlssHdrPass(c, g_hdr.stretchPs.Get(), g_hdr.deepAll.Get(), t.rtView, nullptr, want.Width, want.Height, (float)rw / g_hdr.deepW, (float)rh / g_hdr.deepH, g_hdr.deepW, g_hdr.deepH, rw, rh);
}

#include "../classic/meter.inl"   // the classic view's own light meter

// Stage 0.
static int DlssHdrUpscale(void* rendererData, void* renderTargetManager, const float* offsets)
{
    g_hdr.full = false;   // a world frame was drawn: target 1 holds a render-size rectangle again
    if (g_hdr.open) DlssHdrClose();   // (a stage 0 whose stage 2 never came: not expected)
    meter::Stage(rendererData, renderTargetManager);   // before any upscaler, whether that comes before the image-space effects or after them
    DlssOnInit();
    if (!DlssHdrAsked() || !g_dlssOn || !g_dlss || !rendererData || !renderTargetManager || !offsets) return 0;
    const game::RendererData* rd = static_cast<const game::RendererData*>(rendererData);
    const UINT* rtIds = reinterpret_cast<const UINT*>(static_cast<const char*>(renderTargetManager) + game::kRenderTargetIds);
    const UINT* dsIds = reinterpret_cast<const UINT*>(static_cast<const char*>(renderTargetManager) + game::kDepthStencilTargetIds);
    const UINT s = rtIds[game::RT_MAIN], m = rtIds[game::RT_MOTION], k = rtIds[30], vats = rtIds[15], ds = dsIds[game::DS_MAIN];
    if (s >= 101 || m >= 101 || ds >= 13) return 0;
    F4RHI_DlssArgs a = {}; a.color = a.output = rd->renderTargets[s].texture; a.motion = rd->renderTargets[m].texture; a.depth = rd->depthStencilTargets[ds].texture;
    if (!a.color || !a.motion || !a.depth) return 0;
    D3D11_TEXTURE2D_DESC in; a.color->GetDesc(&in);
    if (!g.device11 || !g.context11 || !DlssHdrReady(g.device11.Get()) || !DlssHdrDeep(g.device11.Get(), in.Width, in.Height)) return 0;
    a.output = g_hdr.deep[0].Get();
    static float sign = 0; if (sign == 0) { char e[8]; sign = GetEnvironmentVariableA("F4RHI_DLSSJITTER", e, sizeof e) ? (float)atof(e) : 1.0f; if (sign == 0) sign = 1e-9f; }
    a.jitterX = offsets[0] * 0.5f * in.Width * sign; a.jitterY = -offsets[1] * 0.5f * in.Height * sign;   // as F4RHI_DlssGame
    const float* ratio = reinterpret_cast<const float*>(static_cast<const char*>(renderTargetManager) + f4addr::Get().rtmRatios);
    const bool scaled = ratio[0] > 0.3f && ratio[0] < 1 && ratio[1] > 0.3f && ratio[1] < 1;
    if (scaled) { a.renderWidth = (unsigned)floorf(in.Width * ratio[0]); a.renderHeight = (unsigned)floorf(in.Height * ratio[1]); }
    const UINT rw = a.renderWidth ? a.renderWidth : in.Width, rh = a.renderHeight ? a.renderHeight : in.Height;
    a.mvScaleX = (float)rw; a.mvScaleY = (float)rh;
    static int flags = -1; if (flags < 0) { char e[8]; flags = GetEnvironmentVariableA("F4RHI_DLSS_HDR_FLAGS", e, sizeof e) ? atoi(e) : 25; }
    a.flags = flags;
    const bool wantMv = MvWanted(); MvFrame mvf; if (wantMv) mvf = MvBefore(a.color, a.depth, a.motion, a.output, a.renderWidth, a.renderHeight);
    ground::Take(a.depth, rw, rh);   // the classic mode's lines on the ground (classic\ground.inl)
    if (fg.most) FgTake(a.depth, a.motion, rw, rh, offsets[0], offsets[1]);   // frame generation's depth and motion, at render size, before they are stretched
    a.reset = g_presentIndex > g_hdr.lastRun + 2; g_hdr.lastRun = g_presentIndex;
    { CameraRead cam; CameraPick pick; FgCam c;   // a camera cut, as in F4RHI_DlssGame
      if (ReadCameraCache(&cam, &pick) && FgReadCamera(pick.picked, &c)) {
          const float dx = c.pos[0] - g_hdr.camWas[0], dy = c.pos[1] - g_hdr.camWas[1], dz = c.pos[2] - g_hdr.camWas[2], turn = c.dir[0] * g_hdr.camWas[3] + c.dir[1] * g_hdr.camWas[4] + c.dir[2] * g_hdr.camWas[5];
          if (g_hdr.camHave && !a.reset && (dx * dx + dy * dy + dz * dz > (classic::On() ? 4000.0f * 4000.0f : 400.0f * 400.0f) || turn < 0.5f)) { a.reset = 1; if (g_hdr.cuts++ < 20) Log("DLSS before post-processing: camera cut: history dropped"); }
          memcpy(g_hdr.camWas, c.pos, 12); memcpy(g_hdr.camWas + 3, c.dir, 12); g_hdr.camHave = true;
          UpCamera(c); } }   // F4RHI_UPSCALER: the lens for FSR
    if (g_dlssDump[0]) { char name[48]; strcpy_s(name, g_dlssDump); g_dlssDump[0] = 0;
        Log("DLSS dump %s (before post-processing, linear colour): render %ux%u, jitter %.4f %.4f pixels, reset %d", name, rw, rh, a.jitterX, a.jitterY, a.reset);
        DlssDumpOne(a.color, name, "colour", 0, rw, rh, 0, 0); DlssDumpOne(a.motion, name, "motion", 1, rw, rh, a.mvScaleX, a.mvScaleY); DlssDumpOne(a.depth, name, "depth", 2, rw, rh, 0, 0); }
    if (RrActive()) RrCollect(rd, rtIds);   // F4RHI_DLSS_RR: this frame's G-buffer and camera for Ray Reconstruction's guides, before the stretch below rewrites target 30 (docs/port/dlss_hdr.md; with flags bit 0 RrNative takes the colour as linear HDR, no tone-map detour)
    const int ok = F4RHI_Dlss(&a);
    if (!ok) { static int said = 0; if (said++ < 3) Log("DLSS before post-processing: the evaluate did not run; this frame keeps the old order"); return 0; }
    if (wantMv) MvAfter(mvf);
    if (scaled) {   // what later passes read beside the colour, brought to the same extent
        static int which = -1; if (which < 0) { char e[8]; which = GetEnvironmentVariableA("F4RHI_DLSS_HDR_STRETCH", e, sizeof e) ? atoi(e) : 15; }
        ID3D11Device* device = g.device11.Get(); ID3D11DeviceContext* c = g.context11.Get();
        if (which) { ContextState11 saved(c);
            if (which & 1) DlssHdrStretchDepth(device, c, rd->depthStencilTargets[ds], rw, rh);
            if (which & 2) DlssHdrStretchDeep(c, rd->renderTargets[m], rw, rh);
            if ((which & 4) && k < 101) DlssHdrStretchDeep(c, rd->renderTargets[k], rw, rh);
            if ((which & 8) && vats < 101) DlssHdrStretchDeep(c, rd->renderTargets[vats], rw, rh); }   // VATS queries and mask were drawn at render size just before; effect 12 reads them later
    }
    DlssHdrOpen(rd, rtIds);   // from here to stage 2 whoever names target 1 or 2 has the 16-bit one (the copy a menu that holds the picture makes included)
    g_hdr.full = true;
    if (!g_hdr.said) { g_hdr.said = true; Log("DLSS before post-processing (F4RHI_DLSS_HDR): target 1 (format %d) %ux%u -> %ux%u in a 16-bit float target, which stands for it until the image-space effects are done, flags 0x%x; depth, motion, mask and VATS target stretched; the effects run at ratio 1", (int)in.Format, rw, rh, in.Width, in.Height, a.flags); }
    if (++g_hdr.frames % 600 == 40) Log("DLSS before post-processing: %ld frames, %ld passes of its own, jitter %.3f %.3f pixels", g_hdr.frames, g_hdr.passes, a.jitterX, a.jitterY);
    return 1;
}

extern "C" __declspec(dllexport) int __cdecl F4RHI_DlssHdr(int stage, void* rendererData, void* renderTargetManager, float* offsets)
{
    if (stage == 0) return DlssHdrUpscale(rendererData, renderTargetManager, offsets);
    if (stage == 3) { ++g_presentIndex; DlssHdrPresent(); return 0; }   // never the game: rhi\dlss\test\stage_test.cpp says that a present went by (F4RHI_Frame reads the game's own memory)
    if (!renderTargetManager) return 0;
    char* mgr = static_cast<char*>(renderTargetManager); float* f = reinterpret_cast<float*>(mgr + f4addr::Get().rtmRatios); const size_t dynVp = f4addr::Get().rtmDynVp;
    if (stage == 1) {
        if (!g_hdr.full || g_hdr.saved) return MenuScaleBegin(rendererData, mgr);   // F4RHI_MENUSCALE (dlss/menu_scale.inl): a pause frame under a render scale. (`full` alone decides: a held picture stays output-size when the switch goes off meanwhile)
        if (!g_hdr.open && rendererData && g_hdr.deep[1]) {   // no stage 0 in this frame (a menu holds the picture): target 1 holds it, put back by the game
            const game::RendererData* rd = static_cast<const game::RendererData*>(rendererData); const UINT* ids = reinterpret_cast<const UINT*>(mgr + game::kRenderTargetIds); const UINT s = ids[game::RT_MAIN];
            if (s < 101 && rd->renderTargets[s].srView) { ContextState11 saved(g.context11.Get());
                DlssHdrPass(g.context11.Get(), g_hdr.loadPs.Get(), rd->renderTargets[s].srView, g_hdr.deepRtv[0].Get(), nullptr, g_hdr.deepW, g_hdr.deepH, 1, 1, g_hdr.deepW, g_hdr.deepH, g_hdr.deepW, g_hdr.deepH); }
            DlssHdrOpen(rd, ids); if (g_hdr.held++ < 3) Log("DLSS before post-processing: a held picture (no world drawn) goes through the effects at the output size"); }
        memcpy(g_hdr.savedRatio, f, sizeof g_hdr.savedRatio); g_hdr.savedFlag = mgr[dynVp];
        if (offsets) { g_hdr.savedOffsets[0] = offsets[0]; g_hdr.savedOffsets[1] = offsets[1]; }
        g_hdr.saved = true; g_hdr.inside = true;
        f[0] = f[1] = f[2] = f[3] = 1.0f; mgr[dynVp] = 0;
        static const bool keepJitter = EnvIs("F4RHI_DLSS_HDR_KEEPJITTER", "1");
        if (offsets && !keepJitter) offsets[0] = offsets[1] = 0;   // what is drawn from here on is not anti-aliased over time
        return 1;
    }
    if (stage == 2) {
        if (!g_hdr.saved) { if (MenuScaleEnd(rendererData, mgr) || PostScaleRestore(mgr)) return 1; MenuScaleOutput(rendererData, mgr); return 0; }   // F4RHI_POSTSCALE (dlss/menu_scale.inl): the effects after DLSS were drawn at ratio 1
        if (g_hdr.open) { DlssHdrClose();   // target 1 as the effects left it, for who reads it later (the pause menu blurs it)
            const game::RendererData* rd = static_cast<const game::RendererData*>(rendererData); const UINT s = reinterpret_cast<const UINT*>(mgr + game::kRenderTargetIds)[game::RT_MAIN];
            if (rd && s < 101 && rd->renderTargets[s].rtView) { ContextState11 saved(g.context11.Get());
                DlssHdrPass(g.context11.Get(), g_hdr.loadPs.Get(), g_hdr.deepSrv[0].Get(), rd->renderTargets[s].rtView, nullptr, g_hdr.deepW, g_hdr.deepH, 1, 1, g_hdr.deepW, g_hdr.deepH, g_hdr.deepW, g_hdr.deepH); } }
        memcpy(f, g_hdr.savedRatio, sizeof g_hdr.savedRatio); mgr[dynVp] = g_hdr.savedFlag;
        if (offsets) { offsets[0] = g_hdr.savedOffsets[0]; offsets[1] = g_hdr.savedOffsets[1]; }
        g_hdr.saved = false; g_hdr.inside = false;
        return 1;
    }
    return 0;
}

// In F4RHI_DlssGame: the anti-aliasing slot on a frame whose colour was upscaled before post-processing. The game's own
// pass has drawn (its state changes are what the next passes expect); its output is replaced by the pass's source as it is.
static bool DlssHdrInside() { return g_hdr.inside; }
static int DlssHdrPassThrough(const game::RendererData* rd, UINT s, UINT d, unsigned destId)
{
    ID3D11ShaderResourceView* srv = rd->renderTargets[s].srView;
    ID3D11RenderTargetView* rtv = rd->renderTargets[d].rtView ? rd->renderTargets[d].rtView : destId == 0 ? rd->renderWindow[0].swapChainRenderTarget.rtView : nullptr;
    if (!srv || !rtv || !DlssHdrReady(g.device11.Get())) return 0;
    ComPtr<ID3D11Resource> r; rtv->GetResource(&r); ComPtr<ID3D11Texture2D> t; if (!r || FAILED(r.As(&t))) return 0;
    D3D11_TEXTURE2D_DESC od; t->GetDesc(&od);
    const bool eight = od.Format == DXGI_FORMAT_R8G8B8A8_UNORM || od.Format == DXGI_FORMAT_B8G8R8A8_UNORM || od.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || od.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    static bool on = true; static UINT64 readAt = 0; if (!readAt || g_presentIndex - readAt >= 30) { readAt = g_presentIndex; on = !EnvIs("F4RHI_DITHER", "0"); }   // F4RHI_DITHER, as for Ray Reconstruction's own output
    static unsigned phase = 0; phase = (phase + 159) & 255; const bool noise = eight && on;
    ContextState11 saved(g.context11.Get());
    DlssHdrPass(g.context11.Get(), noise ? g_hdr.noisePs.Get() : g_hdr.loadPs.Get(), srv, rtv, nullptr, od.Width, od.Height, noise ? 1.0f / 255 : 1, noise ? phase / 256.0f : 1, od.Width, od.Height, od.Width, od.Height);
    return 1;
}
