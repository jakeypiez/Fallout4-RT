// Metal out of a G-buffer that has no channel for it (F4RHI_METAL; rhi/materials/metalrules.h decides which materials may be metal and marks them in the albedo
// target's alpha, their light from behind, which metal has none of). A marked material still has rust, paint, wood and dirt on it: which of its pixels are bare
// metal is read here from what is drawn there: does it shine, has it a colour of its own, is it pale (bare metal is painted dark in this game). Without marks nothing changes.
#ifndef METAL_HLSLI
#define METAL_HLSLI
// knobs (pixel shader b11 row 1, N11_SetTuning 4 .. 7; the guides get the same four): x how much of the change is made (0: none, 1: all), y share of its own colour
// that bare metal keeps under diffuse light (what it would mirror of its surroundings and nothing here traces), z reflectance of bare metal head-on, w ceiling of the gain
struct MetalPixel { float amount; float f0; float3 tint; };   // amount 0..1; tint: the colour of what it reflects

float MetalMark(float alpha) { float k = floor(alpha * 255.0 + 0.5) - 224.0; return k >= 0.0 && k < 12.0 ? k : -1.0; }

MetalPixel MetalOf(float4 albedo, float strength, float4 knobs)   // albedo as its sRGB view gives it (linear)
{
    MetalPixel p; p.amount = 0.0; p.f0 = 0.0; p.tint = 1.0;
    float mark = MetalMark(albedo.w);
    if (mark < 0.0 || knobs.x <= 0.0) return p;
    float kind = floor(mark * 0.25), step4 = mark - kind * 4.0;                       // kind 0 plain, 1 tinted (copper, bronze, brass, gold), 2 polished
    float told = step4 < 0.5 ? 0.25 : step4 < 1.5 ? 0.5 : step4 < 2.5 ? 1.0 : 1.5;    // how strongly the material is told to shine; the target holds that times the texture
    float3 c = pow(saturate(albedo.xyz), 1.0 / 2.2);
    float hi = max(c.x, max(c.y, c.z)), lo = min(c.x, min(c.y, c.z));
    float shine = smoothstep(0.05, 0.35, strength / told);
    // a colour of its own: rust from a quarter of full saturation on, yellow from a third; blue, green and pink are paint from an eighth on, unless it is dark (blued steel)
    float orange = c.x >= c.y && c.y >= c.z ? 1.0 - smoothstep(0.54, 0.80, (c.y - c.z) / max(c.x - c.z, 1e-3)) : 0.0;
    float cool = smoothstep(0.1, 0.4, max(c.y - c.x, c.z - c.y) / max(hi - lo, 1e-3)) * smoothstep(0.24, 0.38, hi);
    float from = lerp(lerp(0.35, 0.25, orange), 0.12, cool), coloured = smoothstep(from, from + lerp(0.25, 0.13, cool), (hi - lo) / (hi + 0.04));
    float pale = smoothstep(0.50, 0.68, hi) * (kind == 1.0 ? 1.0 - coloured : 1.0);      // (light copper is copper)
    p.amount = saturate(knobs.x) * shine * (kind == 1.0 ? 1.0 : 1.0 - coloured) * (kind == 2.0 ? 1.0 : 1.0 - pale);
    p.f0 = saturate(knobs.z * (kind == 2.0 ? 1.25 : 1.0));
    p.tint = lerp(1.0, c / max(hi, 1e-3), kind == 1.0 ? 1.0 : 0.5);
    return p;
}
float MetalKept(MetalPixel p, float4 knobs) { return 1.0 - p.amount * (1.0 - saturate(knobs.y)); }   // of its diffuse colour
#endif
