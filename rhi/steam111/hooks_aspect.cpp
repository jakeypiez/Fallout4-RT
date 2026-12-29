// Fallout 4 Steam 1.11.240.0 UI aspect-ratio & flat-glass projection hooks.
//
// Two separate engine bugs cause faint translucent menu/HUD glass backgrounds
// (HUDGlassFlat*.nif rendered by Interface3D onto an offscreen RT) to bleed past
// or drift from their 2D Scaleform brackets on non-exact aspect ratios such as
// 3024x1898 (aspect 1.5933 vs 1.6000):
//
// 1. Bethesda checks `fabsf(1.6f - width/height) <= 0.0001f` at 12 sites (and omits
//    the 16:10 branch entirely in ContainerMenu at 0x00A53FB0). Any display even a
//    few pixels off exact 16:10 falls back to the 16:9 HUDGlassFlat.nif mesh,
//    stretching glass backgrounds ~11.6% horizontally.
//
// 2. Even with HUDGlassFlat16x10.nif selected, the NIF quad has fixed baked extents
//    (±118.9375 x ±74.4375 at Y=350) while Interface3D's UI Camera (Native) computes
//    its frustum from the display aspect (`halfW_cam = 350 * tan(12 deg) * W/H`).
//    At 3024x1898, `halfW_cam = 118.530` vs `halfW_mesh = 118.9375` (+0.344%), which
//    still pushes HUD elements near the left/right edges (e.g. top-left Quest /
//    Vault Boy box) several physical pixels past their brackets. Fitting the dedicated
//    flat-glass renderer's camera frustum directly to `±halfW_mesh / distY` and
//    `±halfH_mesh / distY` maps HUDGlassFlat UV [0,1]x[0,1] 1:1 onto NDC [-1,1]x[-1,1]
//    for any display resolution and aspect ratio.
#include "f4rt_common.h"
#include <atomic>
#include <cmath>

namespace {
constexpr float kVanillaEps   = 0.0001f;
constexpr float kNear16x10Eps = 0.085f; // covers 1.515..1.685 (16:10 & Retina ~16:10; clear of 4:3 and 16:9)

constexpr float kFlatHalfH    = 74.4375f;  // HUDGlassFlat:0 Z extent in all 4 vanilla NIFs
constexpr float kFlatHalfW169 = 132.2500f; // HUDGlassFlat.nif
constexpr float kFlatHalfW160 = 118.9375f; // HUDGlassFlat16x10.nif
constexpr float kFlatHalfWUW  = 180.0000f; // HUDGlassFlatUW.nif
constexpr float kFlatHalfWSUW = 274.0000f; // HUDGlassFlatSUW.nif

std::atomic<bool> g_loggedAspect{false};
std::atomic<uint32_t> g_loggedFitMask{0};

float CurrentDisplayAspect(uint32_t* outW = nullptr, uint32_t* outH = nullptr) {
    const uint32_t w = *reinterpret_cast<const uint32_t*>(g_exe + 0x03D87218);
    const uint32_t h = *reinterpret_cast<const uint32_t*>(g_exe + 0x03D8721C);
    if (outW) *outW = w;
    if (outH) *outH = h;
    return h ? static_cast<float>(w) / static_cast<float>(h) : (16.0f / 9.0f);
}

void LogAspectOnce(float diff) {
    if (!g_loggedAspect.load(std::memory_order_relaxed) && !g_loggedAspect.exchange(true) && g_log) {
        uint32_t w = 0, h = 0;
        const float aspect = CurrentDisplayAspect(&w, &h);
        g_log("UI aspect: near-16:10 display (%ux%u, aspect %.4f, delta %.4f) -> using 16:10 menu glass and layout",
              w, h, aspect, diff);
    }
}

void ClampDiff(float& diff) {
    if (diff > kVanillaEps && diff <= kNear16x10Eps) {
        LogAspectOnce(diff);
        diff = 0.0f;
    }
}

void Mid_ClampXmm0(safetyhook::Context& ctx) { ClampDiff(ctx.xmm0.f32[0]); }
void Mid_ClampXmm1(safetyhook::Context& ctx) { ClampDiff(ctx.xmm1.f32[0]); }
void Mid_ClampXmm2(safetyhook::Context& ctx) { ClampDiff(ctx.xmm2.f32[0]); }

void Mid_ScaleformViewportEps(safetyhook::Context& ctx) {
    // At 0x01B1BBCE (after `movss xmm5, [0.0001f]`): widen epsilon in xmm5 for both SafeZone X & Y checks.
    ctx.xmm5.f32[0] = kNear16x10Eps;
}

void Mid_ContainerGlass16x10(safetyhook::Context& ctx) {
    // At 0x00A54004: ContainerMenu only checks >=3.0 (SUW) and >=2.0 (UW), omitting 16:10.
    // On near-16:10 displays, substitute sFlatModelNif16x10 ("Interface/Objects/HUDGlassFlat16x10.nif").
    const float aspect = CurrentDisplayAspect();
    const float diff = fabsf(1.6f - aspect);
    if (diff <= kNear16x10Eps) {
        const uintptr_t nif16x10 = *reinterpret_cast<const uintptr_t*>(g_exe + 0x02F2B6F8);
        if (nif16x10) {
            ctx.rcx = nif16x10;
            if (diff > kVanillaEps) LogAspectOnce(diff);
        }
    }
}

float FlatGlassHalfWForAspect(float aspect) {
    if (fabsf(1.6f - aspect) <= kNear16x10Eps) return kFlatHalfW160;
    if (aspect >= 3.0f) return kFlatHalfWSUW;
    if (aspect >= 2.0f) return kFlatHalfWUW;
    return kFlatHalfW169;
}

void FitCameraFrustum(void* cam, float halfW, float halfH, float distY, float* oldR, float* oldT) {
    if (!cam) return;
    auto* c = reinterpret_cast<uint8_t*>(cam);
    float* frustum = reinterpret_cast<float*>(c + 0x160); // [0]=left, [1]=right, [2]=top, [3]=bottom
    if (oldR) *oldR = frustum[1];
    if (oldT) *oldT = frustum[2];
    const float r = halfW / distY;
    const float t = halfH / distY;
    frustum[0] = -r;
    frustum[1] = +r;
    frustum[2] = +t;
    frustum[3] = -t;

    // Rebuild NiCamera world/cached transforms via NiAVObject::Update (0x016C8570), matching CreateCamera.
    alignas(8) uint8_t updateData[24] = {};
    using FnUpdate = void(__fastcall*)(void*, void*);
    reinterpret_cast<FnUpdate>(g_exe + 0x016C8570)(cam, updateData);
}

void FitFlatGlassRenderer(void* renderer, float distY, uint32_t bit, const char* tag) {
    if (!renderer) return;
    if (!(distY > 1.0f)) distY = 350.0f;
    uint32_t w = 0, h = 0;
    const float aspect = CurrentDisplayAspect(&w, &h);
    const float halfW = FlatGlassHalfWForAspect(aspect);
    const float halfH = kFlatHalfH;

    auto* r = reinterpret_cast<uint8_t*>(renderer);
    void* camNative    = *reinterpret_cast<void**>(r + 0x1B0);
    void* camNativeFar = *reinterpret_cast<void**>(r + 0x1B8);

    float oldR = 0.0f, oldT = 0.0f;
    FitCameraFrustum(camNative,    halfW, halfH, distY, &oldR, &oldT);
    FitCameraFrustum(camNativeFar, halfW, halfH, distY, nullptr, nullptr);

    if (g_log && (g_loggedFitMask.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
        g_log("UI glass fit [%s]: %ux%u (aspect %.4f) mesh=%.4fx%.4f distY=%.1f frustum R %.6f->%.6f T %.6f->%.6f",
              tag, w, h, aspect, halfW, halfH, distY, oldR, halfW / distY, oldT, halfH / distY);
    }
}

float NodeTranslateY(uintptr_t nodeAddr) {
    if (!nodeAddr) return 350.0f;
    return *reinterpret_cast<const float*>(nodeAddr + 0x64);
}

void Mid_FitFlatScreen   (safetyhook::Context& ctx) { FitFlatGlassRenderer(reinterpret_cast<void*>(ctx.rbx), NodeTranslateY(ctx.rsi), 1u << 0, "FlatScreen"); }
void Mid_FitFlatScreenUpd(safetyhook::Context& ctx) { FitFlatGlassRenderer(reinterpret_cast<void*>(ctx.rbx), NodeTranslateY(ctx.rsi), 1u << 1, "FlatScreenUpd"); }
void Mid_FitHudScreen    (safetyhook::Context& ctx) { FitFlatGlassRenderer(reinterpret_cast<void*>(ctx.rbx), NodeTranslateY(ctx.rsi), 1u << 2, "HudScreen"); }
void Mid_FitHudScreenUpd (safetyhook::Context& ctx) { FitFlatGlassRenderer(reinterpret_cast<void*>(ctx.rbx), NodeTranslateY(ctx.rsi), 1u << 3, "HudScreenUpd"); }
void Mid_FitScopeMenu    (safetyhook::Context& ctx) { FitFlatGlassRenderer(reinterpret_cast<void*>(ctx.r14), NodeTranslateY(ctx.rbx), 1u << 4, "ScopeMenu"); }
void Mid_FitContainerMenu(safetyhook::Context& ctx) {
    const float distY = *reinterpret_cast<const float*>(g_exe + 0x02F2C660); // fUIHUDGlass_TranslateY (350.0f)
    FitFlatGlassRenderer(reinterpret_cast<void*>(ctx.rbx), distY, 1u << 5, "ContainerMenu");
}
} // namespace

void InstallAspectHooks() {
    const uint8_t sigFlat[]      = { 0x0F, 0x2F, 0x0D, 0xDC, 0x10, 0xAC, 0x01 };
    const uint8_t sigHud[]       = { 0x0F, 0x2F, 0x0D, 0x5C, 0x05, 0xAC, 0x01 };
    const uint8_t sigScope[]     = { 0x0F, 0x2F, 0x0D, 0x61, 0xEA, 0x96, 0x01 };
    const uint8_t sigWorkGlass[] = { 0x0F, 0x2F, 0x15, 0xC1, 0x61, 0x93, 0x01 };
    const uint8_t sigWorkScale[] = { 0x0F, 0x2F, 0x15, 0x8E, 0x0B, 0x94, 0x01 };
    const uint8_t sigMainMenu[]  = { 0x0F, 0x2F, 0x15, 0x76, 0x85, 0x96, 0x01 };
    const uint8_t sigLevelUp[]   = { 0x0F, 0x2F, 0x0D, 0xF7, 0x29, 0x9F, 0x01 };
    const uint8_t sigFader[]     = { 0x0F, 0x2F, 0x05, 0xB1, 0x59, 0x42, 0x01 };
    const uint8_t sigPaGeom[]    = { 0x0F, 0x2F, 0x0D, 0x86, 0x81, 0x41, 0x01 };
    const uint8_t sigSafeX[]     = { 0x0F, 0x2F, 0x05, 0x6D, 0xF8, 0x94, 0x00 };
    const uint8_t sigSafeY[]     = { 0x0F, 0x2F, 0x05, 0xFD, 0xF7, 0x94, 0x00 };
    const uint8_t sigSfVp[]      = { 0xF3, 0x0F, 0x5E, 0xE2, 0xF3, 0x0F, 0x10, 0x15, 0x36, 0xAA, 0x94, 0x00 };
    const uint8_t sigContNif[]   = { 0x4C, 0x8D, 0x44, 0x24, 0x48, 0x48, 0x8D, 0x54, 0x24, 0x40 };

    const uint8_t sigFitFlat[]   = { 0x4C, 0x8B, 0x0D, 0xDA, 0x18, 0x58, 0x02 };
    const uint8_t sigFitFlatU[]  = { 0x4C, 0x8B, 0x0D, 0xE9, 0x15, 0x58, 0x02 };
    const uint8_t sigFitHud[]    = { 0x4C, 0x8B, 0x0D, 0x5A, 0x0D, 0x58, 0x02 };
    const uint8_t sigFitHudU[]   = { 0x4C, 0x8B, 0x0D, 0x59, 0x0A, 0x58, 0x02 };
    const uint8_t sigFitScope[]  = { 0x33, 0xD2, 0x41, 0xC6, 0x46, 0x53, 0x01 };
    const uint8_t sigFitCont[]   = { 0x48, 0x8B, 0xD6, 0x48, 0x8B, 0xCB };

    AddMidHook(0x009A9DCD, sigFlat,      sizeof(sigFlat),      Mid_ClampXmm1,            "Aspect16x10::FlatScreen");
    AddMidHook(0x009AA94D, sigHud,       sizeof(sigHud),       Mid_ClampXmm1,            "Aspect16x10::HudScreen");
    AddMidHook(0x00AFC448, sigScope,     sizeof(sigScope),     Mid_ClampXmm1,            "Aspect16x10::ScopeMenu");
    AddMidHook(0x00B34CE8, sigWorkGlass, sizeof(sigWorkGlass), Mid_ClampXmm2,            "Aspect16x10::WorkshopGlass");
    AddMidHook(0x00B2A31B, sigWorkScale, sizeof(sigWorkScale), Mid_ClampXmm2,            "Aspect16x10::WorkshopScale");
    AddMidHook(0x00B02933, sigMainMenu,  sizeof(sigMainMenu),  Mid_ClampXmm2,            "Aspect16x10::MainMenu");
    AddMidHook(0x00A784B2, sigLevelUp,   sizeof(sigLevelUp),   Mid_ClampXmm1,            "Aspect16x10::LevelUp");
    AddMidHook(0x010454F8, sigFader,     sizeof(sigFader),     Mid_ClampXmm0,            "Aspect16x10::FaderMenu");
    AddMidHook(0x01052D23, sigPaGeom,    sizeof(sigPaGeom),    Mid_ClampXmm1,            "Aspect16x10::PowerArmor");
    AddMidHook(0x01B1B63C, sigSafeX,     sizeof(sigSafeX),     Mid_ClampXmm0,            "Aspect16x10::SafeZoneX");
    AddMidHook(0x01B1B6AC, sigSafeY,     sizeof(sigSafeY),     Mid_ClampXmm0,            "Aspect16x10::SafeZoneY");
    AddMidHook(0x01B1BBCE, sigSfVp,      sizeof(sigSfVp),      Mid_ScaleformViewportEps, "Aspect16x10::ScaleformVp");
    AddMidHook(0x00A54004, sigContNif,   sizeof(sigContNif),   Mid_ContainerGlass16x10,  "Aspect16x10::ContainerGlass");

    AddMidHook(0x009A9E8F, sigFitFlat,   sizeof(sigFitFlat),   Mid_FitFlatScreen,        "AspectFit::FlatScreen");
    AddMidHook(0x009AA180, sigFitFlatU,  sizeof(sigFitFlatU),  Mid_FitFlatScreenUpd,     "AspectFit::FlatScreenUpd");
    AddMidHook(0x009AAA0F, sigFitHud,    sizeof(sigFitHud),    Mid_FitHudScreen,         "AspectFit::HudScreen");
    AddMidHook(0x009AAD10, sigFitHudU,   sizeof(sigFitHudU),   Mid_FitHudScreenUpd,      "AspectFit::HudScreenUpd");
    AddMidHook(0x00AFC4F8, sigFitScope,  sizeof(sigFitScope),  Mid_FitScopeMenu,         "AspectFit::ScopeMenu");
    AddMidHook(0x00A54060, sigFitCont,   sizeof(sigFitCont),   Mid_FitContainerMenu,     "AspectFit::ContainerMenu");
}
