// Test-only shaders for rt_test.cpp: they stand in for the game. `gbuffer` draws what the game's G-buffer pass would
// hand the ray tracing passes, in the game's own conventions (depth not reversed in depthMin..1, normals in view space
// in the two-channel encoding of target 27, motion vectors as previous UV minus current UV); `composite` puts the
// results together the way the game's composite does (surface colour times light), with glass drawn over it.
#include "../rt_common.hlsli"

// u_0 depth, u_1 normal, u_2 motion. p_a, p_b: near and far plane distances (floats). The projection's jitter is in
// g_clipToWorld (rt_common.hlsli: a point whose unjittered position is p is drawn at p + g_jitter), so the ray through
// a pixel centre is the jittered projection's; the motion vectors are without it, as the game's are.
[numthreads(8, 8, 1)]
void gbuffer(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float zn = asfloat(p_a), zf = asfloat(p_b);
    float3 d = ViewDir(px + 0.5), forward = normalize(Unproject(float2(0, 0), 1) - g_cameraPos);
    RtHit h;
    if (!Closest(g_cameraPos, d, zn, 1e6, h)) { u_0[px] = 1; u_1[px] = 0.5; u_2[px] = 0; return; }
    float3 at = g_cameraPos + d * h.t;
    float z = dot(at - g_cameraPos, forward);
    float ndcZ = zf / (zf - zn) - zf * zn / (zf - zn) / z;
    u_0[px] = g_depthMin + ndcZ * (1 - g_depthMin);
    float3 nw = h.normal;
    if (g_pad1 > 0) {   // a stand-in for a normal map (rt_test_scale.inl): the normal tilted by a hash of the 1.5-unit cell the point lies in, so that it changes from pixel to pixel and, with a jittered projection, from frame to frame at one pixel
        int3 cell = int3(floor(at / 1.5)); uint hsh = uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(cell.z) * 83492791u; hsh ^= hsh >> 15; hsh *= 2246822519u; hsh ^= hsh >> 13;
        float3 r = float3(hsh & 1023, (hsh >> 10) & 1023, (hsh >> 20) & 1023) / 511.5 - 1;
        nw = normalize(nw + g_pad1 * (r - nw * dot(r, nw)));
    }
    float3 nv = mul(nw, (float3x3)g_viewToWorld);   // scene to view: the transpose
    u_1[px] = float4(nv.xy / sqrt(8 * (1 - nv.z)) + 0.5, 0, 0);
    if (h.inst == 5) at -= float3(g_ambX.w, g_ambY.w, g_ambZ.w);   // the test's one moving object (the bar): where this point of it was last frame
    float4 c = mul(g_worldToPrevClip, float4(at, 1));
    if (g_pad1 < 0 && px.y > g_size.y * 0.75) { u_0[px] = 0.5 * g_depthMin; u_1[px] = 0.5; u_2[px] = 0; return; }   // a stand-in for the arms and the weapon in first person (rt_test_moving.inl): nearer than the world's depths, and moving with the camera
    u_2[px] = float4(float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) - (px + 0.5 - g_jitter) * g_invSize, 0, 0);   // previous minus present position, neither with the jitter (the pixel centre is where the point was drawn: its unjittered position is that minus the jitter)
}

// t_a shadow result, t_b indirect result (both full resolution); u_0 the picture, linear; u_1 the stand-in for the game's
// diffuse light target (next frame's Frame::lit).
// p_a: 0 everything, 1 direct light only, 2 indirect light only, 3 the game's way (its ambient in place of the traced indirect light)
[numthreads(8, 8, 1)]
void composite(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 d = ViewDir(px + 0.5); RtHit h; float3 c;
    bool hit = Closest(g_cameraPos, d, 1, 1e6, h); float3 lit = 0;
    if (!hit) c = Sky(d);
    else {
        float3 n = DecodeNormal(t_normal.Load(int3(px, 0)));
        float3 direct = g_sunColor * saturate(dot(n, g_toSun)) * t_a.Load(int3(px, 0)).rgb;
        float3 at = g_cameraPos + d * h.t;
        direct += LocalLights(at, n, at + n * g_rayBias, 0, 0, true);   // the game draws every local light on the surfaces it shows
        float3 indirect = p_a == 3 ? Sky(n) : t_b.Load(int3(px, 0)).rgb;
        lit = direct + indirect;
        c = h.emissive + h.albedo * ((p_a == 2 ? 0 : direct) + (p_a == 1 ? 0 : indirect));
    }
    c *= Visibility(g_cameraPos, d, 1, hit ? h.t - 0.5 : 1e6);   // glass between the eye and the surface
    u_0[px] = float4(p_b ? c * asfloat(p_b) : c, 1);   // (p_b: rr_test.cpp's gLight)
    u_1[px] = float4(lit / 3, 1);   // what the game's diffuse light target (33) holds at the end of a frame: the light arriving, over 3
}

// ---- sun shafts (rt_godrays.hlsli; what rhi\shaders\godrays.hlsl and f4rhi's apply shader do in the game) ----------
#define GODRAY_LIT(p, s) dot(Visibility(p, s, 0.0, 1e5), 1.0 / 3)
static bool s_godPacked = false;   // the trace's output is packed (F4RHI_GODRAYS_PACK in the game): the traced pixel of 2i, 2j is at i, j
static int s_godShift = 1;   // 2: every fourth pixel of every fourth row is traced (F4RHI_GODRAYS_STRIDE=4; packed only)
#define GODRAY_SHIFT s_godShift
#define GODRAY_TRACED(q) t_a.Load(int3(s_godPacked ? (q) >> s_godShift : (q), 0)).r
#define GODRAY_DEPTH(q) t_depth.Load(int3(q, 0))
#include "../rt_godrays.hlsli"
// The trace. u_0: the lit share of the view ray (r), its length (g). p_a: steps, bit 16: reference (every pixel, the
// middle offset), bit 17: packed (thread i, j traces the pixel 2i, 2j and writes it at i, j; what lies beyond the
// traced pixels is written 0 when the dispatch covers it); p_b: the longest ray (float).
[numthreads(8, 8, 1)]
void godrays(uint3 id : SV_DispatchThreadID)
{
    bool reference = (p_a & 0x10000) != 0, packed = (p_a & 0x20000) != 0;
    uint2 to = id.xy, px = packed ? id.xy << ((p_a & 0x40000) ? 2 : 1) : id.xy;   // bit 18: stride 4
    if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) { if (packed && to.x < (uint)g_size.x && to.y < (uint)g_size.y) u_0[to] = 0; return; }
    if (!packed && !reference && ((px.x | px.y) & 1)) { u_0[px] = 0; return; }
    float3 at; float len = asfloat(p_b);
    if (SurfaceAt(px, at)) len = min(len, length(at - g_cameraPos));
    float lit = GodRayMarch(g_cameraPos, ViewDir(px + 0.5), len, g_toSun, p_a & 0xffff, reference ? 0.5 : GodRayOffset(packed ? to : px >> 1), 0);
    u_0[to] = float4(lit, len, 0, 1);
}
// The apply pass. t_a: the trace's output. u_0: the scattered light (rgb) and the filtered lit share (a).
// p_a: bit 0 the reference (no filter), bit 1 the trace is packed; p_b: the longest ray (float). The medium: the game's defaults, 0.01428 m a unit.
[numthreads(8, 8, 1)]
void godrays_apply(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    s_godPacked = (p_a & 2) != 0; s_godShift = (p_a & 4) ? 2 : 1;
    float3 at; float len = asfloat(p_b);
    if (SurfaceAt(px, at)) len = min(len, length(at - g_cameraPos));
    float lit = (p_a & 1) ? t_a.Load(int3(px, 0)).r : GodRayFilter(int2(px));
    float3 c = GodRayScatter(g_sunColor, float3(0.60, 1.52, 3.31) * 1e-4, 2e-4, 1e-4, 0.75, 0, dot(ViewDir(px + 0.5), g_toSun), lit, len * 0.01428);
    u_0[px] = float4(c, lit);
}
