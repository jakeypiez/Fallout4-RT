// Test-only shader for hdr_test.cpp: a stand-in for the game's HDR image-space effect (bloom, then the tone map).
// Run through rtp::Passes::Custom like rr_test.hlsl's: t_a is the input, u_0 the output, g_size the picture's size.
#include "rt_common.hlsli"   // of the tree build_hdr.ps1 takes rr_test from (-I <RrTree>\rhi\rt)

// t_a linear colour -> u_0 display colour. Bloom: what exceeds 1 in a 9 x 9 grid of taps whose spacing is a fixed
// fraction of the picture's height (4 pixels at 1440, 6 at 2160), tent weighted, 35 % of it added before the tone map
// rr_test uses ((c / (1 + c))^(1 / 2.2)). The same shader runs at render size (the game's order today: its input is the
// jittered, aliased and, with raw ray-traced terms, noisy render-size colour) and at output size (after the upscaler).
[numthreads(8, 8, 1)]
void post(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    const float light = p_b ? 1 / asfloat(p_b) : 1;   // (rr_test.cpp's gLight: the scene's light was scaled, this is the exposure that takes it back)
    float3 c = max(t_a.Load(int3(px, 0)).rgb, 0) * light;
    const float step = g_size.y / 360.0; float3 sum = 0; float weight = 0;
    for (int y = -4; y <= 4; ++y) for (int x = -4; x <= 4; ++x) {
        int2 at = clamp(int2(px) + int2(round(float2(x, y) * step)), int2(0, 0), int2(g_size.xy) - 1);
        float w = (5 - abs(x)) * (5 - abs(y));
        sum += max(t_a.Load(int3(at, 0)).rgb * light - 1, 0) * w; weight += w; }
    c += 0.35 * sum / weight;
    u_0[px] = float4(pow(c / (1 + c), 1 / 2.2), 1);
}
