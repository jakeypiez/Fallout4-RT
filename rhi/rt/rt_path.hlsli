// Path tracing: the light's way on from a ray's first hit (g_pathBounces; F4RHI_RTQUALITY=path; docs\port\rt_path.md).
//
// The camera's own surface comes from the game's G-buffer, its direct light from the sun's and the lamps' passes. The
// indirect light sends a ray from there (rt_gi.hlsl, rt_restir_gi.hlsl), and so do the reflections (rt_reflect.hlsl).
// Without this file's part such a hit gets its direct light and, for every further bounce, a stand-in: last frame's
// indirect light where the hit happens to be on screen, a radiance cache, or a share of the game's ambient. With it the
// path simply goes on, from surface to surface: at each one the glow, the sun and one lamp, each with a shadow ray, then
// one more cosine-distributed ray. Nothing comes from the screen or from an earlier frame, so the light does not depend
// on where the camera looks and follows a change at once.
//
// Which bounce is which: the ray from the camera's surface ends at bounce 1 (Shade() lights it); PathLight() adds bounces
// 2 .. g_pathBounces, and what of the game's ambient the path meets where it leaves the scene.
#ifndef RT_PATH_HLSLI
#define RT_PATH_HLSLI
#include "rt_common.hlsli"

// The colour a surface gives the light it throws back. F4RHI_GI_COLOUR: with less than 100 % the surface's colour is drawn
// towards the grey of the same luminance, so that a sunlit red wall lights the street as brightly as before but less red. The
// constant is the grey's share, 0 (as given by whoever does not know of it): the surface's own colour.
#define g_bounceGrey g_pad2
float3 Thrown(float3 albedo) { return lerp(albedo, Luma(albedo).xxx, saturate(g_bounceGrey)); }
// The same switch for the colour of the sunlight itself. The game lights whatever the sun does not reach with its ambient
// alone, outdoors a blue sky; bounced sunlight is as bright there and white, and orange-brown paint which the original shows
// as mustard yellow turns orange (measured at one wall by day: green / red 0.58 in the original, 0.37 with white light,
// 0.59 with the ambient's colour). So the sun's part of the light at a hit goes from the sun's colour towards that of the
// game's ambient from the hit's direction, at the same luminance (light that has that colour already stays as it is: this
// is applied at every bounce). share: how much of the light is the sun's, 0..1. Lamps, fires and glowing things keep theirs.
float3 SunTint(float3 light, float share, float3 d)
{
    float3 sky = Sky(d); float ls = Luma(sky);
    if (g_bounceGrey <= 0 || share <= 0 || ls <= 1e-5) return light;
    return lerp(light, sky * (Luma(light) / ls), saturate(g_bounceGrey) * saturate(share));
}

#ifdef RT_LEAN
bool PathsOn() { return true; }
#else
bool PathsOn() { return g_pathBounces > 1; }
#endif

// Random numbers of bounce b (2, 3, ...): an independent hash, whatever the first ray uses (blue noise says nothing about a
// surface two hits away). They depend on px and k alone: ReSTIR lights a kept sample again from its seed.
float PathRand(uint2 px, uint k, uint b, uint dim) { return float(Pcg(px.x + Pcg(px.y + Pcg(k + Pcg(64u + b * 8u + dim)))) >> 8) * (1.0 / 16777216.0); }

// The light that arrives at a hit (at, normal n) by way of at least one more surface: the cosine-weighted mean of the
// incoming radiance there, one path's estimate. first: the share of light the hit itself throws back (Thrown); only the
// chance to go on depends on it, never the result's mean.
float3 PathLight(uint2 px, uint k, float3 at, float3 n, float3 first)
{
    float3 sum = 0, through = 1, o = at + n * g_rayBias;
    for (uint b = 2; b <= g_pathBounces; ++b) {
        // Russian roulette: a path that can bring little more ends here with a chance, and one that goes on counts for those
        // that did not, so the mean stays right. Bounce 2 was always traced at first, and was then a third of the whole trace's time,
        // most of it for hits on dark surfaces, which send back next to nothing of what it finds. With g_pathGo it is traced with
        // g_pathGo times the chance of the hit's own colour, but no less than one in four: the same light and as calm a picture under
        // Ray Reconstruction, 2.9 ms less of 20.5 in Diamond City, 2.1 of 16.9 in Concord's museum. The reflections do without
        // (rt_reflect.cpp): a mirror shows its noise.
        if (b > 2 || g_pathGo > 0) {
            float3 left = through * first; float go = max(left.r, max(left.g, left.b)); go = b > 2 ? clamp(go, 0.1, 0.95) : clamp(go * g_pathGo, 0.25, 1);
            if (PathRand(px, k, b, 0) >= go) break;
            through /= go;
        }
        float3 d = CosineSample(n, float2(PathRand(px, k, b, 1), PathRand(px, k, b, 2)));
        RtHit h;
        if (!Closest(o, d, 0, g_giRayLength, h)) { sum += through * Sky(d); break; }
        if (h.back && (g_flags & RT_FLAG_BACK_BLACK)) break;
        if (g_instances[h.inst].flags & RT_INST_NOGLOW) h.emissive = 0;   // (its light comes through LocalLights: rt_gi.hlsl, Shade)
        float3 p = o + d * h.t, from = p + h.normal * g_rayBias, light = 0, thrown = Thrown(h.albedo);
        if (g_flags & RT_FLAG_SUN) {
            float nl = dot(h.normal, g_toSun);
            if (nl > 0) light = SunTint(g_sunColor * nl * Visibility(from, SunSample(float2(PathRand(px, k, b, 3), PathRand(px, k, b, 4))), 0, g_shadowRayLength), 1, d);
        }
        light += LocalLights(p, h.normal, from, PathRand(px, k, b, 5), PathRand(px, k, b, 6));
        sum += through * (h.emissive + thrown * light);
        through *= thrown; o = from; n = h.normal;
    }
    return sum * g_pathGain;
}
#endif
