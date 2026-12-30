// The pictures lamps throw (the game's projected textures; included by f4rhi.cpp before the lamps' pass). 115 kinds of light in the game have one, placed
// some 3,300 times: ceiling fans, fire barrels, klaxons, caged bulbs, water ripples. The pass used to decline them all, so the game drew them itself, without a
// shadow: a ceiling fan's light went out through the roof and the walls (docs/port/rt_lights.md). Here each picture is copied once, with smaller copies for far
// away, into a texture both sides can read; the shader (rt_lights.hlsl Gobo) looks it up as the game's does.
//   F4RHI_LAMPGOBO   1 (default): taken by the pass, shadowed, with the picture; 0: left to the game as before (live)
//   F4RHI_LAMPGOBO_SKIP  32: how far short of such a lamp its shadow rays stop, in units (half the way at most). The picture IS the shadow of what the
//                    lamp sits in - a torn shade, a cage, a barrel's grating, up to 28 units away - so those must not shadow it again (live)
struct GoboSlot { void* gtex = nullptr; ID3D11ShaderResourceView* from = nullptr; ComPtr<ID3D11Texture2D> t11; ComPtr<ID3D12Resource> t12; UINT width = 0, height = 0, mips = 0; UINT64 seen = 0; bool draw = false; };
enum { kGobos = 30, kGoboFirst = 2, kGoboLights = 256 };   // pictures at once (g_matTex 2..31, after the atlas and the colour table); lights a frame
static struct { GoboSlot slot[kGobos]; bool failed = false; ComPtr<ID3D11PixelShader> ps; ComPtr<ID3D11SamplerState> sampler; int on = 1; unsigned char skip = 8; UINT64 onAt = 0; long copies = 0; } gb;
static bool GoboOn() { if (!gb.onAt || g_presentIndex - gb.onAt >= 30) { gb.onAt = g_presentIndex + !g_presentIndex; gb.on = EnvIs("F4RHI_LAMPGOBO", "0") ? 0 : 1; char e[16]; const float s = GetEnvironmentVariableA("F4RHI_LAMPGOBO_SKIP", e, sizeof e) ? (float)atof(e) : 32; gb.skip = (unsigned char)(s >= 0 && s <= 252 ? s / 4 : 8); } return gb.on && !gb.failed; }
// A light's picture (BSLight +0x158, a NiTexture; its renderer texture +0x38) and its rotation (NiLight +0x70: three rows of four floats, row 0 its axis).
static bool GoboRead(const void* light, void** gtex, float* rows)
{
    __try {
        const char* b = static_cast<const char*>(light); const char* tex = *(const char* const*)(b + 0x158); const char* ni = *(const char* const*)(b + 0xb8); if (!tex || !ni) return false;
        *gtex = *(void* const*)(tex + 0x38); if (!*gtex) return false;
        for (int r = 0; r < 3; ++r) { const float* a = (const float*)(ni + 0x70 + 0x10 * r); const float len = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); if (!(len > 0.5f && len < 2)) return false; for (int k = 0; k < 3; ++k) rows[r * 3 + k] = a[k] / len; }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Which g_matTex holds a texture's picture; asks for it to be copied when it is new or the game has another version of it loaded. -1: it cannot be had (the light stays the game's).
static int GoboFor(void* gtex, UINT* width)
{
    int at = -1, old = -1; for (int i = 0; i < kGobos; ++i) { if (gb.slot[i].gtex == gtex) { at = i; break; } if (gb.slot[i].seen + 16 < g_presentIndex + !gb.slot[i].gtex * 32 && (old < 0 || gb.slot[i].seen < gb.slot[old].seen)) old = i; }
    ComPtr<ID3D11ShaderResourceView> srv; srv.Attach(FindSrv(gtex)); if (!srv) return -1;
    if (at < 0) {
        if (old < 0) return -1;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd = {}; srv->GetDesc(&vd); if (vd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return -1;
        ComPtr<ID3D11Resource> r; srv->GetResource(&r); ComPtr<ID3D11Texture2D> tx; if (FAILED(r.As(&tx))) return -1; D3D11_TEXTURE2D_DESC td = {}; tx->GetDesc(&td);
        GoboSlot n; n.gtex = gtex; n.width = (std::min)(td.Width, 1024u); n.height = (std::min)(td.Height, 1024u); if (n.width < 4 || n.height < 4) return -1;
        for (n.mips = 1; n.mips < 6 && (n.width >> n.mips) >= 8 && (n.height >> n.mips) >= 8;) ++n.mips;
        D3D11_TEXTURE2D_DESC s = {}; s.Width = n.width; s.Height = n.height; s.MipLevels = n.mips; s.ArraySize = 1; s.SampleDesc.Count = 1; s.Usage = D3D11_USAGE_DEFAULT; s.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        s.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE; s.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        const HRESULT hr = ShareAs(s, n.t11, n.t12); if (FAILED(hr)) { Log("lamps: a projected texture %ux%u could not be shared (0x%08lx): such lights stay with the game", n.width, n.height, hr); gb.failed = true; return -1; }
        gb.slot[at = old] = n; rn.passes.SetMaterialTexture(kGoboFirst + at, n.t12.Get(), DXGI_FORMAT_R8G8B8A8_UNORM);
    }
    GoboSlot& s = gb.slot[at]; s.seen = g_presentIndex; if (s.from != srv.Get()) { s.from = srv.Get(); s.draw = true; }   // (compared, never used: the view is asked for again when it is copied)
    *width = s.width; return kGoboFirst + at;
}
// The copies asked for, before the pass's list is submitted. The lamp pass alone calls it, in the frame that asked.
static bool GoboService()
{
    if (g_goboBind) { g_goboBind = false; for (int i = 0; i < kGobos; ++i) if (gb.slot[i].t12) rn.passes.SetMaterialTexture(kGoboFirst + i, gb.slot[i].t12.Get(), DXGI_FORMAT_R8G8B8A8_UNORM); }
    bool any = false; for (const GoboSlot& s : gb.slot) any |= s.draw; if (!any) return true;
    if (!gb.ps) {
        static const char kCopy[] = "Texture2D<float4> t : register(t0); SamplerState s : register(s0); cbuffer c : register(b0) { float4 k; };\nfloat4 ps(float4 pos : SV_Position) : SV_Target { return t.Sample(s, pos.xy * k.xy); }\n";   // (the smaller copies: the sampler takes the source's own smaller versions)
        ComPtr<ID3DBlob> ps, err; HRESULT hr = D3DCompile(kCopy, sizeof kCopy - 1, "gobo", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, &err); if (SUCCEEDED(hr)) hr = g.device11->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &gb.ps);
        D3D11_SAMPLER_DESC sd = {}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        if (SUCCEEDED(hr)) hr = g.device11->CreateSamplerState(&sd, &gb.sampler); if (FAILED(hr)) { Log("lamps: the copy of projected textures could not be set up (0x%08lx)", hr); gb.failed = true; return false; }
    }
    ID3D11DeviceContext* c = dv.deferred.Get(); ID3D11SamplerState* sm = gb.sampler.Get(); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); c->VSSetShader(dv.vs11.Get(), nullptr, 0); c->PSSetShader(gb.ps.Get(), nullptr, 0); c->PSSetSamplers(0, 1, &sm);
    for (GoboSlot& s : gb.slot) if (s.draw) {
        ComPtr<ID3D11ShaderResourceView> srv; srv.Attach(FindSrv(s.gtex)); s.draw = false; if (!srv) { s.from = nullptr; continue; }
        for (UINT m = 0; m < s.mips; ++m) {
            const float w = (float)(s.width >> m), h = (float)(s.height >> m), k[4] = { 1 / w, 1 / h, 0, 0 }; ComPtr<ID3D11Buffer> cb; D3D11_BUFFER_DESC bd = { 16, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 }; const D3D11_SUBRESOURCE_DATA sd = { k, 0, 0 };
            ComPtr<ID3D11RenderTargetView> rtv; D3D11_RENDER_TARGET_VIEW_DESC rd = {}; rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; rd.Texture2D.MipSlice = m;
            if (FAILED(g.device11->CreateBuffer(&bd, &sd, &cb)) || FAILED(g.device11->CreateRenderTargetView(s.t11.Get(), &rd, &rtv))) continue;
            const D3D11_VIEWPORT v = { 0, 0, w, h, 0, 1 }; c->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr); c->RSSetViewports(1, &v); c->PSSetConstantBuffers(0, 1, cb.GetAddressOf()); c->PSSetShaderResources(0, 1, srv.GetAddressOf()); c->Draw(3, 0);
        }
        if (++gb.copies <= 40) Log("lamps: projected texture %ux%u copied (%u sizes), number %d", s.width, s.height, s.mips, (int)(&s - gb.slot));
    }
    ComPtr<ID3D11CommandList> cl; if (FAILED(c->FinishCommandList(FALSE, &cl))) return false; g.context11->ExecuteCommandList(cl.Get(), TRUE); return true;
}
