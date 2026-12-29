// Test-only shaders for rr_test.cpp (DLSS Ray Reconstruction against the own denoiser plus DLSS Super Resolution).
// They stand in for the game: a jittered G-buffer in the game's conventions, including the two targets the guide pass
// reads (albedo as target 26, material as target 30), and what the comparison needs (tone mapping, a reference sum).
// The composite is rt_test.hlsl's. Run through rtp::Passes::Custom: t_a..t_d are srv[2..5], u_0..u_2 the outputs.
#include "../rt_common.hlsli"

// The sample's offset from the pixel centre, in pixels. The test's clipToWorld already contains it (ViewDir(px + 0.5)
// is the jittered ray); the motion vectors must not, so the unjittered position is rebuilt from it. Carried in the
// unused fourth column of g_viewToWorld (every shader reads that matrix as 3 x 3).
float2 Jitter() { return float2(g_viewToWorld[0][3], g_viewToWorld[1][3]); }

// u_0 depth, u_1 normal, u_2 motion. p_a, p_b: near and far plane distances (floats).
// Motion as the game writes it: previous UV minus current UV of the surface point the pixel shows, neither with jitter.
[numthreads(8, 8, 1)]
void gbuffer(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float zn = asfloat(p_a), zf = asfloat(p_b);
    float3 d = ViewDir(px + 0.5), forward = normalize(Unproject(-float2(Jitter().x, -Jitter().y) * 2 * g_invSize, 1) - g_cameraPos);   // (the ray through the screen's unjittered middle)
    RtHit h;
    if (!Closest(g_cameraPos, d, zn, 1e6, h)) { u_0[px] = 1; u_1[px] = 0.5; u_2[px] = 0; return; }
    float3 at = g_cameraPos + d * h.t;
    float z = dot(at - g_cameraPos, forward);
    float ndcZ = zf / (zf - zn) - zf * zn / (zf - zn) / z;
    u_0[px] = g_depthMin + ndcZ * (1 - g_depthMin);
    float3 nv = mul(h.normal, (float3x3)g_viewToWorld);
    u_1[px] = float4(nv.xy / sqrt(8 * (1 - nv.z)) + 0.5, 0, 0);
    if (h.inst == 5) at -= float3(g_ambX.w, g_ambY.w, g_ambZ.w);   // the moving bar: where this point of it was last frame
    float4 c = mul(g_worldToPrevClip, float4(at, 1));
    u_2[px] = float4(float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) - (px + 0.5 + Jitter()) * g_invSize, 0, 0);
}

// u_0 albedo as the game's target 26 holds it (gamma-encoded, in an 8-bit UNORM texture), u_1 material as target 30
// (x gloss, y specular strength, w material id / 255). The scene is diffuse: strength 0, so the specular albedo guide is 0.
[numthreads(8, 8, 1)]
void gbuffer_material(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    RtHit h;
    if (!Closest(g_cameraPos, ViewDir(px + 0.5), asfloat(p_a), 1e6, h)) { u_0[px] = 0; u_1[px] = 0; return; }
    u_0[px] = float4(pow(saturate(h.albedo), 1 / 2.2), 0);
    u_1[px] = float4(0.2, 0, 0, 1);
    if (p_b && h.normal.z > 0.9) u_1[px] = float4(0.8, 1, 0, 1);   // -spec: the surfaces that get the stand-in reflection are glossy to the guide pass
}

// -spec (rr_test_spec.inl): a stand-in for a reflection term on upward-facing surfaces, added to the composed colour
// (u_0, read and written) before the upscaler sees it. Its settled value is a soft pattern fixed in the world; p_b says
// how it is handed over: 1 settled (what a pass that filters its own rays hands over); otherwise times a random factor
// of mean 1 (uniform 0..2, new every frame) that is shared by: 3 one pixel, 4 a 2 x 2 block, 2 a 4 x 4 block,
// 5 a 4 x 4 grid with the factor interpolated between grid points (an upsampled one-ray-for-16-pixels trace).
float SpecRand(uint2 cell) { uint s = Pcg(cell.x + 7919u * Pcg(cell.y + 104729u * Pcg(g_frame))); return 2.0 * (s >> 8) / 16777216.0; }
[numthreads(8, 8, 1)]
void spec_add(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    RtHit h; float3 d = ViewDir(px + 0.5);
    if (!Closest(g_cameraPos, d, asfloat(p_a), 1e6, h) || h.normal.z < 0.9) return;
    float3 at = g_cameraPos + d * h.t;
    float3 s = float3(0.9, 0.8, 0.6) * (0.25 + 0.2 * sin(at.x / 45) * sin(at.y / 60));
    float k = 1;
    if (p_b == 3) k = SpecRand(px); else if (p_b == 4) k = SpecRand(px / 2); else if (p_b == 2) k = SpecRand(px / 4);
    else if (p_b == 5) { float2 q = (float2(px) + 0.5) / 4 - 0.5; int2 b = int2(floor(q)); float2 f = q - b;
        k = lerp(lerp(SpecRand(uint2(b + 64)), SpecRand(uint2(b + int2(65, 64))), f.x), lerp(SpecRand(uint2(b + int2(64, 65))), SpecRand(uint2(b + 65)), f.x), f.y); }
    float4 c = u_0[px]; u_0[px] = float4(c.rgb + s * k, c.a);
}

// The display transform the comparison is made in, and what the "after tone mapping" variant feeds the upscaler:
// t_a linear colour -> u_0 = (c / (1 + c))^(1 / 2.2).
[numthreads(8, 8, 1)]
void tonemap(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 c = max(t_a.Load(int3(px, 0)).rgb, 0) * (p_b ? 1 / asfloat(p_b) : 1);   // (p_b: rr_test.cpp's gLight)
    u_0[px] = float4(pow(c / (1 + c), 1 / 2.2), 1);
}

// The reference: u_0 (32-bit floats) gathers t_a frame after frame (p_a = 0 starts it); resolve divides by the count.
[numthreads(8, 8, 1)]
void accumulate(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float4 sum = p_a ? u_0[px] : 0;
    u_0[px] = sum + float4(max(t_a.Load(int3(px, 0)).rgb, 0), 1);
}
[numthreads(8, 8, 1)]
void resolve(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float4 s = t_a.Load(int3(px, 0));
    u_0[px] = float4(s.rgb / max(s.a, 1), 1);
}
