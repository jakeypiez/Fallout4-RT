// Step 4: Core Ray-Tracing Scene, Sun Shadows, GI/AO, Local Light Shadows, God Rays, & LOD Hooks
// Target: Fallout 4 Steam 1.11.240.0
#include "f4rt_common.h"

// ---- f4rhi.dll exports ----------------------------------------------------------------------------------------------
using FnGeometryLife   = void(__cdecl*)(void* geometry, int born);
using FnGeometry       = void(__cdecl*)(void* accumulator, void* geometry, void* mainAccumulator, unsigned int renderMode, int mergeInstanced, unsigned int hintMask);
using FnMergeShape     = void(__cdecl*)(void* shape, const void* vertices, unsigned int vertexSize, unsigned __int64 desc, unsigned int totalVerts,
                                        const void* indices, unsigned int totalIndices, const void* shapeIds, unsigned int alignment,
                                        const void* shapeDatas, unsigned int shapeCount, unsigned int lod0Tris);
using FnLodDistances   = void(__cdecl*)(float* settings);
using FnCullMark       = void(__cdecl*)(unsigned int what);
using FnSunShadows     = int(__cdecl*)(int stage, void* rendererData, void* renderTargetManager, int secondTarget);
using FnSunGodrays     = int(__cdecl*)(int stage, void* a, void* b);
using FnAmbient        = int(__cdecl*)(int stage, void* rendererData, void* renderTargetManager, int secondTarget);
using FnLightShadows   = int(__cdecl*)(int stage, void* light, unsigned int technique, void* rendererData, void* renderTargetManager, int secondTarget);

static FnGeometryLife g_f4GeomLife     = nullptr;
static FnGeometry     g_f4Geometry     = nullptr;
static FnMergeShape   g_f4MergeShape   = nullptr;
static FnLodDistances g_f4LodDistances = nullptr;
static FnCullMark     g_f4CullMark     = nullptr;
static FnSunShadows   g_f4SunShadows   = nullptr;
static FnSunGodrays   g_f4SunGodrays   = nullptr;
static FnAmbient      g_f4Ambient      = nullptr;
static FnLightShadows g_f4LightShadows = nullptr;

// ---- Fallout 4 1.11.240.0 engine helper calls -----------------------------------------------------------------------
static inline void* CallGetRTTI(void* obj) {
    using Fn = void*(__fastcall*)(void*);
    void** vtbl = *reinterpret_cast<void***>(obj);
    return reinterpret_cast<Fn>(vtbl[2])(obj); // +0x10
}
static inline void* CallIsBSMergeInstancedTriShape(void* geom) {
    using Fn = void*(__fastcall*)(void*);
    void** vtbl = *reinterpret_cast<void***>(geom);
    return reinterpret_cast<Fn>(vtbl[0x1F8 / 8])(geom); // +0x1F8
}
static inline bool CallShadowIsSpot(void* shadow) {
    using Fn = bool(__fastcall*)(void*);
    void** vtbl = *reinterpret_cast<void***>(shadow);
    return reinterpret_cast<Fn>(vtbl[0x28 / 8])(shadow); // +0x28
}
static inline bool CallQIsGodrayEmitter(void* shadow) {
    using Fn = bool(__fastcall*)(void*);
    return reinterpret_cast<Fn>(g_exe + 0x0224F780)(shadow);
}
static inline float CallQGodrayIntensity(void* shadow) {
    using Fn = float(__fastcall*)(void*);
    return reinterpret_cast<Fn>(g_exe + 0x0224F7A0)(shadow);
}
static inline void CallQueueLensFlare(void* light) {
    using Fn = void(__fastcall*)(void*);
    reinterpret_cast<Fn>(g_exe + 0x021FC050)(light);
}
static inline void CallRendererFlush() {
    using Fn = void(__fastcall*)(void*);
    reinterpret_cast<Fn>(g_exe + 0x01818640)(Fo4Renderer());
}
static inline void CallBatchEndPass() {
    using Fn = void(__fastcall*)();
    reinterpret_cast<Fn>(g_exe + 0x0221FF80)();
}
static inline void CallAccClearPasses(void* acc, bool force) {
    using Fn = void(__fastcall*)(void*, bool);
    reinterpret_cast<Fn>(g_exe + 0x021D6DE0)(acc, force);
}
static inline void CallAccSetShadowLight(void* acc, void* light) {
    using Fn = void(__fastcall*)(void*, void*);
    reinterpret_cast<Fn>(g_exe + 0x021D7040)(acc, light);
}

static void DropSunCascadePasses(void* shadowLight) {
    if (!shadowLight) return;
    const auto* base = reinterpret_cast<const uint8_t*>(shadowLight);
    uint32_t count = *reinterpret_cast<const uint32_t*>(base + 0x190);
    const uint8_t* maps = *reinterpret_cast<const uint8_t* const*>(base + 0x198);
    if (!maps) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* cascade = maps + static_cast<size_t>(i) * 0xF0;
        void* acc = *reinterpret_cast<void* const*>(cascade + 0x48);
        if (acc) {
            CallAccClearPasses(acc, true);
            CallAccSetShadowLight(acc, nullptr);
        }
    }
}

// ---- 1. BSGeometry lifetime hooks (F4RHI_GeometryLife) --------------------------------------------------------------
static safetyhook::InlineHook g_hkGeomCtor1;
static safetyhook::InlineHook g_hkGeomCtor2;
static safetyhook::InlineHook g_hkGeomDtor;
static safetyhook::InlineHook g_hkGeomDtorDel;

static void* __fastcall Hook_BSGeometryCtor1(void* self) {
    void* r = g_hkGeomCtor1.call<void*>(self);
    if (g_f4GeomLife) g_f4GeomLife(self, 1);
    return r;
}
static void* __fastcall Hook_BSGeometryCtor2(void* self, void* rendererData, uint64_t vertexDesc) {
    void* r = g_hkGeomCtor2.call<void*>(self, rendererData, vertexDesc);
    if (g_f4GeomLife) g_f4GeomLife(self, 1);
    return r;
}
static void __fastcall Hook_BSGeometryDtor(void* self) {
    if (g_f4GeomLife) g_f4GeomLife(self, 0);
    g_hkGeomDtor.call<void>(self);
}
static void* __fastcall Hook_BSGeometryDtorDel(void* self, uint32_t flags) {
    if (g_f4GeomLife) g_f4GeomLife(self, 0);
    return g_hkGeomDtorDel.call<void*>(self, flags);
}

// ---- 2. BSShaderAccumulator::RegisterObject_Standard & Shadow (F4RHI_Geometry) --------------------------------------
static thread_local uint32_t tl_hintMask = 0;
static safetyhook::InlineHook g_hkRegObjStd;

static void Mid_RegObjStandardHint(safetyhook::Context& ctx) {
    // At 0x021D4AFB: r13 = BSRenderPass*, byte [r13 + 0x4C] = ucAccumulationHint (uiNumIndices != -1 already checked)
    uint8_t hint = *reinterpret_cast<const uint8_t*>(ctx.r13 + 0x4C);
    tl_hintMask |= (1u << (hint & 31));
}

static bool __fastcall Hook_RegObjStandard(void* acc, void* geom, void* prop) {
    uint32_t prev = tl_hintMask;
    tl_hintMask = 0;
    bool ret = g_hkRegObjStd.call<bool>(acc, geom, prop);
    uint32_t mask = tl_hintMask;
    tl_hintMask = prev;
    if (g_f4Geometry && geom) {
        void* rtti = CallGetRTTI(geom);
        if (rtti != reinterpret_cast<void*>(g_exe + 0x03E5F5C0) &&
            rtti != reinterpret_cast<void*>(g_exe + 0x03E71B18)) {
            void* mainAcc = *reinterpret_cast<void**>(g_exe + 0x03E62328);
            uint32_t renderMode = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(acc) + 0x560);
            int mergeInst = CallIsBSMergeInstancedTriShape(geom) != nullptr ? 1 : 0;
            g_f4Geometry(acc, geom, mainAcc, renderMode, mergeInst, mask);
        }
    }
    return ret;
}

static thread_local void* tl_shadowGeom = nullptr;

static void Mid_RegObjShadowEntry(safetyhook::Context& ctx) {
    // At 0x021D51A0: rcx = accumulator, rdx = geometry, r8 = property
    tl_shadowGeom = reinterpret_cast<void*>(ctx.rdx);
}

static void Mid_RegObjShadowPass(safetyhook::Context& ctx) {
    // At 0x021D5241: passes && passes->head is true; rdi = accumulator
    void* geom = tl_shadowGeom;
    if (g_f4Geometry && geom) {
        void* rtti = CallGetRTTI(geom);
        if (rtti != reinterpret_cast<void*>(g_exe + 0x03E5F5C0) &&
            rtti != reinterpret_cast<void*>(g_exe + 0x03E71B18)) {
            void* acc = reinterpret_cast<void*>(ctx.rdi);
            void* mainAcc = *reinterpret_cast<void**>(g_exe + 0x03E62328);
            uint32_t renderMode = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(acc) + 0x560);
            g_f4Geometry(acc, geom, mainAcc, renderMode, -1, 1u << 25);
        }
    }
}

// ---- 3. BSPackedCombinedGeomDataExtra::BuildMergeInstancedTriShapeData (F4RHI_MergeShape) ---------------------------
static void Mid_BuildMergeShape(safetyhook::Context& ctx) {
    // At 0x021EACA0 (right before FUN_141cd81a0(&arShape, pshapeDatas, uishapeCount)):
    //   r14 / rcx          = &arShape
    //   r12                = pvertexBuffer
    //   [rsp + 0x34]       = vertexSize (u32)
    //   *(uint64_t*)rdi    = uidesc (ptriShape->uiVertexDesc)
    //   [rsp + 0x38]       = uitotalVerts (u32)
    //   rsi                = pindexBuffer
    //   [rsp + 0x60]       = uitotalIndices (u32)
    //   r13                = pshapeIds
    //   [rsp + 0x78]       = bestIndexAlignment (u32)
    //   rdx / [rsp + 0x68] = pshapeDatas
    //   r8d / [rsp + 0x3C] = uishapeCount (u32)
    //   arShape.uiLODTris  = *(u32*)(r14 + 0x198 / 0x19C / 0x1A0)
    if (!g_f4MergeShape) return;
    auto* arShape = reinterpret_cast<uint8_t*>(ctx.r14);
    const void* vertices = reinterpret_cast<const void*>(ctx.r12);
    uint32_t vertexSize  = *reinterpret_cast<const uint32_t*>(ctx.rsp + 0x34);
    uint64_t desc        = *reinterpret_cast<const uint64_t*>(ctx.rdi);
    uint32_t totalVerts  = *reinterpret_cast<const uint32_t*>(ctx.rsp + 0x38);
    const void* indices  = reinterpret_cast<const void*>(ctx.rsi);
    uint32_t totalIndices = *reinterpret_cast<const uint32_t*>(ctx.rsp + 0x60);
    const void* shapeIds = reinterpret_cast<const void*>(ctx.r13);
    uint32_t alignment   = *reinterpret_cast<const uint32_t*>(ctx.rsp + 0x78);
    const void* shapeDatas = reinterpret_cast<const void*>(ctx.rdx);
    uint32_t shapeCount  = static_cast<uint32_t>(ctx.r8);
    uint32_t lod0 = *reinterpret_cast<const uint32_t*>(arShape + 0x1A0);
    uint32_t lod1 = *reinterpret_cast<const uint32_t*>(arShape + 0x1A4);
    uint32_t lod2 = *reinterpret_cast<const uint32_t*>(arShape + 0x1A8);
    uint32_t lodTris = lod0 ? lod0 : (lod1 ? lod1 : lod2);
    g_f4MergeShape(arShape, vertices, vertexSize, desc, totalVerts,
                   indices, totalIndices, shapeIds, alignment, shapeDatas, shapeCount, lodTris);
}

// ---- 4. BGSTerrainManager::InitGlobals (F4RHI_LodDistances) ---------------------------------------------------------
static safetyhook::InlineHook g_hkInitGlobals;

static void __fastcall Hook_InitGlobals() {
    g_hkInitGlobals.call<void>();
    if (g_f4LodDistances) {
        g_f4LodDistances(reinterpret_cast<float*>(g_exe + 0x03269220));
    }
}

// ---- 5. DrawWorld::Render_PreUI godrays apply (F4RHI_SunGodrays stage 1) --------------------------------------------
static void Mid_RenderPreUI_Godrays(safetyhook::Context&) {
    if (g_f4SunGodrays) {
        g_f4SunGodrays(1, Fo4RendererData(), Fo4RenderTargetManager());
    }
}

// ---- 6. DrawWorld::DeferredLightsImpl (Sun shadows, God rays, Ambient/GI, Local lights) -----------------------------
enum {
    kF4SunPlanNoDraw        = 1,
    kF4SunPlanNoAccumulate  = 2,
    kF4SunPlanNoGodrays     = 4,
    kF4SunPlanWithFocus     = 16,
    kF4LightsOn             = 1,
    kF4LightsNoMapDraw      = 2,
    kF4LightsNoMapAccum     = 4,
};

struct DeferredLightsState {
    int  sunPlan            = 0;
    bool noCascades         = false;
    bool f4rhiShadows       = false;
    bool f4rhiAO            = false;
    bool f4rhiAmbient       = false;
    int  lightsPlan         = 0;
    bool curShadowTaken     = false;
    bool curShadowNoMapDraw = false;
    bool curShadowNoMapAccum= false;
};
// DeferredLightsImpl runs on the render/main thread sequentially per frame.
static DeferredLightsState g_dl;

static inline int SecondTargetFlag() {
    return (*reinterpret_cast<const uint8_t*>(g_exe + 0x03E5DFB7) != 0) ? 1 : 0;
}

static void CallSunGodraysBegin(void* sun) {
    if (!g_f4SunGodrays || !sun) return;
    const auto* sunBytes = reinterpret_cast<const uint8_t*>(sun);
    const auto* niLight  = *reinterpret_cast<const uint8_t* const*>(sunBytes + 0xB8);
    if (!niLight) return;
    const float* diff = reinterpret_cast<const float*>(niLight + 0x12C);
    const float dimmer = *reinterpret_cast<const float*>(niLight + 0x144);
    const float scale = CallQGodrayIntensity(sun) * dimmer;
    float params[16];
    params[0] = diff[0] * scale;
    params[1] = diff[1] * scale;
    params[2] = diff[2] * scale;
    params[3] = *reinterpret_cast<const float*>(g_exe + 0x03E622A0); // godraysPostIntensity
    memcpy(&params[4], reinterpret_cast<const void*>(g_exe + 0x03E623F8), 11 * sizeof(float)); // MediumSettings
    params[15] = 0.0f;
    g_f4SunGodrays(0, params, nullptr);
}

// 6.1 Entry (0x021F4FD0)
static void Mid_DefLights_Entry(safetyhook::Context&) {
    g_dl = DeferredLightsState{};
    if (g_f4CullMark) g_f4CullMark(1);
}

// 6.2 Sun cascade plan right after !BatchedCulling() (0x021F5CEE)
// Here DAT_1438c938c != 0 and !BatchedCulling(); bl = drawSun, r14 = sun
static void Mid_DefLights_SunPlan(safetyhook::Context& ctx) {
    bool drawSun = (ctx.rbx & 0xFF) != 0;
    void* sun = reinterpret_cast<void*>(ctx.r14);
    if (!drawSun || !sun || !g_f4SunShadows) return;

    int plan = g_f4SunShadows(2, nullptr, nullptr, 0);
    if (plan < 0 || !(plan & kF4SunPlanNoDraw)) plan = 0;

    uint32_t focusedCount = *reinterpret_cast<const uint32_t*>(g_exe + 0x03E621A8);
    if (focusedCount != 0 && !(plan & kF4SunPlanWithFocus)) plan = 0;
    plan &= (kF4SunPlanNoDraw | kF4SunPlanNoAccumulate | kF4SunPlanNoGodrays);

    bool grActive = *reinterpret_cast<const uint8_t*>(g_exe + 0x03E622A5) != 0;
    float grPost  = *reinterpret_cast<const float*>(g_exe + 0x03E622A0);
    bool godraysDue = grActive && CallQIsGodrayEmitter(sun) && (CallQGodrayIntensity(sun) > 0.01f) && (grPost > 0.01f);

    if (plan && godraysDue) {
        if (plan & kF4SunPlanNoGodrays) {
            CallSunGodraysBegin(sun);
        } else {
            plan = 0;
        }
    }
    g_dl.sunPlan = plan;
    g_dl.noCascades = (plan != 0);
}

// 6.3 Before sun->AccumulateFromLists (0x021F5CFE)
// If sunPlan & kF4SunPlanNoAccumulate, skip BOTH AccumulateFromLists AND RenderShadowMaps -> 0x021F5DC3
static void Mid_DefLights_SunAccumSkip(safetyhook::Context& ctx) {
    if (g_dl.sunPlan & kF4SunPlanNoAccumulate) {
        ctx.rip = g_exe + 0x021F5DC3;
    }
}

// 6.4 Before sun->RenderShadowMaps block (0x021F5D0D)
// Reached when BatchedCulling==true (noCascades==false) OR AccumulateFromLists just finished
static void Mid_DefLights_SunRenderSkip(safetyhook::Context& ctx) {
    if (g_dl.noCascades) {
        if (!(g_dl.sunPlan & kF4SunPlanNoAccumulate)) {
            DropSunCascadePasses(reinterpret_cast<void*>(ctx.r14));
        }
        ctx.rip = g_exe + 0x021F5DC3;
    }
}

// 6.5 After sun cascades block, before `if (drawSun)` (0x021F5DC3)
// bl = drawSun, r13b = tiledAmbient
static void Mid_DefLights_SunAfterCast(safetyhook::Context& ctx) {
    bool drawSun = (ctx.rbx & 0xFF) != 0;
    bool sunShadowsOn = *reinterpret_cast<const uint8_t*>(g_exe + 0x02F97B44) != 0;
    bool tiledAmbient = (ctx.r13 & 0xFF) != 0;

    g_dl.f4rhiShadows = drawSun && sunShadowsOn && g_f4SunShadows &&
                        (g_f4SunShadows(0, Fo4RendererData(), Fo4RenderTargetManager(), 0) != 0);
    g_dl.f4rhiAO = !tiledAmbient && g_f4Ambient &&
                   (g_f4Ambient(0, Fo4RendererData(), Fo4RenderTargetManager(), 0) != 0);
}

// 6.6 Sun technique: skip cascade-sampling technique when f4rhiShadows || noCascades (0x021F5E7F)
static void Mid_DefLights_SunTechSkip(safetyhook::Context& ctx) {
    if (g_dl.f4rhiShadows || g_dl.noCascades) {
        ctx.rip = g_exe + 0x021F5E9F;
    }
}

// 6.7 Sun ambient bit: skip adding 0x20000 when f4rhiShadows || f4rhiAO (0x021F5E9F)
static void Mid_DefLights_SunAmbSkip(safetyhook::Context& ctx) {
    if (g_dl.f4rhiShadows || g_dl.f4rhiAO) {
        ctx.rip = g_exe + 0x021F5ECF;
    }
}

// 6.8 Sun bit 24 (0x1000000): skip when f4rhiShadows || noCascades (0x021F6373)
static void Mid_DefLights_SunBit24Skip(safetyhook::Context& ctx) {
    if (g_dl.f4rhiShadows || g_dl.noCascades) {
        ctx.rip = g_exe + 0x021F638E;
    }
}

// 6.9 After sun EndPass() in both draw paths (0x021F62DF & 0x021F6451)
static void Mid_DefLights_SunApply(safetyhook::Context&) {
    if (g_dl.f4rhiShadows && g_f4SunShadows) {
        g_f4SunShadows(1, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag());
    }
}

// 6.10 Ambient entry check (0x021F6C8E): enter ambient pass if f4rhiShadows || f4rhiAO
static void Mid_DefLights_AmbCheck(safetyhook::Context& ctx) {
    if (g_dl.f4rhiShadows || g_dl.f4rhiAO) {
        ctx.rip = g_exe + 0x021F6CB9;
    }
}

// 6.11 Ambient begin right after SetCurrentViewportDefault (0x021F6D19)
static void Mid_DefLights_AmbBegin(safetyhook::Context&) {
    if (g_dl.f4rhiAO && g_f4Ambient) {
        CallRendererFlush();
        g_dl.f4rhiAmbient = g_f4Ambient(1, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag()) != 0;
    }
}

// 6.12 Ambient end right before SetStencil(kStencilOff) (0x021F7475)
static void Mid_DefLights_AmbEnd(safetyhook::Context&) {
    if (g_dl.f4rhiAmbient && g_f4Ambient) {
        CallBatchEndPass();
        CallRendererFlush();
        g_f4Ambient(2, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag());
        g_dl.f4rhiAmbient = false;
    }
}

// 6.13 Local lights plan (0x021F749E)
static void Mid_DefLights_LightsPlan(safetyhook::Context&) {
    const auto* ssn = *reinterpret_cast<const uint8_t* const*>(g_exe + 0x03E62188);
    if (!ssn || !g_f4LightShadows) return;
    uint32_t ptCount = *reinterpret_cast<const uint32_t*>(ssn + 0x148);
    uint32_t shCount = *reinterpret_cast<const uint32_t*>(ssn + 0x14C);
    if (ptCount > 0 || shCount > 0) {
        int plan = g_f4LightShadows(0, nullptr, 0, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag());
        if (plan < 0 || !(plan & kF4LightsOn)) plan = 0;
        g_dl.lightsPlan = plan;
    }
}

// 6.14 Point light take (0x021F7582): rdx = BSLight* light, eax = technique
static void Mid_DefLights_PointTake(safetyhook::Context& ctx) {
    if (!g_dl.lightsPlan || !g_f4LightShadows) return;
    void* light = reinterpret_cast<void*>(ctx.rdx);
    uint32_t technique = static_cast<uint32_t>(ctx.rax);
    if (g_f4LightShadows(1, light, technique, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag()) != 0) {
        void* flare = *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(light) + 0x188);
        if (flare) CallQueueLensFlare(light);
        ctx.rip = g_exe + 0x021F796B; // continue point-light loop
    }
}

// 6.15 Shadow light before shadow->Accumulate (0x021F7B6C): r14 = BSShadowLight* shadow
static void Mid_DefLights_ShadowPreAccum(safetyhook::Context& ctx) {
    g_dl.curShadowTaken      = false;
    g_dl.curShadowNoMapDraw  = false;
    g_dl.curShadowNoMapAccum = false;
    if (!g_dl.lightsPlan || !g_f4LightShadows) return;

    void* shadow = reinterpret_cast<void*>(ctx.r14);
    const auto* b = reinterpret_cast<const uint8_t*>(shadow);
    const auto* shadowMaps = *reinterpret_cast<const uint8_t* const*>(b + 0x198);
    if (!shadowMaps || *reinterpret_cast<const int32_t*>(shadowMaps + 0x54) == -1) return;

    bool isSpot = CallShadowIsSpot(shadow);
    uint32_t plain = isSpot ? 0x400u : 4u;
    if (b[0x179]) plain |= 0x800u;
    else if (b[0x178]) plain |= 0x200u;
    if (b[0x17A]) plain |= 0x4000u;
    if (b[0x17B]) plain |= 0x8000u;
    if (*reinterpret_cast<void* const*>(b + 0x158) != nullptr) plain |= 0x1000u;

    bool taken = g_f4LightShadows(1, shadow, plain | 0x80000000u, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag()) != 0;
    bool grActive = *reinterpret_cast<const uint8_t*>(g_exe + 0x03E622A5) != 0;
    float grPost  = *reinterpret_cast<const float*>(g_exe + 0x03E622A0);
    bool mapsRead = (grActive && isSpot && CallQIsGodrayEmitter(shadow) && (CallQGodrayIntensity(shadow) > 0.01f) && (grPost > 0.01f)) ||
                    ((b[0x1D4] != 0) && isSpot);

    bool noMapDraw  = taken && ((g_dl.lightsPlan & kF4LightsNoMapDraw) != 0) && !mapsRead;
    bool noMapAccum = noMapDraw && ((g_dl.lightsPlan & kF4LightsNoMapAccum) != 0);

    g_dl.curShadowTaken      = taken;
    g_dl.curShadowNoMapDraw  = noMapDraw;
    g_dl.curShadowNoMapAccum = noMapAccum;

    if (noMapAccum) {
        // Skip Accumulate and shadow draw; 0x021F8175 queues lensFlare and increments loop
        ctx.rip = g_exe + 0x021F8175;
    }
}

// 6.16 Shadow light right after shadow->Accumulate (0x021F7B7C)
static void Mid_DefLights_ShadowPostAccum(safetyhook::Context& ctx) {
    if (g_dl.curShadowNoMapDraw) {
        if (!g_dl.curShadowNoMapAccum) {
            DropSunCascadePasses(reinterpret_cast<void*>(ctx.r14));
        }
        ctx.rip = g_exe + 0x021F8175;
    }
}

// 6.17 Shadow light right before shadowed draw (0x021F7DC4)
static void Mid_DefLights_ShadowDrawSkip(safetyhook::Context& ctx) {
    if (g_dl.curShadowTaken) {
        ctx.rip = g_exe + 0x021F7EB5;
    }
}

// 6.18 After local lights loops, before SetBlend(kBlendOff) (0x021F81C1)
static void Mid_DefLights_LightsEnd(safetyhook::Context&) {
    if (g_dl.lightsPlan && g_f4LightShadows) {
        CallBatchEndPass();
        CallRendererFlush();
        g_f4LightShadows(2, nullptr, 0, Fo4RendererData(), Fo4RenderTargetManager(), SecondTargetFlag());
    }
}

void InstallRtSceneHooks() {
    g_f4GeomLife     = ResolveRhi<FnGeometryLife>("F4RHI_GeometryLife");
    g_f4Geometry     = ResolveRhi<FnGeometry>("F4RHI_Geometry");
    g_f4MergeShape   = ResolveRhi<FnMergeShape>("F4RHI_MergeShape");
    g_f4LodDistances = ResolveRhi<FnLodDistances>("F4RHI_LodDistances");
    g_f4CullMark     = ResolveRhi<FnCullMark>("F4RHI_CullMark");
    g_f4SunShadows   = ResolveRhi<FnSunShadows>("F4RHI_SunShadows");
    g_f4SunGodrays   = ResolveRhi<FnSunGodrays>("F4RHI_SunGodrays");
    g_f4Ambient      = ResolveRhi<FnAmbient>("F4RHI_Ambient");
    g_f4LightShadows = ResolveRhi<FnLightShadows>("F4RHI_LightShadows");

    if (g_log) {
        g_log("RT exports: GeomLife=%p Geom=%p Merge=%p Lod=%p CullMark=%p Sun=%p Godrays=%p Amb=%p Lights=%p",
              g_f4GeomLife, g_f4Geometry, g_f4MergeShape, g_f4LodDistances,
              g_f4CullMark, g_f4SunShadows, g_f4SunGodrays, g_f4Ambient, g_f4LightShadows);
    }

    // 1. BSGeometry ctors/dtors
    const uint8_t sigCtor1[]   = { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18 };
    const uint8_t sigCtor2[]   = { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18 };
    const uint8_t sigDtor[]    = { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18 };
    const uint8_t sigDtorDel[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x18 };
    AddInlineHook(0x016D50F0, sigCtor1,   sizeof(sigCtor1),   reinterpret_cast<void*>(Hook_BSGeometryCtor1),   g_hkGeomCtor1,   "BSGeometry::ctor1");
    AddInlineHook(0x016D5B80, sigCtor2,   sizeof(sigCtor2),   reinterpret_cast<void*>(Hook_BSGeometryCtor2),   g_hkGeomCtor2,   "BSGeometry::ctor2");
    AddInlineHook(0x016D51E0, sigDtor,    sizeof(sigDtor),    reinterpret_cast<void*>(Hook_BSGeometryDtor),    g_hkGeomDtor,    "BSGeometry::dtor");
    AddInlineHook(0x016D5D60, sigDtorDel, sizeof(sigDtorDel), reinterpret_cast<void*>(Hook_BSGeometryDtorDel), g_hkGeomDtorDel, "BSGeometry::dtor_del");

    // 2. BSShaderAccumulator RegisterObject_Standard & Shadow
    const uint8_t sigRegStd[]    = { 0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24, 0x08 };
    const uint8_t sigRegHint[]   = { 0x41, 0x0F, 0xB6, 0x45, 0x4C, 0xFF, 0xC8, 0x83 };
    const uint8_t sigRegShEnt[]  = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10 };
    const uint8_t sigRegShPass[] = { 0x8B, 0x05, 0x59, 0x8D, 0xC8, 0x01, 0x89, 0x46, 0x60, 0x48 };
    AddInlineHook(0x021D49D0, sigRegStd,    sizeof(sigRegStd),    reinterpret_cast<void*>(Hook_RegObjStandard), g_hkRegObjStd, "RegObj_Standard");
    AddMidHook   (0x021D4AFB, sigRegHint,   sizeof(sigRegHint),   Mid_RegObjStandardHint, "RegObj_Standard_Hint");
    AddMidHook   (0x021D51A0, sigRegShEnt,  sizeof(sigRegShEnt),  Mid_RegObjShadowEntry,  "RegObj_Shadow_Entry");
    AddMidHook   (0x021D5241, sigRegShPass, sizeof(sigRegShPass), Mid_RegObjShadowPass,   "RegObj_Shadow_Pass");

    // 3. BuildMergeInstancedTriShapeData
    const uint8_t sigMerge[] = { 0xE8, 0xDB, 0xE3, 0x5F, 0xFF, 0x44, 0x8B, 0x45, 0x80, 0x49 };
    AddMidHook(0x021EACA0, sigMerge, sizeof(sigMerge), Mid_BuildMergeShape, "BuildMergeShape");

    // 4. BGSTerrainManager::InitGlobals
    const uint8_t sigInitGlob[] = { 0xF3, 0x0F, 0x10, 0x05, 0x78, 0xD3, 0x74, 0x02 };
    AddInlineHook(0x007DC0B0, sigInitGlob, sizeof(sigInitGlob), reinterpret_cast<void*>(Hook_InitGlobals), g_hkInitGlobals, "BGSTerrain::InitGlobals");

    // 5. DrawWorld::Render_PreUI godrays stage 1
    const uint8_t sigPreUIGr[] = { 0x48, 0x8B, 0x0D, 0x3D, 0x80, 0xC6, 0x01 };
    AddMidHook(0x021FA1CC, sigPreUIGr, sizeof(sigPreUIGr), Mid_RenderPreUI_Godrays, "Render_PreUI_Godrays");

    // 6. DrawWorld::DeferredLightsImpl (18 verified non-overlapping MidHooks)
    const uint8_t sigDlEntry[]   = { 0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41 };
    const uint8_t sigDlSunPlan[] = { 0x49, 0x8B, 0x06, 0x49, 0x8B, 0xCE };
    const uint8_t sigDlSunAcc[]  = { 0x48, 0x8D, 0x15, 0x3B, 0x1F, 0xDA, 0x00 };
    const uint8_t sigDlSunRnd[]  = { 0x48, 0x8B, 0x04, 0x3E, 0x48, 0x85, 0xC0, 0x75 };
    const uint8_t sigDlAfterC[]  = { 0x84, 0xDB, 0x0F, 0x84, 0xCB, 0x0C, 0x00, 0x00 };
    const uint8_t sigDlSunTch[]  = { 0x8B, 0x0D, 0xA3, 0x35, 0xDA, 0x00 };
    const uint8_t sigDlSunAmb[]  = { 0x45, 0x84, 0xED, 0x75, 0x2B };
    const uint8_t sigDlBit24[]   = { 0xF3, 0x0F, 0x10, 0x05, 0x19, 0xBA, 0xC7, 0x01 };
    const uint8_t sigDlEnd1[]    = { 0x48, 0x8D, 0x8D, 0x60, 0x03, 0x00, 0x00, 0xE8 };
    const uint8_t sigDlEnd2[]    = { 0x48, 0x8B, 0x0C, 0x3E, 0x48, 0x8B, 0x15, 0x3C };
    const uint8_t sigDlAmbChk[]  = { 0x45, 0x84, 0xFF, 0x75, 0x26, 0x44, 0x38, 0x3D };
    const uint8_t sigDlAmbBeg[]  = { 0x48, 0x8B, 0x05, 0x68, 0xB4, 0xC6, 0x01, 0x83 };
    const uint8_t sigDlAmbEnd[]  = { 0x48, 0x8B, 0x04, 0x3E, 0x48, 0x85, 0xC0, 0x75 };
    const uint8_t sigDlLPlan[]   = { 0x48, 0x8B, 0x05, 0xE3, 0xAC, 0xC6, 0x01, 0x83 };
    const uint8_t sigDlPtTake[]  = { 0x4D, 0x85, 0xF6, 0x74, 0x05, 0xF0, 0x41, 0xFF };
    const uint8_t sigDlShPre[]   = { 0x49, 0x8B, 0x06, 0x48, 0x8D, 0x15, 0xCA, 0x00 };
    const uint8_t sigDlShPost[]  = { 0x49, 0x8B, 0x86, 0x98, 0x01, 0x00, 0x00, 0x83 };
    const uint8_t sigDlShSkip[]  = { 0x45, 0x84, 0xED, 0x0F, 0x84, 0x9E, 0x00, 0x00 };
    const uint8_t sigDlLEnd[]    = { 0x48, 0x8B, 0x04, 0x3E, 0x48, 0x85, 0xC0, 0x75 };

    AddMidHook(0x021F4FD0, sigDlEntry,   sizeof(sigDlEntry),   Mid_DefLights_Entry,          "DefLights_Entry");
    AddMidHook(0x021F5CEE, sigDlSunPlan, sizeof(sigDlSunPlan), Mid_DefLights_SunPlan,        "DefLights_SunPlan");
    AddMidHook(0x021F5CFE, sigDlSunAcc,  sizeof(sigDlSunAcc),  Mid_DefLights_SunAccumSkip,   "DefLights_SunAccumSkip");
    AddMidHook(0x021F5D0D, sigDlSunRnd,  sizeof(sigDlSunRnd),  Mid_DefLights_SunRenderSkip,  "DefLights_SunRenderSkip");
    AddMidHook(0x021F5DC3, sigDlAfterC,  sizeof(sigDlAfterC),  Mid_DefLights_SunAfterCast,   "DefLights_SunAfterCast");
    AddMidHook(0x021F5E7F, sigDlSunTch,  sizeof(sigDlSunTch),  Mid_DefLights_SunTechSkip,    "DefLights_SunTechSkip");
    AddMidHook(0x021F5E9F, sigDlSunAmb,  sizeof(sigDlSunAmb),  Mid_DefLights_SunAmbSkip,     "DefLights_SunAmbSkip");
    AddMidHook(0x021F6373, sigDlBit24,   sizeof(sigDlBit24),   Mid_DefLights_SunBit24Skip,   "DefLights_SunBit24Skip");
    AddMidHook(0x021F62DF, sigDlEnd1,    sizeof(sigDlEnd1),    Mid_DefLights_SunApply,       "DefLights_SunApply1");
    AddMidHook(0x021F6451, sigDlEnd2,    sizeof(sigDlEnd2),    Mid_DefLights_SunApply,       "DefLights_SunApply2");
    AddMidHook(0x021F6C8E, sigDlAmbChk,  sizeof(sigDlAmbChk),  Mid_DefLights_AmbCheck,       "DefLights_AmbCheck");
    AddMidHook(0x021F6D19, sigDlAmbBeg,  sizeof(sigDlAmbBeg),  Mid_DefLights_AmbBegin,       "DefLights_AmbBegin");
    AddMidHook(0x021F7475, sigDlAmbEnd,  sizeof(sigDlAmbEnd),  Mid_DefLights_AmbEnd,         "DefLights_AmbEnd");
    AddMidHook(0x021F749E, sigDlLPlan,   sizeof(sigDlLPlan),   Mid_DefLights_LightsPlan,     "DefLights_LightsPlan");
    AddMidHook(0x021F7582, sigDlPtTake,  sizeof(sigDlPtTake),  Mid_DefLights_PointTake,      "DefLights_PointTake");
    AddMidHook(0x021F7B6C, sigDlShPre,   sizeof(sigDlShPre),   Mid_DefLights_ShadowPreAccum, "DefLights_ShadowPreAccum");
    AddMidHook(0x021F7B7C, sigDlShPost,  sizeof(sigDlShPost),  Mid_DefLights_ShadowPostAccum,"DefLights_ShadowPostAccum");
    AddMidHook(0x021F7DC4, sigDlShSkip,  sizeof(sigDlShSkip),  Mid_DefLights_ShadowDrawSkip, "DefLights_ShadowDrawSkip");
    AddMidHook(0x021F81C1, sigDlLEnd,    sizeof(sigDlLEnd),    Mid_DefLights_LightsEnd,      "DefLights_LightsEnd");
}
