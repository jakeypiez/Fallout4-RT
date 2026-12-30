// One-bounce diffuse indirect light at half resolution (check R10).
//
// trace (dispatch over the half resolution; p_a = 2, the size ratio):
//   from the surface at full-resolution pixel (2x, 2y), g_giSpp cosine-weighted rays (1 in the game). At the hit: the
//   object's colour, its own glow, the sun through a shadow ray into the sun's disc, one local light picked at random
//   with a shadow ray, and - when the hit point was on screen last frame - last frame's indirect light there, which
//   makes later frames carry further bounces. A miss returns the game's ambient for that direction (the sky outdoors,
//   the cell's ambient indoors).
//   Output u_0: rgb = the cosine-weighted mean of incoming radiance. This is the quantity the game's ambient amb(N) is:
//   surface colour times it is the reflected indirect light. a = mean hit distance (0 for all misses).
//   t_geo: full-resolution geometry; t_geoPrev: last frame's half-resolution geometry; t_a: last frame's result (half);
//   t_b: last frame's lit picture at full resolution (RT_FLAG_LIT; see Shade).
//
// upsample (dispatch over the full resolution): half-resolution result (t_a) with its geometry (t_geoPrev slot = this
//   frame's half-resolution geometry) to full resolution (u_0), weighting the four nearest by plane and normal.
#include "rt_common.hlsli"
#include "rt_cache.hlsli"   // the world-space radiance cache (RT_FLAG_CACHE; docs\port\rt_bounces.md)
#include "rt_path.hlsli"    // the path's way on from a hit (g_pathBounces; docs\port\rt_path.md), and the bounced light's colour

// What a hit sends back along the ray. Light arriving there, in order of preference:
//   the hit was on screen last frame and RT_FLAG_LIT: last frame's lit picture (t_b: all the diffuse light the game
//     and these passes put on that pixel - sun, every local light with the game's own shadows, indirect light), so the
//     hit costs one texture read and no ray, and every frame adds a bounce;
//   else the sun (one shadow ray into its disc) + the local lights (one shadow ray, LocalLights) + further bounces:
//     last frame's indirect light there if the hit was on screen (RT_FLAG_FEEDBACK), else the radiance cache's light
//     at the hit (RT_FLAG_CACHE, rt_cache.hlsli: every bounce, on screen or not), else a share of the ambient.
// With path tracing (PathsOn) neither the screen nor the cache is asked: the sun, a lamp, the share of the ambient, and the
// further bounces traced from here (rt_path.hlsli). The cache's own update never follows paths: it is a cache of them.
float3 Shade(uint2 px, uint k, float3 at, float3 d, RtHit h)
{
    if (h.back && (g_flags & RT_FLAG_BACK_BLACK)) return 0;
    if (h.inst != ~0u && (g_instances[h.inst].flags & RT_INST_NOGLOW)) h.emissive = 0;   // its light comes through LocalLights (and to the pixel itself through rt_lights): not twice
    float3 bounce = g_offscreenBounce * Sky(h.normal);
#ifndef RT_CACHE_UPDATE
    const bool paths = PathsOn();
#else
    const bool paths = false;
#endif
    bool cache = false, seen = false; if (g_flags & RT_FLAG_CACHE) cache = RcHere(at, h.normal);   // seen: the screen gave the further bounces
#ifndef RT_CACHE_UPDATE
    if (!paths && (g_flags & (RT_FLAG_FEEDBACK | RT_FLAG_LIT)) && !(cache && (c_flags & RC_ALWAYS))) {
        float4 c = mul(g_worldToPrevClip, float4(at, 1));
        float2 uv = float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
        if (c.w > 0 && all(uv > 0) && all(uv < 1)) {
            int2 hp = int2(uv * g_size * 0.5); float4 gp = t_geoPrev.Load(int3(hp, 0));
            float expect = length(at - g_prevCameraPos);
            if (gp.w > 0 && abs(gp.w - expect) < 0.03 * expect + 2 && dot(gp.xyz, h.normal) > 0.5) {
                if (g_flags & RT_FLAG_LIT) {
                    float3 lit = max(t_b.Load(int3(hp * 2, 0)).rgb, 0) * g_litScale;   // (the pixel the geometry test was made for)
                    if (g_flags & RT_FLAG_SUN) lit = SunTint(lit, Luma(g_sunColor) * saturate(dot(h.normal, g_toSun)) / max(Luma(lit), 1e-4), d);   // the most the sun can have given of it (whether it does is not known here): by night a fire's light keeps its colour
                    return h.emissive + Thrown(h.albedo) * lit;
                }
                bounce = t_a.Load(int3(hp, 0)).rgb; seen = true;
            }
        }
    }
#endif
    if (cache && !seen && !paths) bounce = (c_flags & RC_ADD) ? bounce + CacheBounce(px, k, at, h.normal, 0) : CacheBounce(px, k, at, h.normal, bounce);   // the cell's light in place of the share of the ambient, or (RC_ADD) on top of it
    float3 light = 0;
    float3 from = at + h.normal * g_rayBias;
    if (g_flags & RT_FLAG_SUN) {
        float nl = dot(h.normal, g_toSun);
        if (nl > 0) { light = g_sunColor * nl * Visibility(from, SunSample(float2(Rand(px, k, 2), Rand(px, k, 3))), 0, g_shadowRayLength); light = SunTint(light, 1, d); }
    }
    light += LocalLights(at, h.normal, from, Rand(px, k, 4), Rand(px, k, 5));
#ifndef RT_CACHE_UPDATE
    if (paths) bounce += PathLight(px, k, at, h.normal, Thrown(h.albedo));
#endif
    return h.emissive + Thrown(h.albedo) * (light + bounce);
}

[numthreads(8, 8, 1)]
void trace(uint3 id : SV_DispatchThreadID)
{
    uint2 hp = id.xy, px = hp * p_a;
    if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 pos;
    if (!SurfaceAt(px, pos)) { u_0[hp] = 0; return; }
    float3 n = ShadingNormal(px);
    if ((g_flags & RT_FLAG_CACHE) && c_debug) { float3 e; u_0[hp] = CacheLight(pos, n, 0x80038000u, e) ? float4(e, 1) : float4(0.25, 0, 0.25, 0); return; }   // (debug: the cache at the visible surface; magenta where it has no answer)
    float3 from = pos + n * Bias(length(pos - g_cameraPos));
    uint spp = max(g_giSpp, 1u); float3 sum = 0; float tSum = 0;
    for (uint s = 0; s < spp; ++s) {
        uint k = g_frame * spp + s;
        float3 d = CosineSample(n, float2(Rand(hp, k, 0), Rand(hp, k, 1)));
        RtHit h; float3 c;
        if (Closest(from, d, 0, g_giRayLength, h)) { c = Shade(hp, k, from + d * h.t, d, h); tSum += h.t; }
        else { c = Sky(d); if (g_flags & RT_FLAG_OCCLUDER_DIST) tSum += min(g_giRayLength, 60000.0); }   // (for NRD a miss is a far hit, not "no distance")
        float l = Luma(c); if (l > g_giClamp) c *= g_giClamp / l;   // one very bright sample would take seconds to fade
        sum += c;
    }
    u_0[hp] = float4(sum / spp, p_a == 1 ? 1 : tSum / spp);   // at full resolution (Settings::giFull) this is the result itself: a = 1 marks a traced surface, as the upsample does
}
// Outlier split (rtp::Settings::giHalfSplit; F4RHI_RR_GIHALF=2; dispatch of the upsample's shader over the HALF
// resolution with p_b = 0x100, p_c = the factor k as a float). The raw half-resolution trace goes to Ray Reconstruction
// through the upsample, which turns every sample into a tent of 3 x 3 full-resolution pixels. Ordinary noise survives
// that; one rare bright sample on a dark surface becomes a bright 3 x 3 spot, which the model keeps as detail (the
// "stars" of dark rooms). Here a sample brighter than k times the brightest of its neighbours on the same surface is
// cut down to that, and what was cut is kept beside it: rgb = the sample after the cut, a = (what was cut) / (what is
// left). The upsample then spreads rgb as before and puts the cut part back on single pixels (see there): the
// four pixels' share in all, so the mean is what it was; a lone bright pixel is noise to the model, as at full
// resolution. Measured with the model: rhi\rt\test\rr_test_specks.inl. t_a: the raw trace; t_geoPrev: this frame's half-resolution geometry.
void OutlierSplit(uint2 hp)
{
    int2 last = int2((uint2(g_size) - 1) / 2); if (any(int2(hp) > last)) return;
    float4 c = t_a.Load(int3(hp, 0)), g = t_geoPrev.Load(int3(hp, 0));
    float l = Luma(c.rgb), v[8]; uint n = 0;
    if (g.w > 0 && l > 0) for (int j = 0; j < 9; ++j) {
        if (j == 4) continue;
        int2 q = int2(hp) + int2(j % 3 - 1, j / 3 - 1); if (any(q < 0) || any(q > last)) continue;
        float4 gq = t_geoPrev.Load(int3(q, 0)); if (gq.w <= 0 || dot(gq.xyz, g.xyz) < 0.8 || abs(gq.w - g.w) > 0.1 * g.w + 2) continue;
        float lq = Luma(t_a.Load(int3(q, 0)).rgb); uint i = n++; for (; i > 0 && v[i - 1] < lq; --i) v[i] = v[i - 1]; v[i] = lq;   // brightest first
    }
    float m = n ? v[min((p_b >> 9) & 7, n - 1)] : 0, lim = max(asfloat(p_c) * m, 1e-3), e = 0;   // (bits 9..11 of p_b: which neighbour, counted from the brightest)
    if (n >= 3 && l > lim) { e = min(l / lim - 1, 60000.0); c.rgb *= lim / l; }   // (fewer than three neighbours on the surface: nothing to judge it by)
    u_0[hp] = float4(c.rgb, e);
}
// Rare light (rtp::Settings::giRare; F4RHI_RR_GIRARE; only with Settings::giFull, the full-resolution raw trace for Ray
// Reconstruction). In a dark room one ray in some hundreds finds a lamp, and its pixel carries the light of all the
// others: thousands of times the wall around it. Ray Reconstruction cannot repair that, because the game's bloom runs
// BEFORE it and has already made a glowing disc some 25 pixels wide of the brightest of them, at other places each
// frame: white spots that flicker. So the outliers are taken out here, before the game sees the light, and their
// energy is kept: it goes through the passes' own accumulation and filter (rt_denoise.hlsl) at half resolution and is
// added back smooth. All the rest reaches the model raw, as before. Three dispatches of the upsample's shader:
//   p_b = 0x2000 (full resolution, t_a the raw trace, p_c = k): RareSplit. A sample brighter than k times the mean of
//     its 5 x 5 neighbours on the same surface, the two brightest of them left out, is cut to that. rgb = what is left,
//     a = (what was cut) / (what is left).
//   p_b = 0x4000 (half resolution, t_a RareSplit's result): RareDown. The cut parts alone, the mean of 2 x 2 pixels.
//   p_b = 0x8000 (full resolution, t_a the filtered cut parts, t_b RareSplit's result): the usual upsample, plus t_b.
// With the passes' own denoiser (Settings::giRareOwn; the trace at half resolution) the same is done to its input: such a
// sample, blurred by a filter that trusts a pixel's own variance, stays a soft dot as long as the history has few frames,
// so on everything that has just come into view. There (bit 0 of p_b) RareSplit runs at half resolution (t_geo: that
// geometry) and writes the cut parts to u_1; both parts go through the accumulation and filter, each by itself; and
//   p_b = 0x4000 | 1 (half resolution, t_a and t_b the two results): RareSum adds them up before the usual upsample.
// The 5 x 5 pixels around each of a thread group's 8 x 8 (12 x 12) are read once for the whole group: rgba the geometry
// (a = 0: no surface, or outside the picture), and the sample's luma.
#define RARE_SIDE 12u
groupshared float4 gs_rareGeo[RARE_SIDE * RARE_SIDE];
groupshared float  gs_rareLuma[RARE_SIDE * RARE_SIDE];
int2 RareLast() { return (p_b & 1) ? int2((uint2(g_size) + 1) / 2) - 1 : int2(g_size) - 1; }
void RareRead(uint2 group, uint thread)
{
    const int2 corner = int2(group * 8) - 2, last = RareLast();
    for (uint k = thread; k < RARE_SIDE * RARE_SIDE; k += 64) {
        const int2 q = corner + int2(k % RARE_SIDE, k / RARE_SIDE); const bool inside = all(q >= 0) && all(q <= last);
        gs_rareGeo[k] = inside ? t_geo.Load(int3(q, 0)) : 0; gs_rareLuma[k] = inside ? Luma(t_a.Load(int3(q, 0)).rgb) : 0;
    }
}
void RareSplit(int2 px, uint2 inGroup)
{
    const int2 last = RareLast(); if (any(px > last)) return;
    float4 c = t_a.Load(int3(px, 0)), g = t_geo.Load(int3(px, 0));
    if (g.w <= 0) { u_0[px] = float4(c.rgb, 0); if (p_b & 1) u_1[px] = 0; return; }
    float l = Luma(c.rgb), e = 0;
    // [0] the neighbours on the same surface; [1] all of them, for things too thin to have enough of the first
    float2 sum = 0, n = 0, top1 = 0, top2 = 0;
    if (l > 0) for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
        const uint at = (inGroup.y + 2 + y) * RARE_SIDE + inGroup.x + 2 + x; const float4 gq = gs_rareGeo[at]; if ((!x && !y) || gq.w <= 0) continue;
        const float lq = gs_rareLuma[at];
        float2 in2 = float2(dot(gq.xyz, g.xyz) > 0.8 && abs(gq.w - g.w) < 0.1 * g.w + 2 ? 1 : 0, 1), v = lq * in2;
        sum += v; n += in2; top2 = max(top2, min(v, top1)); top1 = max(top1, v);
    }
    float2 mean = max(sum - top1 - top2, 0) / max(n - 2, 1);
    // With more rays a pixel lamps are found as many times more often: more than two of the neighbours may hold one, and
    // the mean, and with it the limit, rises until none of them counts as rare. So those above the limit are left out as
    // well, and the mean is taken again, twice. Only for the passes' own denoiser: it puts the limit so low that much of the light
    // is cut to it, and the limit is nearly the same for a pixel's neighbours. Ray Reconstruction takes such patches of one
    // brightness for the surface's own pattern and draws it crawling over dim walls while the player walks (Diamond City, K = 2).
    if ((p_b & 1) && g_giSpp > 1 && l > 0) for (uint pass = 0; pass < 2; ++pass) {
        const float2 most = max(asfloat(p_c) * mean, 2.5e-4); float2 s = 0, m = 0;
        for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) {
            const uint at = (inGroup.y + 2 + j) * RARE_SIDE + inGroup.x + 2 + i; const float4 gq = gs_rareGeo[at]; if ((!i && !j) || gq.w <= 0) continue;
            const float lq = gs_rareLuma[at];
            float2 in2 = float2(dot(gq.xyz, g.xyz) > 0.8 && abs(gq.w - g.w) < 0.1 * g.w + 2 ? 1 : 0, 1) * float2(lq.xx <= most);
            s += lq * in2; m += in2;
        }
        mean = min(mean, s / max(m, 1));
    }
    float lim = max(asfloat(p_c) * (n.x >= 6 ? mean.x : mean.y), 2.5e-4);
    if (n.y >= 6 && l > lim) { e = min(l / lim - 1, 60000.0); c.rgb *= lim / l; }
    u_0[px] = float4(c.rgb, e); if (p_b & 1) u_1[px] = float4(c.rgb * e, 0);
}
void RareSum(uint2 hp) { if (all(int2(hp) <= RareLast())) u_0[hp] = float4(t_a.Load(int3(hp, 0)).rgb + t_b.Load(int3(hp, 0)).rgb, 0); }
void RareDown(uint2 hp)
{
    const uint2 last = uint2(g_size) - 1; if (any(hp * 2 > last)) return;
    float4 g = t_geo.Load(int3(hp * 2, 0)); if (g.w <= 0) { u_0[hp] = 0; return; }
    float3 sum = 0; float n = 0;
    for (uint j = 0; j < 4; ++j) {
        uint2 q = min(hp * 2 + uint2(j & 1, j >> 1), last); float4 gq = t_geo.Load(int3(q, 0));
        if (gq.w <= 0 || dot(gq.xyz, g.xyz) < 0.8 || abs(gq.w - g.w) > 0.1 * g.w + 2) continue;
        float4 c = t_a.Load(int3(q, 0)); sum += c.rgb * c.a; n += 1;
    }
    u_0[hp] = float4(sum / max(n, 1), 0);
}
[numthreads(8, 8, 1)]
void upsample(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 inGroup : SV_GroupThreadID, uint thread : SV_GroupIndex)
{
    if (p_b & 0x100) { OutlierSplit(id.xy); return; }
    if (p_b & 0x2000) { RareRead(group.xy, thread); GroupMemoryBarrierWithGroupSync(); RareSplit(int2(id.xy), inGroup.xy); return; }
    if (p_b & 0x4000) { if (p_b & 1) RareSum(id.xy); else RareDown(id.xy); return; }
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float4 g = t_geo.Load(int3(px, 0));
    if (g.w <= 0) { u_0[px] = 0; return; }
    float3 at = g_cameraPos + ViewDir(px + 0.5) * g.w;
    float2 h = (float2(px) - 0.0) * 0.5; int2 base = int2(floor(h)); float2 f = h - base;   // half-resolution pixel hx sits on full-resolution pixel 2 hx
    int2 last = int2((uint2(g_size) - 1) / 2);
    float3 sum = 0, best = 0; float wSum = 0, wBest = -1;
    for (int j = 0; j < 4; ++j) {
        int2 o = int2(j & 1, j >> 1), q = min(base + o, last);
        float4 gq = t_geoPrev.Load(int3(q, 0)); if (gq.w <= 0) continue;
        float3 atQ = g_cameraPos + ViewDir(q * 2 + 0.5) * gq.w;
        float3 off = atQ - at;
        float w = (o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y) + 0.01;
        w *= exp(-abs(dot(g.xyz, off)) / (0.25 * length(off) + 0.001 * g.w)) * pow(saturate(dot(g.xyz, gq.xyz)), 8);
        float3 c = t_a.Load(int3(q, 0)).rgb;
        if (w > wBest) { wBest = w; best = c; }
        sum += c * w; wSum += w;
    }
    float3 r = wSum > 1e-4 ? sum / wSum : best;
    if (p_b & 0x8000) r += t_b.Load(int3(px, 0)).rgb;   // (rare light: the raw trace without its outliers)
    uint gain = p_b & 0xff;   // (not 0: t_a is OutlierSplit's result)
    if (gain) {
        // The cut part of a ray: once on the pixel it was traced at (so that pixel holds its whole sample, which is what
        // next frame's hits read of the lit picture: Shade, t_b at 2 hp), and gain - 1 times on ONE other pixel of its
        // 2 x 2 (bit 12 of p_b: 0 the diagonal one, 1 one of the three picked at random each frame), if that pixel is on
        // the same surface.
        uint2 o = px & 1, q = px >> 1; float share = 0;
        if (!any(o)) share = 1;
        else if (gain > 1) { uint pick = (p_b & 0x1000) ? Pcg(q.x + Pcg(q.y + Pcg(g_frame))) % 3u : 2u; if (o.x + o.y * 2 - 1 == pick) share = gain - 1; }
        if (share > 0) { float4 own = t_a.Load(int3(q, 0)), gq = t_geoPrev.Load(int3(q, 0));
            if (!any(o) || (gq.w > 0 && dot(g.xyz, gq.xyz) > 0.8 && abs(gq.w - g.w) < 0.1 * g.w + 2)) r += own.rgb * own.a * share; }
    }
    u_0[px] = float4(r, 1);
}
// downsample (dispatch over the half resolution; only with rtp::Settings::giFull, where the trace ran at full resolution
// with p_a = 1): the full-resolution raw trace (t_a) to the half-resolution texture next frame's hits read for their
// further bounces (Shade: t_a of the trace). The mean of the 2 x 2 traced pixels that lie on the surface of the first.
[numthreads(8, 8, 1)]
void downsample(uint3 id : SV_DispatchThreadID)
{
    uint2 hp = id.xy; uint2 last = uint2(g_size) - 1; if (any(hp * 2 > last)) return;
    float4 g = t_geo.Load(int3(hp * 2, 0));
    if (g.w <= 0) { u_0[hp] = 0; return; }
    float4 sum = 0; float n = 0;
    for (uint j = 0; j < 4; ++j) {
        uint2 q = min(hp * 2 + uint2(j & 1, j >> 1), last); float4 gq = t_geo.Load(int3(q, 0));
        if (gq.w <= 0 || dot(gq.xyz, g.xyz) < 0.9 || abs(gq.w - g.w) > 0.05 * g.w + 2) continue;
        sum += t_a.Load(int3(q, 0)); n += 1;
    }
    u_0[hp] = sum / max(n, 1);
}
