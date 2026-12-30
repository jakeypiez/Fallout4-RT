// The denoiser for both the sun shadows and the indirect light (check R6): accumulation over frames along the game's
// motion vectors, then an edge-stopping atrous filter steered by each pixel's variance (the SVGF scheme, cut down:
// the history keeps the unfiltered accumulation, so filter blur never feeds back into it).
// Works at full resolution (shadows) or half (indirect): p_a is the ratio between the game's pixels and this pass's.
//
// temporal: t_a this frame's noisy signal, t_b last frame's accumulation (rgb, a = frames accumulated), t_c last
//   frame's moments (mean and mean square of luma), t_geo / t_geoPrev this and last frame's geometry at this pass's
//   resolution, t_motion the game's motion vectors (full resolution).
//   u_0 new accumulation, u_1 new moments, u_2 the atrous filter's first input (rgb, a = variance of the accumulated value).
//   p_b most frames to accumulate; p_c (float) how many standard deviations of this frame's 5x5 neighbourhood the
//   history may differ from its mean before it is clamped (0: no clamp) - this is what stops ghosting when the light
//   changes without the surface moving (a character's shadow leaving a wall). With p_d bit 1 (indirect light) p_c
//   counts standard errors of the neighbourhood's mean instead, against the history's own mean there (see below).
//   With p_d bit 4 (16) the signal is t_a's alpha (the local lights' specular share, rt_lights.hlsl). (Bit 2 is the à-trous step's "skip flat"; bit 3 is read by Passes::Dispatch alone.)
// atrous: t_a input (rgb, a = variance), u_0 output likewise. p_b step in pixels (1, 2, 4, ...), p_c (float) how many
//   standard deviations of luma difference a neighbour may have. p_d bit 5 (32): any difference (the surface alone
//   decides). For a signal that is 0 at nearly every pixel (rt_gi.hlsl, rare light): where no sample fell the variance
//   is 0 too, so the luma weight would keep out just the light that has to be spread there. The fourth channel is then
//   the number of frames accumulated in place of the variance (temporal writes it so under the same bit), and a
//   neighbour counts by it: ground uncovered a frame ago takes its light from what has been seen for long, instead of
//   showing its first few samples as bright patches.
#include "rt_common.hlsli"

uint2 PassSize() { return (uint2(g_size) + p_a - 1) / p_a; }
// scene-space position of this pass's pixel q, given its distance from the camera
float3 PosAt(int2 q, float dist) { return g_cameraPos + ViewDir(float2(q * p_a) + 0.5) * dist; }
float3 Signal(int2 q) { float4 v = t_a.Load(int3(q, 0)); return (p_d & 16) ? v.aaa : v.rgb; }

// The 5 x 5 pixels around each of a thread group's 8 x 8: 12 x 12 of them, read once for the whole group (2.25 x 2 reads
// a pixel; every pixel reading its own 25 x 2 was most of what the temporal step cost). rgb the signal, a = 1; all 0
// outside the picture and where there is no surface.
#define NEAR_SIDE 12u
groupshared float4 gs_near[NEAR_SIDE * NEAR_SIDE];
void ReadNear(uint2 group, uint thread)
{
    const int2 corner = int2(group * 8) - 2, size = PassSize();
    for (uint k = thread; k < NEAR_SIDE * NEAR_SIDE; k += 64) {
        const int2 q = corner + int2(k % NEAR_SIDE, k / NEAR_SIDE); float4 v = 0;
        if (all(q >= 0) && all(q < size) && t_geo.Load(int3(q, 0)).w > 0) v = float4(Signal(q), 1);
        gs_near[k] = v;
    }
}

[numthreads(8, 8, 1)]
void temporal(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 inGroup : SV_GroupThreadID, uint thread : SV_GroupIndex)
{
    // Rare light without a clamp (p_d bit 5, p_c 0) uses neither the neighbourhood's mean nor its spread.
    const bool near = !((p_d & 32) && asfloat(p_c) <= 0);
    if (near) { ReadNear(group.xy, thread); GroupMemoryBarrierWithGroupSync(); }
    int2 px = id.xy; int2 size = PassSize(); if (px.x >= size.x || px.y >= size.y) return;
    float4 geo = t_geo.Load(int3(px, 0)); float3 raw = Signal(px);
    if (geo.w <= 0) { u_0[px] = float4(raw, 0); u_1[px] = 0; u_2[px] = float4(raw, 0); return; }

    // this frame's neighbourhood: mean and spread, of the colour (for the clamp) and of the luma (variance while the history is short)
    float3 m1 = 0, m2 = 0; float n = 0;
    if (near) for (uint y = 0; y < 5; ++y) for (uint x = 0; x < 5; ++x) { const float4 c = gs_near[(inGroup.y + y) * NEAR_SIDE + inGroup.x + x]; m1 += c.rgb; m2 += c.rgb * c.rgb; n += c.a; }
    n = max(n, 1); m1 /= n; m2 /= n; float3 sd = sqrt(max(0, m2 - m1 * m1));   // (n: the pixel itself at least)

    // where this surface was last frame
    // The motion vector is the surface point's previous position minus its present one, both without the projection's
    // jitter. The history is fetched at pixel + motion: with nothing moving that is the same pixel, so a still picture
    // accumulates pixel by pixel and is never resampled (the jitter's sub-pixel wobble averages out in the history).
    // RT_FLAG_JITTER_EXACT fetches where the point was actually drawn last frame instead (one bilinear fetch more a
    // frame for a still picture: softer). Where the point truly was, jitter taken out, is what the moving-surface
    // test below needs.
    int2 fpx = px * p_a;
    float2 prevUv = (fpx + 0.5) * g_invSize + t_motion.Load(int3(fpx, 0));
    float2 prevUvTrue = prevUv - g_jitter * g_invSize;
    float2 pp = (prevUv * g_size - 0.5) / p_a;
    if (g_flags & RT_FLAG_JITTER_EXACT) pp += (g_prevJitter - g_jitter) / p_a;
    int2 ip = int2(floor(pp)); float2 f = pp - ip;
    float3 view = ViewDir(fpx + 0.5), pos = g_cameraPos + view * geo.w;
    // The arms and the weapon in first person go where the camera goes: what one of their pixels shows was as far from last
    // frame's camera as it is from this one's. Measured from where the camera was, as the world is below, they failed the
    // distance test at every step of the player and began again from one ray a pixel: white dots on the weapon while walking.
    const bool held = t_depth.Load(int3(fpx, 0)) <= g_depthMin;
    float expect = held ? geo.w : length(pos - g_prevCameraPos);
    float tol = expect * (0.01 + 2.0 * p_a * g_invSize.y / max(abs(dot(geo.xyz, view)), 0.02));   // looser on surfaces seen edge-on, whose depth changes fast across a pixel
    // A surface that moves by itself (a character, a door): where a still surface at this point would have been last
    // frame differs from where the game's motion vector says this one was. The distance test above assumes it stood
    // still, and would throw its history away every frame it moves toward or away from the camera faster than the
    // tolerance; for such pixels the test only asks for last frame's surface there to be at a like distance (10 %),
    // which still rejects the background a moving thing uncovers.
    if (held) tol = max(tol, 0.1 * expect);
    else if (!(g_flags & RT_FLAG_STATIC_HISTORY)) {
        float4 sc = mul(g_worldToPrevClip, float4(pos, 1));
        if (sc.w > 0) { float2 still = float2(sc.x / sc.w * 0.5 + 0.5, 0.5 - sc.y / sc.w * 0.5);
                        if (length((prevUvTrue - still) * g_size) > 0.75) tol = max(tol, 0.1 * expect); }
    }
    float4 hist = 0; float2 mom = 0; float w = 0;
    for (int j = 0; j < 4 && !(p_d & 1); ++j) {   // p_d bit 0: there is no last frame (first frame, or after a cut)
        int2 o = int2(j & 1, j >> 1), q = ip + o; if (any(q < 0) || any(q >= size)) continue;
        float4 gp = t_geoPrev.Load(int3(q, 0));
        if (gp.w <= 0 || abs(gp.w - expect) > tol || dot(gp.xyz, geo.xyz) < 0.85) continue;
        float wj = (o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y);
        hist += t_b.Load(int3(q, 0)) * wj; mom += t_c.Load(int3(q, 0)).xy * wj; w += wj;
    }
    // No tap passed: with a jittered projection the pixel on a silhouette (and every pixel of foliage) shows one surface
    // this frame and another the next, so the surface seen now was drawn a pixel away last frame, not here. Its history
    // is looked for in the 3x3 pixels around the reprojected position before it is given up; without this such pixels
    // start again from one sample every time the jitter flips them and never settle.
    bool rescued = false;
    if (w <= 0.01 && !(p_d & 1) && !(g_flags & RT_FLAG_NO_RESCUE)) {
        rescued = true;
        hist = 0; mom = 0; w = 0; int2 c0 = int2(floor(pp + 0.5));
        for (int ry = -1; ry <= 1; ++ry) for (int rx = -1; rx <= 1; ++rx) {
            int2 q = c0 + int2(rx, ry); if (any(q < 0) || any(q >= size)) continue;
            float4 gp = t_geoPrev.Load(int3(q, 0));
            if (gp.w <= 0 || abs(gp.w - expect) > tol || dot(gp.xyz, geo.xyz) < 0.85) continue;
            float2 dq = float2(q) - pp; float wj = 1 / (0.25 + dot(dq, dq));
            hist += t_b.Load(int3(q, 0)) * wj; mom += t_c.Load(int3(q, 0)).xy * wj; w += wj;
        }
    }
    float len = 0; float lum = Luma(raw);
    float3 color = raw; float2 moments = float2(lum, lum * lum);
    if (w > 0.01) {
        hist /= w; mom /= w; len = hist.a;
        // (history found a pixel away while the picture moves is a neighbour's, uncovered ground more often than not: it counts for a few frames, enough to start from, not for a settled one)
        if (rescued && length((prevUv - (fpx + 0.5) * g_invSize) * g_size) > 0.25) len = min(len, 6);
        float k = asfloat(p_c);
        if (k > 0 && (p_d & 2)) {
            // p_d bit 1 (indirect light): one ray a pixel is far too noisy for the clamp below (the spread of single
            // samples is several times the signal), so a lamp switched off would linger for the whole history. Compared
            // instead: the mean of this frame's 5x5 samples against the mean of the HISTORY over the same 5x5 (detail
            // inside the block cancels). Where they differ by more than k standard errors of the first, the light has
            // changed: the history is moved by the excess and counts for less.
            float3 hm = 0; float hn = 0; int2 c0 = int2(floor(pp + 0.5));
            for (int y2 = -2; y2 <= 2; ++y2) for (int x2 = -2; x2 <= 2; ++x2) {
                int2 q = c0 + int2(x2, y2); if (any(q < 0) || any(q >= size)) continue;
                const float4 was = t_b.Load(int3(q, 0)); if (was.a <= 0) continue;   // (0 frames: no surface there last frame; that frame's geometry need not be read for it)
                hm += was.rgb; hn += 1;
            }
            if (hn > 12 && n > 12) {
                hm /= hn; float3 delta = m1 - hm, band = k * sd / sqrt(n) + 0.03 * (m1 + hm) + 0.002;
                float3 excess = sign(delta) * max(abs(delta) - band, 0);
                if (any(excess != 0)) { float3 z3 = abs(delta) / band; float z = max(z3.x, max(z3.y, z3.z)); len = min(len, max(2, len / (z * z))); hist.rgb = max(hist.rgb + excess, 0); mom = float2(Luma(hist.rgb), Luma(hist.rgb) * Luma(hist.rgb) + max(0, mom.y - mom.x * mom.x)); }
            }
        } else if (k > 0) { float3 slack = k * sd + 0.05 * (m1 + 0.2);   // (the slack: 25 one-ray samples at the faint end of a penumbra can all read "lit")
                     float3 lo = m1 - slack, hi = m1 + slack; float3 c = clamp(hist.rgb, lo, hi);
                     if (any(c != hist.rgb)) len = min(len, 3); hist.rgb = c; }   // the light changed here: start trusting new frames again
        float a = 1 / (len + 1);
        color = lerp(hist.rgb, raw, a); moments = lerp(mom, moments, a);
    }
    len = min(len + 1, float(p_b));
    float var = max(0, moments.y - moments.x * moments.x);
    if (len < 4) var = max(var, Luma(sd * sd));
    u_0[px] = float4(color, len); u_1[px] = float4(moments, 0, 0);
    u_2[px] = float4(color, (p_d & 32) ? len : var / len);
}

static const float kTap[3] = { 3.0 / 8, 1.0 / 4, 1.0 / 16 };   // the B3 spline's 5 taps
[numthreads(8, 8, 1)]
void atrous(uint3 id : SV_DispatchThreadID)
{
    int2 px = id.xy; int2 size = PassSize(); if (px.x >= size.x || px.y >= size.y) return;
    float4 c = t_a.Load(int3(px, 0)); float4 geo = t_geo.Load(int3(px, 0));
    if (geo.w <= 0) { u_0[px] = c; return; }
    // the variance itself is noisy: a 3x3 Gaussian of it steers the luma weight
    float var = 0, vw = 0;
    if (!(p_d & 32)) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {   // (rare light has no luma weight to steer)
        int2 q = px + int2(x, y); if (any(q < 0) || any(q >= size)) continue;
        float k = (x ? 1 : 2) * (y ? 1 : 2); var += t_a.Load(int3(q, 0)).a * k; vw += k;
    }
    // p_d bit 2: where nothing around is uncertain (fully lit, fully dark: most of a shadow picture) the luma weight
    // below lets no differing neighbour in anyway; the pixel is passed through and the 24 taps are saved.
    if ((p_d & 4) && var <= 0) { u_0[px] = c; return; }
    float lumScale = (p_d & 32) ? 0 : 1 / (asfloat(p_c) * sqrt(max(var / max(vw, 1), 0)) + 1e-3);
    // the direction through a pixel is linear in the pixel before it is normalised (the far plane is a plane): three
    // unprojections here instead of one a tap
    float3 ray0 = Unproject(NdcOf(0.5), 1) - g_cameraPos, rayX = (Unproject(NdcOf(float2(1.5, 0.5)), 1) - g_cameraPos - ray0) * p_a, rayY = (Unproject(NdcOf(float2(0.5, 1.5)), 1) - g_cameraPos - ray0) * p_a;
    float3 pos = normalize(ray0 + rayX * px.x + rayY * px.y) * geo.w; float lum = Luma(c.rgb);   // (relative to the camera)
    const bool rare = (p_d & 32) != 0; const float own = rare ? max(c.a, 1e-3) : 1; float nSum = c.a * (kTap[0] * kTap[0]), nW = kTap[0] * kTap[0];
    float3 sum = c.rgb * (kTap[0] * kTap[0] * own); float varSum = c.a * (kTap[0] * kTap[0]) * (kTap[0] * kTap[0]), wSum = kTap[0] * kTap[0] * own;
    for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) {
        if (!dx && !dy) continue;
        int2 q = px + int2(dx, dy) * (int)p_b; if (any(q < 0) || any(q >= size)) continue;
        float4 gq = t_geo.Load(int3(q, 0)); if (gq.w <= 0) continue;
        float4 cq = t_a.Load(int3(q, 0));
        float3 off = normalize(ray0 + rayX * q.x + rayY * q.y) * gq.w - pos;
        // same plane: the neighbour lies in the surface's plane (to within a slope, since the normals may be bump-mapped ones)
        float nn = saturate(dot(geo.xyz, gq.xyz)); nn *= nn; nn *= nn; if (!(p_d & 32)) { nn *= nn; nn *= nn; nn *= nn; }   // to the 32nd power (rare light: the 4th, or a sample on a narrow bevel finds nobody to share with and stays a speck)
        float w = kTap[abs(dx)] * kTap[abs(dy)] * nn
                * exp(-abs(dot(geo.xyz, off)) / (0.25 * length(off) + 0.001 * geo.w) - abs(Luma(cq.rgb) - lum) * lumScale);
        if (rare) { nSum += cq.a * w; nW += w; w *= max(cq.a, 1e-3); }
        sum += cq.rgb * w; varSum += cq.a * w * w; wSum += w;
    }
    u_0[px] = float4(sum / wSum, rare ? nSum / nW : varSum / (wSum * wSum));
}
