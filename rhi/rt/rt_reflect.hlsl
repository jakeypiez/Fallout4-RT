// Ray-traced reflections (design, costs and limits: docs\port\rt_reflections.md). C++ side: rt_reflect.h.
//
// One ray a traced pixel, on a grid r_ratio times coarser than the game's pixels (2: half resolution; traced pixel h
// is the game's pixel h * r_ratio), and only where the surface is glossy enough (ReflCoverage): everything else keeps
// the game's cube map and costs one material read. Entry points, in the order a frame runs them:
//
//   trace     the ray: direction drawn from the GGX lobe's visible normals (alpha from the game's gloss, capped at
//             r_alphaCap). What it meets is, in order of preference: (1) if the camera sees that point this frame, last
//             frame's lit colour there (one texture read, the game's own lighting in full detail); (2) else the hit lit
//             here as the indirect-light pass lights its hits (sun with a shadow ray, one local light from the grid
//             with a shadow ray, glow, the object's colour from the per-instance record: one colour a texture);
//             (3) on a miss, the sky as last frame drew it if that direction is on screen, else the sky cube map if the
//             caller has one, else the game's directional ambient.
//             u_0: rgb radiance, a = hit distance (0: miss, -1: not traced). u_1: this frame's geometry on the traced
//             grid (PackGeo).
//   temporal  accumulation over frames. A mirror's picture moves with the thing reflected, not with the mirror, so a
//             smooth surface looks its history up where the reflected point's image was (the point at surface
//             distance + hit distance along the view ray), a rough one where the surface was (the game's motion
//             vector); either must find the same reflector there. History is clamped to this frame's 3 x 3
//             neighbourhood, tightly on smooth surfaces (whose one ray is exact) and loosely on rough ones.
//             t_a raw, t_b last accumulation (a = frames), t_c last moments; u_0 accumulation, u_1 moments, u_2 the
//             filter's first input (rgb, a = variance of the accumulated value).
//   atrous    edge-stopping spatial filter (p_a: step). Its reach follows the lobe: no wider than the blur the lobe
//             itself gives the reflected picture at this hit distance (so a smooth surface is not blurred, contact
//             reflections stay sharp), and never across another plane, normal or roughness.
//             t_a input, t_b raw (for the hit distance); u_0 output.
//   resolve   to the game's resolution: rgb radiance, a = how much of the game's cube-map term the traced result
//             replaces at this pixel (0 where nothing was traced). Dispatch over the rendered rectangle.
//             t_a the filtered result, t_b raw, t_c the accumulation (debug views); u_0 the result.
#include "rt_common.hlsli"
#include "rt_path.hlsli"
#include "rt_gbuf.hlsli"
#include "rt_reflect_weight.hlsli"
#include "../lighting/metal.hlsli"

cbuffer ReflCb : register(b3)
{
    row_major float4x4 r_worldToClip;   // scene space -> this frame's clip space as drawn (the inverse of g_clipToWorld)
    float2 r_texSize;  float2 r_scale;          // the game's targets; the share of them rendered into
    float2 r_jitter;   float2 r_prevJitter;     // uv shifts (GbufJitterUv) of this and last frame
    uint   r_ratio;    uint  r_flags;  uint r_debug;  uint r_historyMax;
    float  r_glossMin; float r_glossFade; float r_strengthMin; float r_alphaCap;
    float  r_rayLength; float r_clampLuma; float r_hitAmbient; float r_blurPixels;
    float  r_clampK;   float r_sigma;  float r_pixelAngle; float r_virtualAlpha;   // pixelAngle: radians a traced pixel at the picture's centre
    float  r_lobeBlur; float r_skyMips; float r_farScreen; float r_envGain;   // envGain: rt_reflect_weight.hlsli, ReflWeight
    float  r_maxDist;  float r_maxDistFade; float r_groundZ; float r_shadedKeep;       // maxDist: surfaces further from the camera than this are not traced (0: no limit); the share of it the hand-over takes
    uint   r_waterCount; float r_waterReach; float r_waterGain; float r_waterMaxDist;   // REFL_WATER: triangles in t_waterTris; ray length; x Fresnel; water further than this is left alone
    float3 r_waterMin; float r_waterCap;      // the box around all of them (scene space); the largest share of the game's water colour replaced
    float3 r_waterMax; uint r_sparse;
    float r_limit; uint r_rareHistory; float r_rareBlur; float r_pad3;   // r_sparse (REFL_RAWOUT, a ray a pixel): 0 or 1 every pixel is traced; 2, 4: one of so many, another one each frame. rare...: the rare light's own r_historyMax and r_blurPixels
};
#define REFL_REUSE    1u   // hits and misses the camera sees take last frame's lit colour (t_prevColor)
#define REFL_SKYCUBE  2u   // t_skyCube is bound: misses off screen read it
#define REFL_ENVONLY  4u   // only pixels the game gives a cube map (t_envmap y) are traced
#define REFL_NOVIRTUAL 8u  // history is always looked up with the surface's motion (for comparison)
#define REFL_W_VANILLA 16u // the result is weighted, ready to be added to the specular light: the game's own lighting (ReflWeight model 0)
#define REFL_W_GGX    32u  // the same for the GGX replacement (model 1)
#define REFL_ENVMAP   64u  // t_envmap is bound: the weight counts the game's own cube-map weight in
// The cheap profile (F4RHI_RTREFLECT=lite); with none of these set every pass is what it was without them.
#define REFL_MISSKEEP 128u // a ray that meets nothing within r_rayLength (and whose direction is not in the picture) brings nothing and
                           // replaces nothing: the game's own cube-map term stays for that share of the lobe (moments.w: the share that met something)
#define REFL_PICK     256u // a traced pixel stands for whichever pixel of its r_ratio x r_ratio block is wanted first (thin metal is
                           // not lost between the grid's points); which one is kept in the geometry (PackGeo)
#define REFL_W_ENVSCALE 512u // the weight is multiplied by min(the material's cube-map scale, 1) where the game has a cube map: the GGX composite's own weight
Texture2D<float4>   t_material  : register(t20);   // the game's target 30: x gloss, y specular strength, w material id
Texture2D<float4>   t_prevColor : register(t21);   // last frame's lit scene colour, linear (the game's target 1 before tone mapping)
TextureCube<float4> t_skyCube   : register(t22);   // scene-space sky, linear
Texture2D<float4>   t_envmap    : register(t23);   // the game's target 29 (REFL_ENVONLY)
#define REFL_NOGROUND 2048u // ground is left to the game (GroundLike below): pavement, puddles, wet cracks and floors keep the game's cube map,
                            // whose brightness the game ties to the pixel's own light and a traced hit cannot match. The top of an object
                            // (a car's roof and hood, a table, a machine) is not ground and is traced
#define REFL_STEADY 8192u   // temporal: a one-ray sample is at most twice its brightest neighbour, and while nothing moves the history is not cut by the colour clamp (F4RHI_RTREFLECT_STEADY)
#define REFL_SOFTGATE 4096u // the resolve gates by the gloss filtered over the surface around a pixel, not by the pixel's own (F4RHI_RTREFLECT_SOFTGATE)
#define REFL_WATER    1024u // water (F4RHI_RTREFLECT_WATER): t_waterTris holds the water surfaces in view and the `water` pass ran; the resolve marks water pixels (a < 0)
#define REFL_RAWOUT   32768u  // the raw trace goes to DLSS Ray Reconstruction: the resolve also writes u_1, how far each pixel's ray went (ReflectSettings::rawOut)
#define REFL_METAL    16384u // the metal profile (F4RHI_RTREFLECT=metal, with F4RHI_METAL): what is traced is decided for a whole surface, by the mark its material left in
                            // the albedo target's alpha (metal.hlsli), not by a pixel's own gloss or cube map: a chipped surface is one reflector. How much each of
                            // its pixels shows is their gloss's and the composite's business (MetalGain: bare metal reflects more, and in its colour). No water in it
Texture2D<float4>   t_waterGeo  : register(t24);   // the water pass's: rg the water's normal (octahedral), b distance from the camera (0: no water at this traced pixel)
Texture2D<float4>   t_waterRaw  : register(t25);   // rgb what the mirror ray met, a 1 if it met anything
struct WaterTri { float3 a, b, c; };               // scene space
StructuredBuffer<WaterTri> t_waterTris : register(t26);

GbufView View() { return GbufMake(r_texSize, r_scale); }
uint2 TracedSize(GbufView v) { return (uint2(v.rect) + r_ratio - 1) / r_ratio; }

// ---- geometry on the traced grid: rg the normal (octahedral), b = alpha + 2 * source, a = distance (0: not traced) --
float2 OctEnc(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z); float2 e = n.xy;
    if (n.z < 0) e = (1 - abs(e.yx)) * float2(e.x >= 0 ? 1 : -1, e.y >= 0 ? 1 : -1);
    return e;
}
float3 OctDec(float2 e)
{
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y)); float t = saturate(-n.z);
    n.x += n.x >= 0 ? -t : t; n.y += n.y >= 0 ? -t : t; return normalize(n);
}
// pick: the pixel of the block the traced pixel stands for (REFL_PICK; 0 0 otherwise), added to the normal's two
// numbers as 4 x pick (they lie in -1..1; with pick 0 0 they are stored as they always were).
float2 GeoPick(float4 g) { return floor((g.xy + 1.5) * 0.25); }
float4 PackGeo(float3 n, float alpha, uint source, float dist, uint2 pick) { return float4(OctEnc(n) + 4.0 * pick, alpha + 2.0 * source, dist); }
void UnpackGeo(float4 g, out float3 n, out float alpha, out uint source) { n = OctDec(g.xy - 4.0 * GeoPick(g)); source = uint(g.z * 0.5); alpha = g.z - 2.0 * source; }
// The centre of the game's pixel that traced pixel h (geometry g) stands for.
float2 GeoPixel(int2 h, float4 g) { return float2(h * (int)r_ratio) + GeoPick(g) + 0.5; }
// How much of the traced result a surface shows (rt_reflect_weight.hlsli, ReflCoverage), less the fade-out toward r_maxDist.
// A colour that can be accumulated: a number that is not one (an overflowed highlight in last frame's picture, a light
// record gone wrong) would otherwise stay in the history and spread through the filter as a black patch that still
// takes the game's cube map away.
float3 Finite(float3 c) { c = max(c, 0); return all(c < 1e30) ? c : 0; }   // (max(NaN, 0) is 0; an infinity fails the comparison)
#define t_albedoMark t_waterGeo                       // REFL_METAL: the game's target 26 as it is stored, for its alpha
bool MetalAt(int2 px) { return MetalMark(t_albedoMark.Load(int3(px, 0)).a) >= 0; }
// REFL_METAL: gloss and strength of the metal around a pixel, so that the lobe is the surface's and not a chip's
float2 MetalAround(GbufView v, int2 px, float2 own)
{
    static const int2 kAt[8] = { int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2), int2(-4, -4), int2(4, -4), int2(-4, 4), int2(4, 4) };
    float2 s = own; float w = 1;
    for (int k = 0; k < 8; ++k) { int2 q = clamp(px + kAt[k], 0, int2(v.rect) - 1); if (MetalAt(q)) { s += t_material.Load(int3(q, 0)).xy; w += 1; } }
    return s / w;
}
float Cover(float4 m, float dist)
{
    float c = ReflCoverage(m, r_glossMin, r_glossFade, r_strengthMin);
    if (r_maxDist > 0) c *= saturate((r_maxDist - dist) / max(r_maxDist * r_maxDistFade, 1.0));
    return c;
}
// Is the game's pixel px one to trace from? (the material first: most pixels end there, with one read)
// (sideOnly: not if it faces up)
bool Wanted(GbufView v, uint2 px, out float4 m, out float3 pos, out float dist, bool sideOnly = false)
{
    pos = 0; dist = 0; m = t_material.Load(int3(px, 0));
    if (r_flags & REFL_METAL) {
        if (!MetalAt(px) || abs(m.w * 255 - 1) < 0.25) return false;
        m.xy = MetalAround(v, px, m.xy);
        return Cover(m, 0) > 0 && GbufSurface(v, px, pos, dist) && Cover(m, dist) > 0;
    }
    if (ReflCoverage(m, r_glossMin, r_glossFade, r_strengthMin) <= 0) return false;
    if ((r_flags & REFL_ENVONLY) && t_envmap.Load(int3(px, 0)).y <= 0.5 / 255) return false;
    if (!GbufSurface(v, px, pos, dist)) return false;
    if (sideOnly && GbufNormal(px).z > r_groundZ) return false;
    return Cover(m, dist) > 0;
}
// REFL_NOGROUND: is the up-facing surface at pos ground, as opposed to the top of an object? Nothing in the G-buffer
// tells a car's roof from the road (the materials of both are cube-mapped with the same strengths, and precombined
// meshes make an instance's bounds meaningless), so the scene is asked: ground goes on. Four probes GROUND_REACH units
// away along the world's axes drop from GROUND_LIFT above the surface to as far below; where two or more of them land
// on something that faces up, the surface continues at about this height in two directions: a road, a pavement, a
// floor (also beside a wall, in a corner, in an alley; a kerb or a slope of up to 1 in 4 does not end it). A car roof
// or hood, a table top, the top of a machine or a crate ends within reach on at least three sides, and stands more than
// GROUND_LIFT above the ground around it. A probe that starts inside another object (a crate or a pillar 192 units away:
// it meets that object's far side from within) says nothing about where the surface ends and is not counted; what the
// others say decides, and a tie is ground (the game's own look stays). (Before, such a probe counted as an end, and open
// floor with objects on three sides was taken for the top of something: small sharp-edged rectangles of reflection.)
// (What the rule loses: tops lower than GROUND_LIFT, and the middle of a top that is over 2 x GROUND_REACH long along a
// world axis, a bus roof seen from above.)
#define GROUND_REACH 192.0
#define GROUND_LIFT  48.0
bool GroundLike(float3 pos)
{
    uint on = 0, ends = 0;
    for (uint k = 0; k < 4 && on < 2; ++k) {
        float3 o = pos + float3(k == 0 ? GROUND_REACH : k == 1 ? -GROUND_REACH : 0, k == 2 ? GROUND_REACH : k == 3 ? -GROUND_REACH : 0, GROUND_LIFT);
        RtHit ht; const bool met = Closest(o, float3(0, 0, -1), 0, 2 * GROUND_LIFT, ht);
        if (met && ht.back) continue;
        if (met && ht.normal.z > 0.5) ++on; else ++ends;
    }
    return on >= 2 || on >= ends;
}
#define SRC_SCREEN 0u   // last frame's lit colour
#define SRC_SHADED 1u   // lit here
#define SRC_SKY_SCREEN 2u
#define SRC_SKY 3u      // cube map or ambient
// REFL_MISSKEEP: the share of the game's cube-map term a ray's result takes the place of (and the ray's colour is scaled by)
float Met(uint source) { return !(r_flags & REFL_MISSKEEP) ? 1.0 : source == SRC_SKY ? 0.0 : source == SRC_SHADED ? r_shadedKeep : 1.0; }

// ---- the lobe -------------------------------------------------------------------------------------------------------
// A visible normal of the GGX distribution (Heitz 2018), in the frame where the surface normal is z. ve: the view vector.
float3 SampleVndf(float3 ve, float a, float2 u)
{
    float3 vh = normalize(float3(a * ve.x, a * ve.y, ve.z));
    float lensq = dot(vh.xy, vh.xy);
    float3 t1 = lensq > 1e-8 ? float3(-vh.y, vh.x, 0) / sqrt(lensq) : float3(1, 0, 0), t2 = cross(vh, t1);
    float r = sqrt(u.x), phi = 6.2831853 * u.y, p1 = r * cos(phi), p2 = r * sin(phi), s = 0.5 * (1 + vh.z);
    p2 = (1 - s) * sqrt(max(0, 1 - p1 * p1)) + s * p2;
    float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0, 1 - p1 * p1 - p2 * p2)) * vh;
    return normalize(float3(a * nh.x, a * nh.y, max(1e-6, nh.z)));
}

// ---- what a ray brings back -----------------------------------------------------------------------------------------
// Last frame's lit colour of the scene point `at` (or, sky: of the direction `dir`), if the camera sees it this frame.
// Seen = it projects into the picture and the depth buffer holds that very point there (a surface in front hides it,
// and what lies behind another surface is not it). The colour comes from where that pixel's surface was last frame.
// spread (pixels): above 0 the colour is the mean of four reads that far apart (for a ray that stands for many pixels).
bool ScreenColor(GbufView v, float3 at, float3 dir, float3 n, bool haveNormal, bool sky, out float3 color, float spread = 0)
{
    color = 0;
    float4 c = mul(r_worldToClip, float4(sky ? g_cameraPos + dir * 1e6 : at, 1)); if (c.w <= 0) return false;
    float2 uv = GbufUv(c); if (!GbufInside(uv)) return false;
    int2 px = GbufPixel(v, uv); float raw = t_depth.Load(int3(px, 0));
    float2 prevUv;
    if (sky) {
        // a miss: the sky there (its motion vector is zero: it moves with the camera's rotation alone), or something
        // far away in that direction that the ray was too short to reach (from so far the parallax between the
        // camera and the reflecting point no longer matters)
        if (GbufIsFirstPerson(raw)) return false;
        if (!GbufIsSky(raw)) {
            if (length(GbufPosition(v, px + 0.5, raw) - g_cameraPos) < r_farScreen) return false;
            prevUv = uv + GbufMotion(px) + (r_prevJitter - r_jitter);
        } else {
            float4 pc = mul(g_worldToPrevClip, float4(g_prevCameraPos + dir * 1e6, 1)); if (pc.w <= 0) return false;
            prevUv = GbufUv(pc) + r_prevJitter;
        }
    } else {
        if (GbufIsSky(raw) || GbufIsFirstPerson(raw)) return false;
        float3 p = GbufPosition(v, px + 0.5, raw), toCam = g_cameraPos - at; float dh = length(toCam), ds = length(p - g_cameraPos);
        float3 np = GbufNormal(px);
        float slope = max(abs(dot(np, toCam)) / max(dh, 1e-3), 0.05);
        if (abs(ds - dh) > dh * (0.004 + 1.5 * v.invRect.y / slope) + 1.0) return false;
        if (haveNormal && dot(np, n) < 0.25) return false;   // the other side of a thin thing
        prevUv = uv + GbufMotion(px) + (r_prevJitter - r_jitter);
    }
    if (!GbufInside(prevUv)) return false;
    if (spread > 0) {
        float2 s = spread * v.invRect;
        for (int k = 0; k < 4; ++k) color += max(t_prevColor.SampleLevel(g_clampSampler, GbufSampleUv(v, prevUv + s * float2((k & 1) ? 0.5 : -0.5, (k & 2) ? 0.5 : -0.5)), 0).rgb, 0);
        color *= 0.25; return true;
    }
    color = max(t_prevColor.SampleLevel(g_clampSampler, GbufSampleUv(v, prevUv), 0).rgb, 0);
    return true;
}
// A hit lit here, as the indirect-light pass lights its hits (rt_gi.hlsl): what the game's deferred passes would put
// on that surface, less everything the per-instance record does not know (texture detail, normal maps, fog). With path
// tracing its indirect light is traced on from there (rt_path.hlsli), in place of the ambient the share r_hitAmbient stands for.
float3 ShadeHit(uint2 h, float3 at, RtHit ht)
{
    if (ht.back && (g_flags & RT_FLAG_BACK_BLACK)) return 0;
    float3 from = at + ht.normal * g_rayBias, light = Sky(ht.normal) * (PathsOn() ? g_offscreenBounce : r_hitAmbient);
    if (g_flags & RT_FLAG_SUN) {
        float nl = dot(ht.normal, g_toSun);
        if (nl > 0) light += g_sunColor * nl * Visibility(from, SunSample(float2(Rand(h, g_frame, 2), Rand(h, g_frame, 3))), 0, g_shadowRayLength);
    }
    light += LocalLights(at, ht.normal, from, Rand(h, g_frame, 4), Rand(h, g_frame, 5));
    if (PathsOn()) light += PathLight(h, g_frame, at, ht.normal, ht.albedo);
    return ht.emissive + ht.albedo * light;
}

// r_sparse: the pixel of a block (2 x 1, 2 x 2) that gets the ray this frame. Drawn afresh each frame, block by block. The pixel then shows its ray times
// the block's size and the others nothing: right on average, and no two pixels ever share a ray, which is what Ray Reconstruction can average away. (A ray shown by a whole
// block of 2 x 2 or 4 x 4 pixels is a light square to it, a detail it keeps.)
// The trace is dispatched a thread a block, not a thread a pixel: rays then fill the graphics card's waves instead of one lane in four of each.
uint2 SparseBlock() { return uint2(2, r_sparse == 2 ? 1 : 2); }
uint2 Chosen(uint2 b) { const uint k = (Pcg(b.x + Pcg(b.y + Pcg(g_frame + 0x51ed270bu))) >> 8) % r_sparse, w = SparseBlock().x; return uint2(k % w, k / w); }
[numthreads(8, 8, 1)]
void trace(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 h = id.xy, px = h * r_ratio;
    if (r_sparse > 1) {   // (ratio 1) this thread's block: all of it marked as not traced, then the chosen pixel goes on
        const uint2 size = SparseBlock(), b = id.xy, c0 = b * size, take = Chosen(b);
        for (uint k = 0; k < r_sparse; ++k) { const uint2 o = uint2(k % size.x, k / size.x); if (any(o != take)) { u_0[c0 + o] = float4(0, 0, 0, -1); u_1[c0 + o] = 0; } }
        h = px = c0 + take;
    }
    if (any(px >= uint2(v.rect))) return;
    float4 raw = float4(0, 0, 0, -1), geo = 0; float3 pos; float dist; float4 m; uint2 pick = 0;
    // REFL_NOGROUND: a pixel that does not face up is taken first (a rail over the road); an up-facing one is taken if the
    // block has no other, and then asked whether it is ground
    const bool sort = (r_flags & REFL_NOGROUND) != 0;
    bool want = Wanted(v, px, m, pos, dist, sort);
    if (!want && (r_flags & REFL_PICK)) {
        for (uint k = 1; k < r_ratio * r_ratio && !want; ++k) {
            uint2 o = uint2(k % r_ratio, k / r_ratio), q = h * r_ratio + o; if (any(q >= uint2(v.rect))) continue;
            if (Wanted(v, q, m, pos, dist, sort)) { want = true; px = q; pick = o; }
        }
    }
    if (!want && sort) {
        px = h * r_ratio; want = Wanted(v, px, m, pos, dist, false);
        if (!want && (r_flags & REFL_PICK)) {
            for (uint k = 1; k < r_ratio * r_ratio && !want; ++k) {
                uint2 o = uint2(k % r_ratio, k / r_ratio), q = h * r_ratio + o; if (any(q >= uint2(v.rect))) continue;
                if (Wanted(v, q, m, pos, dist, false)) { want = true; px = q; pick = o; }
            }
        }
        if (want && GroundLike(pos)) want = false;
    }
    {
        if (want) {
            float3 n = GbufNormal(px), toEye = normalize(g_cameraPos - pos);
            float alpha = ReflAlpha(m.x), a = min(alpha, r_alphaCap);
            if (dot(n, toEye) < 0.02) n = normalize(n + toEye * (0.02 - dot(n, toEye)));   // a bump-mapped normal facing away from the eye
            float3 t, b; Basis(n, t, b);
            float3 ve = float3(dot(toEye, t), dot(toEye, b), dot(toEye, n));
            float3 hv = SampleVndf(ve, a, float2(Rand(h, g_frame, 0), Rand(h, g_frame, 1)));
            float3 ld = reflect(-ve, hv); if (ld.z < 0.01) ld.z = 0.02 - ld.z;                // (below the surface: mirrored back above it)
            float3 d = normalize(t * ld.x + b * ld.y + n * ld.z), from = pos + n * Bias(dist);
            RtHit ht; float3 c; uint source; float tHit = 0; bool self = false;
            if (Closest(from, d, 0, r_rayLength, ht)) {
                float3 at = from + d * ht.t; tHit = ht.t;
                bool haveNormal = g_instances[ht.inst].attrBase != ~0u;
                // the surface itself: a point in the reflector's own plane cannot be seen in it. A bump-mapped normal sends
                // rays into the flat geometry it sits on; what they bring is the surface's own (wet, dark) colour in place
                // of the cube map. Such a ray counts as one that met nothing. (Applied after the branches below, not as
                // one of them: as a first branch the software adapter never finished a frame.)
                self = (r_flags & REFL_MISSKEEP) && abs(dot(ht.normal, n)) > 0.5 && abs(dot(ht.normal, at - pos)) < 0.5 + Bias(dist) + 0.02 * ht.t;
                if ((r_flags & REFL_REUSE) && ScreenColor(v, at, d, ht.normal, haveNormal, false, c)) source = SRC_SCREEN;
                else { c = ShadeHit(h, at, ht); source = SRC_SHADED; if (r_flags & REFL_MISSKEEP) c *= r_shadedKeep; }   // (lit without indirect light or texture detail: it takes only this share of the cube map's place, Met)
            } else if ((r_flags & REFL_REUSE) && ScreenColor(v, 0, d, 0, false, true, c)) source = SRC_SKY_SCREEN;
            else {
                source = SRC_SKY;
                if (r_flags & REFL_MISSKEEP) c = 0;   // (the resolve leaves the game's cube map this ray's share)
                else if (r_flags & REFL_SKYCUBE) c = max(t_skyCube.SampleLevel(g_clampSampler, d, sqrt(a) * r_skyMips).rgb, 0);
                else c = Sky(d);
            }
            if (self) { c = 0; source = SRC_SKY; tHit = (r_flags & REFL_RAWOUT) ? 0.01 : 0; }   // (REFL_RAWOUT: the surface itself, not the far distance)
            c = Finite(c);
            float l = Luma(c); if (l > r_clampLuma) c *= r_clampLuma / l;   // one ray into the sun's image would take the whole history to fade
            raw = float4(c, tHit); geo = PackGeo(n, alpha, source, min(dist, 60000.0), pick);
        }
    }
    u_0[h] = raw; u_1[h] = geo;
}

// ---- rare light -----------------------------------------------------------------------------------------------------
// ReflectSettings::rare. In a dark room one ray in some hundreds comes back from a lamp, thousands of times brighter than
// what its neighbours met. With the raw trace handed over, the game's bloom runs before Ray Reconstruction and makes a soft
// disc of each such pixel, at other places every frame; this file's own filter spreads it into a dot that lives as long as
// the history. Either way: dots that flicker on dark metal and wood. As the indirect light does with its own (rt_gi.hlsl,
// RareSplit), those samples are cut to their neighbourhood before the game sees them, and what was cut goes through the
// accumulation and the filter below, by itself, and is added back smooth; everything else goes the way it always went.
// On the traced grid, in four steps:
//   atrous   with p_b = RARE_SPLIT: t_a the raw trace; u_0 rgb = what is left of the sample, a = (what was cut) / (what is left)
//   temporal with p_b = RARE_PART:  t_d that texture: the cut parts alone are accumulated (without the clamp). u_2 a = frames
//            with p_b = RARE_LEFT:  t_d that texture: what is left, accumulated as ever (this file's own denoiser)
//   atrous   with p_b = RARE_PART:  their filter: no luma stop (one bright pixel among dark ones is what it is there to
//                                   spread), neighbours weighted by the frames they hold, the normals' weight as wide as the lobe
//   resolve  with p_a = 2:          t_a what is left, t_c the filtered cut parts: their sum. A surface just come into view has
//                                   met a lamp a few times at most, and an average of so few is a splotch where each one was;
//                                   so there the cut parts are faded in, over the first 3/8 of the frames averaged, or sooner
//                                   where the pixels around have met lamps often enough already (RareShare)
#define RARE_SPLIT 1u
#define RARE_PART  2u
#define RARE_LEFT  4u
#define RARE_K     4.0     // a sample is rare above this many times the mean of its 5 x 5 neighbours, the rare ones among them left out
#define RARE_FLOOR 2.5e-4  // darker than this nothing is rare
// How much of the filtered cut parts at traced pixel h is shown. frames: the filter's mean of the frames averaged there. t_d: this
// frame's moments of the cut parts (x mean, y mean square). Of n samples of which a few hit something bright, (sum)^2 / (sum
// of squares) is how many did; counted over 25 pixels 6 apart on this surface.
float RareShare(int2 h, int2 size, float3 n, float dist, float frames)
{
    float f = smoothstep(0, 0.375 * float(r_rareHistory), frames); if (f >= 0.999) return 1;
    float m1 = 0, m2 = 0, len = max(frames, 1);
    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
        int2 q = h + int2(x, y) * 6; if (any(q < 0) || any(q >= size)) continue;
        float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue;
        float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq); if (dot(nq, n) < 0.8 || abs(gq.a - dist) > 0.1 * dist + 2) continue;
        float2 m = t_d.Load(int3(q, 0)).xy; m1 += m.x; m2 += m.y;
    }
    float hits = m2 > 0 ? len * m1 * m1 / m2 : 0;
    return max(f, smoothstep(2, 10, hits));
}
void RareSplit(int2 h, int2 size)
{
    float4 c = t_a.Load(int3(h, 0)), geo = t_geo.Load(int3(h, 0));
    if (geo.a <= 0) { u_0[h] = 0; return; }
    float3 n; float alpha; uint source; UnpackGeo(geo, n, alpha, source);
    float l = Luma(c.rgb), e = 0;
    if (l > RARE_FLOOR) {
        // x: the neighbours on the same surface; y: all of them, for things too thin to have enough of the first
        float2 sum = 0, cnt = 0, top1 = 0, top2 = 0;
        for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
            int2 q = h + int2(x, y); if ((!x && !y) || any(q < 0) || any(q >= size)) continue;
            float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue;
            float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq); float lq = Luma(t_a.Load(int3(q, 0)).rgb);
            float2 in2 = float2(dot(nq, n) > 0.8 && abs(gq.a - geo.a) < 0.1 * geo.a + 2 ? 1 : 0, 1), v = lq * in2;
            sum += v; cnt += in2; top2 = max(top2, min(v, top1)); top1 = max(top1, v);
        }
        float2 mean = max(sum - top1 - top2, 0) / max(cnt - 2, 1);
        // more than two of the neighbours may have found the lamp as well: those above the limit are left out, twice
        if (l > RARE_K * min(mean.x, mean.y)) for (uint pass = 0; pass < 2; ++pass) {
            const float2 most = max(RARE_K * mean, RARE_FLOOR); float2 s = 0, m = 0;
            for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) {
                int2 q = h + int2(i, j); if ((!i && !j) || any(q < 0) || any(q >= size)) continue;
                float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue;
                float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq); float lq = Luma(t_a.Load(int3(q, 0)).rgb);
                float2 in2 = float2(dot(nq, n) > 0.8 && abs(gq.a - geo.a) < 0.1 * geo.a + 2 ? 1 : 0, 1) * float2(lq.xx <= most);
                s += lq * in2; m += in2;
            }
            mean = min(mean, s / max(m, 1));
        }
        float lim = max(RARE_K * (cnt.x >= 6 ? mean.x : mean.y), RARE_FLOOR);
        if (cnt.y >= 6 && l > lim) { e = min(l / lim - 1, 60000.0); c.rgb *= lim / l; }
    }
    u_0[h] = float4(c.rgb, e);
}

// ---- accumulation ---------------------------------------------------------------------------------------------------
// Last frame's accumulation and moments at uv, from the taps that show the same reflector. virt: the lookup is for the
// reflected point's image (target = that point), so the test is "this tap lies in the reflector's plane"; else the
// test is "this tap is the surface point itself, where it was" (tol: allowed difference in distance from last frame's camera).
bool History(GbufView v, int2 size, float2 uv, bool virt, float3 target, float3 pos, float3 n, float alpha, float dist, float expect, float tol, out float4 hist, out float4 mom)
{
    hist = 0; mom = 0; float w = 0;
    float2 pp = (uv * v.rect - 0.5) / r_ratio; int2 ip = int2(floor(pp)); float2 f = pp - ip;
    float3 toTarget = normalize(target - g_prevCameraPos);
    for (int j = 0; j < 4; ++j) {
        int2 o = int2(j & 1, j >> 1), q = ip + o; if (any(q < 0) || any(q >= size)) continue;
        float4 gp = t_geoPrev.Load(int3(q, 0)); if (gp.a <= 0) continue;
        float3 np; float ap; uint sp; UnpackGeo(gp, np, ap, sp);
        // (REFL_STEADY: on a chipped gloss mask the pixel a block is traced from, and with it the lobe's width, changes with the projection jitter; a history
        // refused for that starts again from one ray, which is a dot that blinks. The width may differ by its own size.)
        // (rare light: with the jitter a bump map shows another normal every frame; what a pixel has gathered is worth more than that difference)
        if (dot(np, n) < ((p_b & RARE_PART) ? 0.6 : 0.9) || abs(ap - alpha) > ((r_flags & REFL_STEADY) || (p_b & RARE_PART) ? 1.0 * alpha + 0.05 : 0.25 * alpha + 0.02)) continue;
        if (virt) { if (abs(dot(n, g_prevCameraPos + toTarget * gp.a - pos)) > 0.01 * dist + 1.0) continue; }
        else if (abs(gp.a - expect) > tol) continue;
        float wj = (o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y);
        hist += t_b.Load(int3(q, 0)) * wj; mom += t_c.Load(int3(q, 0)) * wj; w += wj;
    }
    if (w < 0.05) return false;
    hist /= w; mom /= w; return true;
}

[numthreads(8, 8, 1)]
void temporal(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); int2 h = id.xy, size = TracedSize(v); if (any(h >= size)) return;
    float4 geo = t_geo.Load(int3(h, 0)), raw = t_a.Load(int3(h, 0));
    if (geo.a <= 0) { u_0[h] = 0; u_1[h] = 0; u_2[h] = 0; return; }
    float3 n; float alpha; uint source; UnpackGeo(geo, n, alpha, source);
    const bool rare = (p_b & RARE_PART) != 0, left = (p_b & RARE_LEFT) != 0;
    const uint flags = rare ? r_flags & ~REFL_STEADY : r_flags, most = rare ? r_rareHistory : r_historyMax; const float clampK = rare ? 0 : r_clampK;
    if (rare) { float4 s = t_d.Load(int3(h, 0)); raw.rgb = s.rgb * s.a; }   // (the neighbourhood read below serves the clamp and the first frames' variance, neither used here)
    if (left) raw.rgb = t_d.Load(int3(h, 0)).rgb;

    float3 m1 = 0, m2 = 0; float cnt = 0, invMin = 1e9, invMax = 0, oMax = 0;   // inv: one over the hit distance (a miss: 0); oMax: the brightest of the other eight
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        int2 q = h + int2(x, y); if (any(q < 0) || any(q >= size)) continue;
        float4 c = t_a.Load(int3(q, 0)); if (c.a < 0) continue; if (left) c.rgb = t_d.Load(int3(q, 0)).rgb;
        m1 += c.rgb; m2 += c.rgb * c.rgb; cnt += 1; float iq = c.a > 0 ? 1 / c.a : 0; invMin = min(invMin, iq); invMax = max(invMax, iq); if (x || y) oMax = max(oMax, Luma(c.rgb));
    }
    m1 /= cnt; m2 /= cnt; float3 sd = sqrt(max(0, m2 - m1 * m1));
    // REFL_STEADY: in a dark room one ray in many comes back from a lamp, up to r_clampLuma bright among neighbours that met dark metal; the
    // filter spreads it into a soft dot that lives as long as the history. Such a sample is held to twice the brightest of its eight neighbours.
    if (flags & REFL_STEADY) { float l0 = Luma(raw.rgb), lim = 2 * oMax + 0.02; if (l0 > lim) raw.rgb *= lim / l0; }

    float2 pc = GeoPixel(h, geo); int2 fpx = int2(pc);
    float3 view = GbufViewDir(v, pc), pos = g_cameraPos + view * geo.a;
    float expect = length(pos - g_prevCameraPos);
    float tol = expect * (0.01 + 2.0 * r_ratio * v.invRect.y / max(abs(dot(n, view)), 0.02));
    // The history lives on the jittered pixel grid as if there were no jitter (a still view fetches the same pixel
    // every frame, with no resampling blur; the jitter then averages over the pixel's footprint), so the two lookups
    // below leave the jitter out on both sides.
    float2 uvSurface = pc * v.invRect + GbufMotion(fpx);
    float4 sc = mul(g_worldToPrevClip, float4(pos, 1));
    if (sc.w > 0 && !(g_flags & RT_FLAG_STATIC_HISTORY) && length((uvSurface - (GbufUv(sc) + r_jitter)) * v.rect) > 0.75) tol = max(tol, 0.1 * expect);   // the surface moves by itself (rt_denoise.hlsl)
    float4 hist = 0, mom = 0; bool have = false;
    if (!(p_d & 1)) {
        float hitT = raw.a > 0 ? raw.a : 60000.0;
        if (alpha < r_virtualAlpha && !(r_flags & REFL_NOVIRTUAL)) {
            float3 target = pos + view * hitT; float4 vc = mul(g_worldToPrevClip, float4(target, 1));
            if (vc.w > 0) have = History(v, size, GbufUv(vc) + r_jitter, true, target, pos, n, alpha, geo.a, expect, tol, hist, mom);
        }
        if (!have) have = History(v, size, uvSurface, false, pos, pos, n, alpha, geo.a, expect, tol, hist, mom);
    }
    float len = 0, lum = Luma(raw.rgb); float3 color = raw.rgb;
    if (!have && (flags & REFL_STEADY)) color = m1;   // no history: the nine rays around speak for the pixel, not its one
    // .w: did the ray bring anything (REFL_MISSKEEP: a miss off screen did not); accumulated, the share of the lobe that does
    float4 moments = float4(lum, lum * lum, raw.a > 0 ? 1 / raw.a : 0, Met(source));
    if (have) {
        len = hist.a; hist.rgb = Finite(hist.rgb);
        // What the rays met has changed distance (something moved into or out of the reflection): no ray of the
        // neighbourhood comes back from near where the history's came from. Its colour may well lie inside the
        // clamp of a rough surface below, so this is the test that ends such a ghost.
        // (Nine rays say little where only some of the lobe meets anything, so the cut grows with how far outside
        // their range the history lies.)
        if (clampK > 0) {
            float beyond = max(mom.z / (1.6 * invMax + 2e-5), 0.6 * invMin / (mom.z + 2e-5));
            if (beyond > 1) len = min(len, max(1.0, float(most) / (beyond * beyond * beyond)));
        }
        if (clampK > 0) {
            float k = clampK * (1 + 8 * saturate(alpha / 0.35));
            // REFL_STEADY, nothing moving (camera in place, the surface's motion vector under a tenth of a pixel): nine one-ray samples say little about
            // what a history of dozens holds, and cutting it to three frames each time they disagree is the boil on dark metal. The clamp is four times
            // as wide and does not shorten the history; a change in what the rays meet is still caught by the distance test above.
            const bool still = (flags & REFL_STEADY) && length(GbufMotion(fpx) * v.rect) < 0.1 && length(g_cameraPos - g_prevCameraPos) < 0.02;
            float3 slack = (k * sd + 0.03 * (m1 + 0.05)) * (still ? 4 : 1), c = clamp(hist.rgb, m1 - slack, m1 + slack);
            if (!still && any(abs(c - hist.rgb) > 0.25 * (hist.rgb + 0.02))) len = min(len, 3);
            hist.rgb = c;
        }
        float a = 1 / (len + 1);
        color = lerp(hist.rgb, raw.rgb, a); moments = lerp(mom, moments, a);
    }
    len = min(len + 1, max(4.0, float(most) * saturate(alpha / 0.15 + 0.5)));   // a smooth surface's one ray is nearly exact: less to accumulate, more to ghost
    float var = max(0, moments.y - moments.x * moments.x);
    if (len < 4) var = max(var, Luma(sd * sd));
    u_0[h] = float4(color, len); u_1[h] = moments; u_2[h] = float4(color, rare ? len : var / len);
}

// ---- spatial filter -------------------------------------------------------------------------------------------------
static const float kTap[3] = { 3.0 / 8, 1.0 / 4, 1.0 / 16 };
[numthreads(8, 8, 1)]
void atrous(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); int2 h = id.xy, size = TracedSize(v); if (any(h >= size)) return;
    if (p_b & RARE_SPLIT) { RareSplit(h, size); return; }
    const bool rare = (p_b & RARE_PART) != 0;
    float4 c = t_a.Load(int3(h, 0)), geo = t_geo.Load(int3(h, 0));
    if (geo.a <= 0) { u_0[h] = 0; return; }
    float3 n; float alpha; uint source; UnpackGeo(geo, n, alpha, source);
    // the reach, in traced pixels: the blur the lobe gives the reflected picture (its angle, seen from the eye across
    // surface distance + hit distance), capped
    float tHit = t_b.Load(int3(h, 0)).a; if (tHit <= 0) tHit = 60000.0;
    // (rare: the lobe of the surface around, 3 x 3 pixels, not of one texel: a single smooth texel in a rough grain would share with nobody, and glitter)
    if (rare) { float as = 0, an = 0; for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) { int2 q = h + int2(x, y); if (any(q < 0) || any(q >= size)) continue;
                    float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue; float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq); as += aq; an += 1; }
                alpha = max(alpha, as / max(an, 1)); }
    float sigma = min(rare ? r_rareBlur : r_blurPixels, r_lobeBlur * min(alpha, r_alphaCap) * max(tHit / (tHit + geo.a), rare ? 0.3 : 0) / r_pixelAngle);   // (rare: the lamp is not as near as what this frame's ray met)
    if (sigma < 0.3) { u_0[h] = c; return; }
    float var = 0, vw = 0;
    if (!rare) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        int2 q = h + int2(x, y); if (any(q < 0) || any(q >= size)) continue;
        float k = (x ? 1 : 2) * (y ? 1 : 2); var += t_a.Load(int3(q, 0)).a * k; vw += k;
    }
    float lumScale = rare ? 0 : 1 / (r_sigma * sqrt(max(var / vw, 0)) + 1e-3), lum = Luma(c.rgb), inv2s2 = 1 / (2 * sigma * sigma);
    float3 pos = g_cameraPos + GbufViewDir(v, GeoPixel(h, geo)) * geo.a;
    float w0 = kTap[0] * kTap[0], nSum = c.a * w0, nW = w0; if (rare) w0 *= max(c.a, 1e-3);   // (rare: a holds the frames behind the value, and counts as its weight)
    const float facing = rare ? clamp(1 / (alpha * alpha + 1e-4), 4, 64) : 64;
    float3 sum = c.rgb * w0; float varSum = c.a * w0 * w0, wSum = w0;
    for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) {
        if (!dx && !dy) continue;
        if (rare && max(abs(dx), abs(dy)) > 1) continue;   // (its steps go up to 32: eight neighbours a step cover the ground, at a third of the reads)
        int2 o = int2(dx, dy) * (int)p_a, q = h + o; if (any(q < 0) || any(q >= size)) continue;
        float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue;
        float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq);
        float4 cq = t_a.Load(int3(q, 0));
        float3 off = g_cameraPos + GbufViewDir(v, GeoPixel(q, gq)) * gq.a - pos;
        float w = kTap[abs(dx)] * kTap[abs(dy)] * exp(-dot(o, o) * inv2s2)
                * exp(-abs(dot(n, off)) / (0.25 * length(off) + 0.001 * geo.a))
                * pow(saturate(dot(n, nq)), facing)
                * exp(-abs(aq - alpha) / (rare ? alpha + 0.05 : 0.3 * alpha + 0.01))
                * exp(-abs(Luma(cq.rgb) - lum) * lumScale);
        if (rare) { nSum += cq.a * w; nW += w; w *= max(cq.a, 1e-3); }
        sum += cq.rgb * w; varSum += cq.a * w * w; wSum += w;
    }
    float3 mean = sum / wSum;
    // REFL_METAL, the last round: a traced pixel in a groove or on an edge has no neighbour that faces its way, so nothing above has averaged it, and its few rays
    // stand as a light dot. It may be a quarter brighter than the second brightest of the eight around it, whichever way they face, and twice their mean.
    if (!rare && (r_flags & REFL_METAL) && p_a >= 4) {
        float l1 = 0, l2 = 0, all = 0; uint count = 0;
        for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
            int2 q = h + int2(x, y); if ((!x && !y) || any(q < 0) || any(q >= size) || t_geo.Load(int3(q, 0)).a <= 0) continue;
            float l = Luma(t_a.Load(int3(q, 0)).rgb); if (l > l1) { l2 = l1; l1 = l; } else if (l > l2) l2 = l; all += l; ++count; }
        float l0 = Luma(mean), most = min(1.25 * l2, 2 * all / max(count, 1u)) + 0.002;
        if (count >= 3 && l0 > most) mean *= most / l0;
    }
    u_0[h] = float4(mean, rare ? nSum / nW : varSum / (wSum * wSum));
}

// ---- water (REFL_WATER) ---------------------------------------------------------------------------------------------
// The game draws water after its lighting, into the lit scene, and writes neither the G-buffer nor depth: nothing above
// knows a pixel is water. So the water surfaces in view arrive as a short list of triangles (t_waterTris; they are NOT
// in the ray-tracing scene, whose other users would meet them), and the camera's own ray is intersected with the list:
// water is seen where it lies in front of what the depth buffer holds.
//   water     on the traced grid: the camera ray of the traced pixel's centre against the list, then ONE mirror ray off
//             the flat water (no lobe and no random number: the result is the same every frame the camera stands
//             still, so it needs no accumulation and gives Ray Reconstruction nothing to mistake for detail). What it
//             meets is taken as the trace pass takes it, but lit without random choices (ambient and the sun only);
//             a ray that meets nothing brings nothing, and the game's own water reflection stays.
//             u_0: rgb, a = 1 if the ray met something. u_1: rg normal, b distance from the camera (0: no water).
//   resolve   a pixel is water where the plane of a neighbouring traced pixel's water lies in front of its depth:
//             the result is rgb = the reflection, a = MINUS the share of the game's water colour it replaces
//             (Schlick's Fresnel for water x r_waterGain, at most r_waterCap). The negative sign is what tells the
//             Direct3D 11 side to blend it into the lit scene after the game's water instead of adding it to the
//             specular light.
// The centre of traced pixel h as the frame was drawn, for the UNJITTERED centre of its block: the ray's direction
// then does not move with the projection jitter.
float2 WaterCentre(GbufView v, int2 h) { return (float2(h) + 0.5) * r_ratio + r_jitter * v.rect; }
float3 ShadeHitStill(float3 at, RtHit ht)
{
    if (ht.back && (g_flags & RT_FLAG_BACK_BLACK)) return 0;
    float3 from = at + ht.normal * g_rayBias, light = Sky(ht.normal) * r_hitAmbient;
    if (g_flags & RT_FLAG_SUN) { float nl = dot(ht.normal, g_toSun); if (nl > 0) light += g_sunColor * nl * Visibility(from, g_toSun, 0, g_shadowRayLength); }
    return ht.emissive + ht.albedo * light;
}
[numthreads(8, 8, 1)]
void water(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); int2 h = id.xy, size = TracedSize(v); if (any(h >= size)) return;
    float4 raw = 0, geo = 0;
    float2 pc = WaterCentre(v, h); float3 dir = GbufViewDir(v, pc), o = g_cameraPos;
    float3 d = float3(abs(dir.x) > 1e-6 ? dir.x : 1e-6, abs(dir.y) > 1e-6 ? dir.y : 1e-6, abs(dir.z) > 1e-6 ? dir.z : 1e-6);
    float3 t0 = (r_waterMin - o) / d, t1 = (r_waterMax - o) / d, lo = min(t0, t1), hi = max(t0, t1);
    if (max(max(lo.x, lo.y), max(lo.z, 0)) <= min(min(hi.x, hi.y), min(hi.z, r_waterMaxDist))) {
        float best = 1e30; float3 bn = 0;
        for (uint i = 0; i < r_waterCount; ++i) {
            WaterTri w = t_waterTris[i];
            float3 e1 = w.b - w.a, e2 = w.c - w.a, p = cross(dir, e2); float det = dot(e1, p); if (abs(det) < 1e-12) continue;
            float f = 1 / det; float3 s = o - w.a; float u = f * dot(s, p); if (u < 0 || u > 1) continue;
            float3 q = cross(s, e1); float vv = f * dot(dir, q); if (vv < 0 || u + vv > 1) continue;
            float t = f * dot(e2, q); if (t > 1 && t < best) { best = t; bn = cross(e1, e2); }
        }
        if (best < r_waterMaxDist) {
            float3 n = normalize(bn); if (dot(n, dir) > 0) n = -n;
            int2 px = clamp(int2(pc), 0, int2(v.rect) - 1); float rawD = t_depth.Load(int3(px, 0));
            float dist = GbufIsSky(rawD) ? 1e30 : length(GbufPosition(v, px + 0.5, rawD) - o);
            // The depth is that pixel's, along the ray through ITS centre, half a pixel from this one: seen at a low angle
            // the bed's distance changes by more over half a pixel than shallow water lies above it. So the water's
            // plane is met with that pixel's own ray before the two are compared (as WaterAt does for every pixel).
            float3 dc = GbufViewDir(v, px + 0.5); float denc = dot(n, dc), front = denc < -1e-4 ? dot(n, dir * best) / denc : best;
            // seen from above (n.z: the scene's up; a waterfall's sheet and the surface seen from below are left alone), in front of the scene
            if (!GbufIsFirstPerson(rawD) && front < dist && n.z > 0.5 && dot(n, dir) < -0.01) {
                g_rtBody = RT_BODY_ALL;
                float3 pos = o + dir * best, rd = reflect(dir, n), from = pos + n * Bias(best);
                RtHit ht; float3 c = 0; float met = 0;
                if (Closest(from, rd, 0, r_waterReach, ht)) {
                    float3 at = from + rd * ht.t; met = 1;
                    if (!((r_flags & REFL_REUSE) && ScreenColor(v, at, rd, ht.normal, g_instances[ht.inst].attrBase != ~0u, false, c, 0.5 * r_ratio))) c = ShadeHitStill(at, ht);
                    c = Finite(c); float l = Luma(c); if (l > r_clampLuma) c *= r_clampLuma / l;
                }
                raw = float4(c, met); geo = float4(OctEnc(n), best, 1);
            }
        }
    }
    u_0[h] = raw; u_1[h] = geo;
}
// Is the game's pixel px water with a reflection to show? o: rgb the reflection, a = minus the share it takes.
bool WaterAt(GbufView v, uint2 px, out float4 o)
{
    o = 0; float rawD = t_depth.Load(int3(px, 0)); if (GbufIsFirstPerson(rawD)) return false;
    float2 pc = px + 0.5; float3 dir = GbufViewDir(v, pc);
    float dist = GbufIsSky(rawD) ? 1e30 : length(GbufPosition(v, pc, rawD) - g_cameraPos);
    int2 size = TracedSize(v); float2 u = (pc - r_jitter * v.rect) / r_ratio - 0.5; int2 ip = int2(floor(u)); float2 f = u - ip;
    float3 sum = 0; float wAll = 0, met = 0, fres = 0, farSum = 0;
    for (int j = 0; j < 4; ++j) {
        int2 k = int2(j & 1, j >> 1), q = ip + k; if (any(q < 0) || any(q >= size)) continue;
        float4 g = t_waterGeo.Load(int3(q, 0)); if (g.z <= 0) continue;
        float3 n = OctDec(g.xy); float den = dot(n, dir); if (den > -0.01) continue;
        float t = dot(n, GbufViewDir(v, WaterCentre(v, q)) * g.z) / den; if (t <= 0 || t >= dist) continue;   // that water's plane at this pixel: behind the scene here
        float w = (k.x ? f.x : 1 - f.x) * (k.y ? f.y : 1 - f.y) + 0.01; float4 c = t_waterRaw.Load(int3(q, 0));
        sum += c.rgb * w; met += c.a * w; wAll += w; fres += (0.02 + 0.98 * pow(saturate(1 + den), 5)) * w; farSum += t * w;
    }
    if (met < 1e-4) return false;
    float share = min(fres / wAll * r_waterGain, r_waterCap) * (met / wAll) * saturate((r_waterMaxDist - farSum / wAll) / (0.2 * r_waterMaxDist));
    if (share < 0.002) return false;
    o = float4(sum / met, -share); return true;
}

// ---- to the game's resolution ---------------------------------------------------------------------------------------
// REFL_RAWOUT: most of what flashes for a frame while the view turns (Ray Reconstruction has few old frames to weigh it against then) is one ray that came back from beside a lamp
// among neighbours that did not. A ray is at most r_limit times as bright as the brightest of the traced pixels around it (R pixels each way); a lamp's reflection covers many and stays.
// (For one ray in four pixels, which counts for four: flicker while standing 0.030 to 0.010 and 0.080 to 0.031. With a ray for every pixel or every other one it brings nothing and takes 3 to 5 % of the light.)
float3 Limited(int2 px, float3 c, int2 last, int R)
{
    if (r_limit <= 0) return c;
    float most = 0; for (int y = -R; y <= R; ++y) for (int x = -R; x <= R; ++x) { if (!x && !y) continue; const float4 q = t_a.Load(int3(clamp(px + int2(x, y), 0, last), 0)); if (q.a >= 0) most = max(most, Luma(q.rgb)); }
    const float l = Luma(c), lim = r_limit * most + 0.01; return l > lim ? c * (lim / l) : c;
}
[numthreads(8, 8, 1)]
void resolve(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 px = id.xy; if (any(px >= uint2(v.rect))) return;
    if (r_flags & REFL_RAWOUT) u_1[px] = 0;   // no ray: what this pixel shows moves with the surface
    if (r_flags & REFL_WATER) { float4 wr; if (WaterAt(v, px, wr)) { u_0[px] = wr; return; } }
    float3 pos; float dist;
    if (!GbufSurface(v, px, pos, dist)) { u_0[px] = 0; return; }
    float4 m = t_material.Load(int3(px, 0)); float3 n = 0; bool haveN = false;
    // REFL_SOFTGATE: whether and how much this pixel shows the traced term is decided by the gloss of the surface AROUND it (5 x 5 pixels two
    // apart, same facing), not by its own texel: a chipped-paint gloss mask otherwise switches the reflection on and off chip by chip, and
    // in a dark room the chips left out stand as dark flecks inside the sheen (Mass Fusion's wall trim). The pixel's own gloss still
    // shapes the weight (ReflWeight below), smoothly.
    float4 mg = m;
    if (r_flags & REFL_METAL) {
        if (!MetalAt(px) || abs(m.w * 255 - 1) < 0.25) { u_0[px] = 0; return; }
        mg.xy = MetalAround(v, px, m.xy);
    } else if (r_flags & REFL_SOFTGATE) {
        if (abs(m.w * 255 - 1) < 0.25) { u_0[px] = 0; return; }
        if ((r_flags & REFL_ENVONLY) && t_envmap.Load(int3(px, 0)).y <= 0.5 / 255) { u_0[px] = 0; return; }
        // nothing traced in the four traced pixels around: nothing to show whatever the gloss says (most of a frame leaves here, before the filter's reads)
        { int2 sz = TracedSize(v), b0 = int2(px / r_ratio); bool any4 = false;
          for (int j = 0; j < (r_ratio > 1 ? 4 : 1) && !any4; ++j) any4 = t_geo.Load(int3(min(b0 + int2(j & 1, j >> 1), sz - 1), 0)).a > 0;
          if (!any4) { u_0[px] = 0; return; } }
        // twelve taps: the ring two pixels out (eight) and the four axis points four pixels out
        static const int2 kGate[12] = { int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2), int2(-2, -2), int2(2, -2), int2(-2, 2), int2(2, 2), int2(-4, 0), int2(4, 0), int2(0, -4), int2(0, 4) };
        n = GbufNormal(px); haveN = true; float2 s = m.xy; float ws = 1;
        for (int gi = 0; gi < 12; ++gi) {
            int2 q = clamp(int2(px) + kGate[gi], 0, int2(v.rect) - 1); float4 mq = t_material.Load(int3(q, 0)); if (abs(mq.w * 255 - 1) < 0.25) continue;
            float wq = pow(saturate(dot(n, GbufNormal(q))), 8); s += mq.xy * wq; ws += wq; }
        mg.xy = s / ws;
    }
    float cover = Cover(mg, dist);
    if (cover > 0 && (r_flags & REFL_ENVONLY) && t_envmap.Load(int3(px, 0)).y <= 0.5 / 255) cover = 0;
    if (cover <= 0) { u_0[px] = 0; return; }
    if (!haveN) n = GbufNormal(px); float alpha = ReflAlpha(mg.x);
    if (r_sparse > 1) {   // a pixel of its own ray or none: how much the rays around brought, and from how far, is taken from the traced ones nearby that show the same surface
        const int2 last = TracedSize(v) - 1; const float4 mine = t_a.Load(int3(px, 0)); const bool traced = t_geo.Load(int3(px, 0)).a > 0; const int R = 1; float metS = 0, hitS = 0, wS = 0;
        for (int y = -R; y <= R; ++y) for (int x = -R; x <= R; ++x) { const int2 q = clamp(int2(px) + int2(x, y), 0, last); const float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue;
            float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq); const float wq = pow(saturate(dot(n, nq)), 8) * exp(-abs(gq.a - dist) / (0.02 * dist + 1)) + 1e-4; const float tq = t_b.Load(int3(q, 0)).a;
            metS += Met(sq) * wq; hitS += (tq > 0 ? 1 / tq : 0) * wq; wS += wq; }
        const float own = cover, met = wS > 0 ? metS / wS : 0.5;
        if (r_flags & REFL_RAWOUT) u_1[px] = wS > 0 ? (hitS > 0 ? min(wS / hitS, 65504.0) : 65504.0) : 0;
        float3 c = traced ? Limited(px, mine.rgb, last, 2) * r_sparse : 0; const float3 env = (r_flags & REFL_ENVMAP) ? t_envmap.Load(int3(px, 0)).xyz : 0;
        float w = ReflWeight((r_flags & REFL_W_GGX) ? 1u : 0u, m.x, m.y, dot(n, normalize(g_cameraPos - pos)), ReflGameEnvWeight(m.x, m.y, env), r_envGain);
        if ((r_flags & REFL_W_ENVSCALE) && env.y > 0.5 / 255) w = max(w * min(50 * env.z * env.z, 1), saturate(ReflGameEnvWeight(m.x, m.y, env) * r_envGain));
        u_0[px] = float4(c * w * own, own * saturate(met)); return;
    }
    int2 size = TracedSize(v), base = int2(px / r_ratio), best = base; float2 f = r_ratio > 1 ? frac(float2(px) / r_ratio) : 0;
    float3 sum = 0; float wSum = 0, wBest = 0, met = 0, like = 0;   // met: the share of the lobe that brought something (REFL_MISSKEEP)
    for (int j = 0; j < (r_ratio > 1 ? 4 : 1); ++j) {
        int2 o = int2(j & 1, j >> 1), q = min(base + o, size - 1);
        float4 gq = t_geo.Load(int3(q, 0)); if (gq.a <= 0) continue;
        float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq);
        float3 off = g_cameraPos + GbufViewDir(v, GeoPixel(q, gq)) * gq.a - pos;
        float same = exp(-abs(dot(n, off)) / (0.25 * length(off) + 0.001 * dist)) * pow(saturate(dot(n, nq)), 16) * exp(-abs(aq - alpha) / (0.3 * alpha + 0.01));
        float w = ((o.x ? f.x : 1 - f.x) * (o.y ? f.y : 1 - f.y) + 0.01) * same; like = max(like, same);
        if (w > wBest) { wBest = w; best = q; }
        sum += t_a.Load(int3(q, 0)).rgb * w; wSum += w;
        if (p_a & 2) { float4 r = t_c.Load(int3(q, 0)); sum += r.rgb * RareShare(q, size, nq, gq.a, r.a) * w; }   // (rare light: t_a is the trace without it)
        if (r_flags & REFL_MISSKEEP) met += ((p_a & 1) ? t_d.Load(int3(q, 0)).w : Met(sq)) * w;   // p_a 1: t_d holds this frame's moments
    }
    if (r_flags & REFL_RAWOUT) { const float tr = t_b.Load(int3(best, 0)).a; u_1[px] = wBest <= 0 || tr < 0 ? 0 : tr > 0 ? min(tr, 65504.0) : 65504.0; }   // (a ray that met nothing: the sky's distance)
    if (wSum < 1e-4) { u_0[px] = 0; return; }   // no traced pixel of this surface nearby: the game's cube map stays
    // REFL_NOGROUND: ground is not traced, so a ground pixel beside a traced top (the road beside a car's hood) finds only
    // that top's traced pixels, with next to no weight; normalised they would hand it the top's reflection whole
    float ground = (r_flags & REFL_NOGROUND) && n.z > r_groundZ ? saturate((like - 0.1) * 4) : 1;
    // REFL_SOFTGATE shows the traced term on pixels that were not traced themselves, so a pixel may find a single traced pixel at the far corner
    // of its four, with next to no weight; normalised, that one sample (as bright as r_clampLuma lets a ray be) would be handed over whole and
    // stand as a soft bright dot on dark metal. The term fades with the weight found.
    if (r_flags & (REFL_SOFTGATE | REFL_METAL)) ground *= saturate(2 * wSum);
    cover *= ground; if (cover <= 0) { u_0[px] = 0; return; }
    float3 c = sum / wSum; if ((r_flags & REFL_RAWOUT) && r_ratio == 1) c = Limited(px, c, size - 1, 1);
    if (r_flags & REFL_MISSKEEP) cover *= saturate(met / wSum);   // (the colour already is: a ray that met nothing brought 0)
    if (r_debug >= 2) {
        float4 gq = t_geo.Load(int3(best, 0)); float3 nq; float aq; uint sq; UnpackGeo(gq, nq, aq, sq);
        if (r_debug == 2) c = sq == SRC_SCREEN ? float3(0.1, 1, 0.1) : sq == SRC_SHADED ? float3(1, 0.1, 0.1) : sq == SRC_SKY_SCREEN ? float3(0.1, 1, 1) : float3(0.1, 0.1, 1);
        else if (r_debug == 3) c = aq / 0.35;
        else if (r_debug == 4) { float t = t_b.Load(int3(best, 0)).a; c = t > 0 ? float3(t, t, t) / 2000.0 : float3(0, 0, 1); }
        else if (r_debug == 5) c = t_c.Load(int3(best, 0)).a / max(1.0, float(r_historyMax));
        else if (r_debug == 6) c = max(t_b.Load(int3(best, 0)).rgb, 0);
    }
    if (r_flags & (REFL_W_VANILLA | REFL_W_GGX)) {
        float3 env = (r_flags & REFL_ENVMAP) ? t_envmap.Load(int3(px, 0)).xyz : 0;
        float w = ReflWeight((r_flags & REFL_W_GGX) ? 1u : 0u, m.x, m.y, dot(n, normalize(g_cameraPos - pos)), ReflGameEnvWeight(m.x, m.y, env), r_envGain);
        if ((r_flags & REFL_W_ENVSCALE) && env.y > 0.5 / 255) w = max(w * min(50 * env.z * env.z, 1), saturate(ReflGameEnvWeight(m.x, m.y, env) * r_envGain));
        // the colour: of what was traced, the share this surface shows. With REFL_MISSKEEP it is already scaled by the
        // share of rays that met something, so only the surface's own coverage goes in (not cover, which now has that share too)
        float own = (r_flags & REFL_MISSKEEP) ? Cover(mg, dist) * ground : cover;
        c *= r_debug >= 1 ? own : w * own;   // (the debug views go out unweighted)
    }
    u_0[px] = float4(c, cover);
}
