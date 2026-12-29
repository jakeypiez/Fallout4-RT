// The guide textures DLSS Ray Reconstruction wants, made from the game's G-buffer as it is (F4RHI_DLSS_RR;
// docs\port\dlss_rr.md section 2, G-buffer contents from docs\port\lighting_ggx.md 2.2). One compute dispatch over the
// rendered rectangle. cs_6_0, no ray tracing.
//
//   in   t0 target 26  albedo, gamma-encoded in the file's sense: an sRGB view hands it over linear (else GUIDE_ALBEDO_GAMMA)
//        t1 target 27  normal: view space, two channels, Lambert azimuthal equal-area
//        t2 target 30  x gloss g, y specular strength s, w material id / 255 (1: hair, whose xyz is a direction instead)
//        t3 depth      the game's (not reversed, 1 = sky)
//   out  u0 diffuse albedo, linear (sky 0.5)                                   R10G10B10A2_UNORM
//        u1 specular albedo: reflectance of the lobe toward the viewer (sky 0)   R10G10B10A2_UNORM
//        u2 xyz normal in world space, w linear roughness (sky 0)              R16G16B16A16_FLOAT
//
// The game stores no roughness and no specular colour. They are derived with the mapping the GGX work settled on
// (lighting_ggx.md section 3), which is also what the vanilla Blinn-Phong lobe looks like at normal incidence:
//   exponent p = 2^(10 g + 1);  GGX alpha = max(sqrt(2 / (p + 2)), 0.03);  roughness = sqrt(alpha);  F0 = 0.2 s
// and the specular albedo is NVIDIA's fit of the environment BRDF for that F0 and alpha (RR integration guide, appendix).
cbuffer GuideCb : register(b0)
{
    row_major float4x4 g_clipToWorld;   // (ndc x, ndc y, depth, 1) -> scene space, column vectors (rtp::Constants::clipToWorld)
    row_major float4x4 g_viewToWorld;   // rotation: view space of target 27 -> scene space
    float3 g_cameraPos; uint g_flags;
    float2 g_size; float2 g_invSize;
    float g_headroom; float3 g_pad0; float4 g_metal;   // GUIDE_TO_LINEAR / _TO_DISPLAY: the signal level (1 = paper white) that still passes; 0 or 1: the old pair (F4RHI_DLSS_RR_HEADROOM). g_pad0: x knee, y knee given (F4RHI_DLSS_RR_KNEE), z firefly limit k (F4RHI_DLSS_RR_FIREFLY)
};
#include "../lighting/metal.hlsli"   // g_metal: its knobs (F4RHI_METAL)
#define GUIDE_ALBEDO_GAMMA 1u   // t0 is read through a plain UNORM view: pow 2.2 here
#define GUIDE_WATER       16u   // material ids 2 and 3 (water, water with ripples; DeferredComposite writes them): the G-buffer holds the bed, so the surface is described here instead: level, roughness 0.15, F0 0.02
#define GUIDE_NO_CAMERA    2u   // no matrices this frame: normals stay in view space, n.v is taken against the view axis
// The same shader does two small jobs for a colour that is already tone-mapped where the upscaler sits (the game's is):
// Ray Reconstruction needs linear light, so t0 -> u0 through an invertible stand-in for "tone mapping undone" before it,
// and back after it. The pair cancels exactly, so the picture's look is the game's; only the model sees the other space.
#define GUIDE_TO_LINEAR    4u   // u0 = x / (1 - x), x = min(t0, 0.996)^2.2
#define GUIDE_HUE         32u   // with the two: one factor for the three channels (see ToLinear; F4RHI_DLSS_RR_HUE)
#define GUIDE_TO_DISPLAY   8u   // u0 = (t0 / (1 + t0))^(1 / 2.2)

Texture2D<float4> t_albedo   : register(t0);
Texture2D<float2> t_normal   : register(t1);
Texture2D<float4> t_material : register(t2);
Texture2D<float>  t_depth    : register(t3);
RWTexture2D<float4> u_diffuse  : register(u0);
RWTexture2D<float4> u_specular : register(u1);
RWTexture2D<float4> u_normal   : register(u2);

// RR integration guide, appendix "Specular Albedo Calculation". alpha is roughness squared.
float3 EnvBRDFApprox2(float3 specularColor, float alpha, float nov)
{
    nov = abs(nov);
    float4 X = float4(1, nov, nov * nov, nov * nov * nov);
    float4 Y = float4(1, alpha, alpha * alpha, alpha * alpha * alpha);
    float2x2 M1 = float2x2(0.99044, -1.28514, 1.29678, -0.755907);
    float3x3 M2 = float3x3(1.0, 2.92338, 59.4188, 20.3225, -27.0302, 222.592, 121.563, 626.13, 316.627);
    float2x2 M3 = float2x2(0.0365463, 3.32707, 9.0632, -9.04756);
    float3x3 M4 = float3x3(1.0, 3.59685, -1.36772, 9.04401, -16.3174, 9.22949, 5.56589, 19.7886, -20.2123);
    float bias = dot(mul(M1, X.xy), Y.xy) * rcp(dot(mul(M2, X.xyw), Y.xyw));
    float scale = dot(mul(M3, X.xy), Y.xy) * rcp(dot(mul(M4, X.xzw), Y.xyw));
    bias *= saturate(specularColor.g * 50);   // no reflectance at all means no lobe
    return mad(specularColor, max(0, scale), max(0, bias));
}

// Tone-mapped signal -> the linear light the model is given (GUIDE_TO_LINEAR); the branch for GUIDE_TO_DISPLAY in main undoes it.
// HDR output: the tone map writes values above 1 (above paper white) and min(c, 0.996) cut them all off. With a headroom h the
// signal is divided by h before the clip and the linear value multiplied by h^2.2, so dark and middle values reach the model
// as before (x / (1 - x) ~ x for small x) and values up to 0.996 h survive the round trip.
// F4RHI_DLSS_RR_KNEE (g_pad0.y set, g_pad0.x the knee a in 0..1): linear = k c / (1 - a c), c = min(x / h, 0.996)^2.2. a = 1 is the old curve, a = 0 a plain
// power curve. x / (1 - x) makes a white pixel 113 (with headroom up to 836) against a paper white near 1; a smaller a bounds that ratio at 1 / (1 - 0.991 a).
// GUIDE_HUE: the curve above taken of each channel by itself changes the colour of what the model averages. Bounced light
// reaches a shaded wall as rare bright samples; in those the wall's strongest channel is near white, x / (1 - x) makes it
// many times what it was and the others not, and the mean comes out in that one channel: ochre paint turned orange and
// brick deep red (measured in the game on a wall whose samples average 0.45 0.33 0.11: shown as 0.90 0.32 0.05). With the
// flag all three are multiplied by the curve's factor for the pixel's luminance Y: linear = k c / (1 - a Y(c)), undone by
// c = l / (k + a Y(l)). The game's own curve bleaches the rare bright samples before they get here, so with the one factor alone
// saturated paint comes out paler than the original game shows it. The top 8 bits of g_flags are the share s (of 255) that each
// channel still has of its own: linear = k c / (1 - a ((1 - s) Y(c) + s c)), undone below in closed form. Exact both ways as before, so a surface without noise is unchanged; shade is as bright as before.
static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
float3 ToLinear(float3 c)
{
    if (g_flags & GUIDE_HUE) { const float h = max(g_headroom, 1), k = pow(h, 2.2), a = g_pad0.y > 0.5 ? g_pad0.x : 1, s = (g_flags >> 24) / 255.0; c = pow(min(c / h, 0.996), 2.2); return k * c / (1 - a * lerp(dot(c, kLuma).xxx, c, s)); }
    if (g_pad0.y > 0.5) { const float h = max(g_headroom, 1), k = pow(h, 2.2), a = g_pad0.x; c = pow(min(c / h, 0.996), 2.2); return k * c / (1 - a * c); }
    if (g_headroom > 1) { const float h = g_headroom, k = pow(h, 2.2); c = pow(min(c / h, 0.996), 2.2); return k * c / (1 - c); }
    c = pow(min(c, 0.996), 2.2); return c / (1 - c);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    if (g_flags & (GUIDE_TO_LINEAR | GUIDE_TO_DISPLAY)) {
        float3 c = max(t_albedo.Load(int3(px, 0)).rgb, 0);
        if (g_flags & GUIDE_TO_LINEAR) {
            c = ToLinear(c);
            // F4RHI_DLSS_RR_FIREFLY=<k> (g_pad0.z; 0: off). The traced passes hand the model one-ray estimates: on a surface that is almost wholly in a lamp's
            // shadow one pixel in a hundred carries the whole unshadowed light, alone among dark neighbours, and the model leaves some of them standing as
            // single bright pixels. A pixel brighter than k times the brightest of its eight neighbours is brought down to that. Lines and edges have a
            // neighbour of their own brightness and pass; the sky is left alone.
            float l = dot(c, float3(0.2126, 0.7152, 0.0722));
            if (g_pad0.z > 0 && l > 0.02 && t_depth.Load(int3(px, 0)) < 0.99999) {
                float m = 0; int2 top = int2(g_size) - 1;
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) { if (dx == 0 && dy == 0) continue;
                    m = max(m, dot(ToLinear(max(t_albedo.Load(int3(clamp(int2(px) + int2(dx, dy), 0, top), 0)).rgb, 0)), float3(0.2126, 0.7152, 0.0722))); }
                float lim = max(g_pad0.z * m, 0.02); if (l > lim) c *= lim / l;
            }
        } else {
            if (g_flags & GUIDE_HUE) { const float h = max(g_headroom, 1), k = pow(h, 2.2), a = g_pad0.y > 0.5 ? g_pad0.x : 1, s = (g_flags >> 24) / 255.0;
                const float3 q = 1 / (k + a * s * c); const float S = dot(c * q, kLuma), y = S / (1 + a * (1 - s) * S); c = h * pow(c * q * (1 - a * (1 - s) * y), 1 / 2.2); }
            else if (g_pad0.y > 0.5) { const float h = max(g_headroom, 1), k = pow(h, 2.2), a = g_pad0.x; c = c / (k + a * c); c = h * pow(c, 1 / 2.2); }
            else if (g_headroom > 1) { const float h = g_headroom, k = pow(h, 2.2); c /= k; c = h * pow(c / (1 + c), 1 / 2.2); }
            else c = pow(c / (1 + c), 1 / 2.2);
            // F4RHI_DITHER (g_cameraPos.x: the step of the picture that is shown, 1 / 255 without HDR output, else 0; y: u0 is R11G11B10_FLOAT; z: 0..1, another number each frame;
            // all 0: off). A dark smooth surface (haze in shade) spans a few of the 255 steps: it came out as contour lines, at another place in each channel.
            // Less than one step of fine noise before the rounding turns each line into a gradual change; the mean stays what it was.
            if (g_cameraPos.x > 0 || g_cameraPos.y > 0) {
                const float2 at = float2(px) + g_cameraPos.z * float2(397, 211);
                const float3 n = frac(52.9829189 * frac(float3(dot(at, float2(0.06711056, 0.00583715)), dot(at + float2(47, 17), float2(0.06711056, 0.00583715)), dot(at + float2(19, 71), float2(0.06711056, 0.00583715)))));
                c += (n - 0.5) * min(g_cameraPos.x, 2 * c);
                if (g_cameraPos.y > 0) c += frac(n * 7 + n.zxy * 3) * exp2(floor(log2(max(c, 1e-4)))) / float3(64, 64, 32);   // that format keeps 6, 6 and 5 bits below the leading one and cuts the rest off
                c = max(c, 0);
            }
        }
        u_diffuse[px] = float4(c, 1); return;
    }
    if (t_depth.Load(int3(px, 0)) >= 0.99999) { u_diffuse[px] = float4(0.5, 0.5, 0.5, 1); u_specular[px] = float4(0, 0, 0, 1); u_normal[px] = 0; return; }

    const float4 stored = t_albedo.Load(int3(px, 0)); float3 albedo = stored.rgb;
    if (g_flags & GUIDE_ALBEDO_GAMMA) albedo = pow(albedo, 2.2);

    const float material = t_material.Load(int3(px, 0)).w * 255; const bool water = (g_flags & GUIDE_WATER) && abs(material - 2.5) < 0.75;
    float2 e = t_normal.Load(int3(px, 0)) * 4 - 2; float f = dot(e, e);
    float3 nView = float3(e * sqrt(saturate(1 - f / 4)), f / 2 - 1);   // facing the camera: z = -1
    float3 n = nView; float nov = -nView.z;
    if (!(g_flags & GUIDE_NO_CAMERA)) {
        n = normalize(mul((float3x3)g_viewToWorld, nView)); if (water) n = float3(0, 0, 1);
        float2 ndc = float2((px.x + 0.5) * g_invSize.x * 2 - 1, 1 - (px.y + 0.5) * g_invSize.y * 2);
        float4 far = mul(g_clipToWorld, float4(ndc, 1, 1));
        nov = dot(n, -normalize(far.xyz / far.w - g_cameraPos));
    }

    float4 m = t_material.Load(int3(px, 0));
    float gloss = m.x, strength = m.y;
    if (abs(m.w * 255 - 1) < 0.25) { gloss = 0.35; strength = 0.23; }   // hair: the channels hold a direction; a plain dielectric of middling gloss stands in
    float alpha = max(sqrt(2 / (exp2(10 * gloss + 1) + 2)), 0.03);
    float f0 = 0.2 * strength;
    if (water) { alpha = 0.03; f0 = 0.02; }

    // bare metal: as the composite draws it (df_composite.hlsl), little of its own colour and a strong reflection in that colour
    const MetalPixel metal = MetalOf(float4(albedo, stored.a), strength, g_metal);
    const float3 mirrored = lerp(f0.xxx, max(metal.f0, f0) * metal.tint, metal.amount);
    u_diffuse[px] = float4(albedo * MetalKept(metal, g_metal), 1);
    u_specular[px] = float4(saturate(EnvBRDFApprox2(mirrored, alpha, nov)), 1);
    u_normal[px] = float4(n, sqrt(alpha));
}
