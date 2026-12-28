// Step 5: DLSS, Ray Reconstruction, Jitter, DLSS HDR, FG Hudless, Reflex, Render-Scale (Load/Menu/Pip-Boy/Flare),
// In-Game Display Settings Menu, Motion Vectors, and Frame-Time Precision Hooks.
// Target: Fallout 4 Steam 1.11.240.0
#include "f4rt_common.h"

// ---- f4rhi.dll exports ----------------------------------------------------------------------------------------------
using FnDlssGame          = int(__cdecl*)(void* rd, void* rtm, unsigned int sourceId, unsigned int destId, float offsetX, float offsetY);
using FnJitter            = void(__cdecl*)(float* offsetX, float* offsetY, unsigned int width, unsigned int height);
using FnDlssHdr           = int(__cdecl*)(int stage, void* rd, void* rtm, float* offsets);
using FnFgHudless         = void(__cdecl*)(int background);
using FnReflexMark        = void(__cdecl*)(int point);
using FnLoadScale         = int(__cdecl*)(int stage, void* rtm);
using FnPipboyScale       = int(__cdecl*)(int stage, void* rtm);
using FnFlareScale        = int(__cdecl*)(void* rtm, float* ratios);
using FnFrameTimeFlags    = unsigned int(__cdecl*)();
using FnMvFlags           = unsigned int(__cdecl*)();

struct F4RhiMenuRow {
    unsigned int size;
    unsigned int id;
    int          movieType;
    int          choiceCount;
    double       value;
    const char*  text;
    const char*  choices[8];
};
using FnOptionsMenuRow    = int(__cdecl*)(int row, F4RhiMenuRow* out);
using FnOptionsMenuChange = int(__cdecl*)(unsigned int id, double value);

static FnDlssGame          g_f4DlssGame     = nullptr;
static FnJitter            g_f4Jitter       = nullptr;
static FnDlssHdr           g_f4DlssHdr      = nullptr;
static FnFgHudless         g_f4FgHudless    = nullptr;
static FnReflexMark        g_f4ReflexMark   = nullptr;
static FnLoadScale         g_f4LoadScale    = nullptr;
static FnPipboyScale       g_f4PipboyScale  = nullptr;
static FnFlareScale        g_f4FlareScale   = nullptr;
static FnFrameTimeFlags    g_f4FrameTime    = nullptr;
static FnMvFlags           g_f4MvFlags      = nullptr;
static FnOptionsMenuRow    g_f4OptRow       = nullptr;
static FnOptionsMenuChange g_f4OptChange    = nullptr;

// ---- Fallout 4 1.11.240.0 engine helper calls -----------------------------------------------------------------------
static inline void CallUpdateDynamicGeometry() {
    void* ism = *reinterpret_cast<void**>(g_exe + 0x03E5E4B0);
    if (!ism) return;
    using Fn = void(__fastcall*)(void*);
    reinterpret_cast<Fn>(g_exe + 0x02186110)(ism);
}

static inline uint32_t CallGetRenderTargetId(void* texture) {
    if (!texture) return 0xFFFFFFFFu;
    using Fn = uint32_t(__fastcall*)(void*);
    return reinterpret_cast<Fn>(g_exe + 0x02253550)(texture);
}

static inline float* Fo4GfxOffsets() {
    return reinterpret_cast<float*>(g_exe + 0x03D871A4);
}

static void CallDlssHdrStage(int stage) {
    if (!g_f4DlssHdr) return;
    int res = g_f4DlssHdr(stage, Fo4RendererData(), Fo4RenderTargetManager(), Fo4GfxOffsets());
    if (res && stage != 0) CallUpdateDynamicGeometry();
}

static void CallLoadScaleStage(int stage) {
    if (!g_f4LoadScale) return;
    if (g_f4LoadScale(stage, Fo4RenderTargetManager())) {
        CallUpdateDynamicGeometry();
    }
}

static void CallPipboyScaleStage(int stage) {
    if (!g_f4PipboyScale) return;
    if (g_f4PipboyScale(stage, Fo4RenderTargetManager())) {
        CallUpdateDynamicGeometry();
    }
}

// ---- 1. ImageSpaceEffectTemporalAA::Render (F4RHI_DlssGame) ---------------------------------------------------------
static thread_local uint32_t tl_taaSrc = 0xFFFFFFFFu;
static thread_local uint32_t tl_taaDst = 0xFFFFFFFFu;

static void Mid_TAA_AfterAcquire(safetyhook::Context& ctx) {
    // At 0x0221504B: rdi = ImageSpaceEffectTemporalAA*, *(void***)(rdi + 0x48) = textures array ([0]=dest, [1]=src)
    void** texArr = *reinterpret_cast<void***>(ctx.rdi + 0x48);
    if (texArr) {
        tl_taaDst = CallGetRenderTargetId(texArr[0]);
        tl_taaSrc = CallGetRenderTargetId(texArr[1]);
    } else {
        tl_taaSrc = tl_taaDst = 0xFFFFFFFFu;
    }
}

static void Mid_TAA_AfterReturn(safetyhook::Context&) {
    if (g_f4DlssGame && tl_taaSrc < 101 && tl_taaDst < 101) {
        const float* off = Fo4GfxOffsets();
        g_f4DlssGame(Fo4RendererData(), Fo4RenderTargetManager(), tl_taaSrc, tl_taaDst, off[0], off[1]);
    }
}

// ---- 2. BSGraphics::State::UpdateTemporalData (F4RHI_Jitter) --------------------------------------------------------
static safetyhook::InlineHook g_hkUpdateTemporal;

static void __fastcall Hook_UpdateTemporalData(void* self) {
    g_hkUpdateTemporal.call<void>(self);
    if (g_f4Jitter && self) {
        auto* b = reinterpret_cast<uint8_t*>(self);
        float* ox = reinterpret_cast<float*>(b + 0x04);
        float* oy = reinterpret_cast<float*>(b + 0x08);
        uint32_t w = *reinterpret_cast<const uint32_t*>(b + 0x78);
        uint32_t h = *reinterpret_cast<const uint32_t*>(b + 0x7C);
        g_f4Jitter(ox, oy, w, h);
    }
}

// ---- 3. F4RHI_DlssHdr (Render_PreUI, DrawWorld::Imagespace, Main::DrawGamePause) ------------------------------------
static void Mid_PreUI_DlssHdr0(safetyhook::Context&) { CallDlssHdrStage(0); }
static void Mid_ImgSpace_Hdr1 (safetyhook::Context&) { CallDlssHdrStage(1); }
static void Mid_ImgSpace_Hdr2 (safetyhook::Context&) { CallDlssHdrStage(2); }
static void Mid_Pause_Hdr1    (safetyhook::Context&) { CallDlssHdrStage(1); }
static void Mid_Pause_Hdr2    (safetyhook::Context&) { CallDlssHdrStage(2); }

// ---- 4. Main::DrawWorld_And_UI (F4RHI_FgHudless) --------------------------------------------------------------------
static thread_local bool tl_drawWorldBg = false;

static void Mid_DrawWorldUI_Entry(safetyhook::Context& ctx) {
    tl_drawWorldBg = (ctx.rdx & 0xFF) != 0;
}

static void Mid_DrawWorldUI_BeforeMenus(safetyhook::Context&) {
    if (g_f4FgHudless) {
        g_f4FgHudless(tl_drawWorldBg ? 1 : 0);
    }
}

// ---- 5. Main::OnIdle (F4RHI_ReflexMark) -----------------------------------------------------------------------------
static void Mid_OnIdle_Reflex0(safetyhook::Context&) { if (g_f4ReflexMark) g_f4ReflexMark(0); }
static void Mid_OnIdle_Reflex1(safetyhook::Context&) { if (g_f4ReflexMark) g_f4ReflexMark(1); }
static void Mid_OnIdle_Reflex2(safetyhook::Context&) { if (g_f4ReflexMark) g_f4ReflexMark(2); }

// ---- 6. Loading & Main Menu Render Scale + Loading Screen Yield -----------------------------------------------------
static safetyhook::InlineHook g_hkLoadMenuRender;

static void __fastcall Hook_LoadingMenuRender() {
    CallLoadScaleStage(1);
    g_hkLoadMenuRender.call<void>();
    CallLoadScaleStage(2);
}

static thread_local uint32_t  tl_loadPacing = 0;
static thread_local long long tl_loadStart  = 0;

static void Mid_LoadLoop_Top(safetyhook::Context&) {
    tl_loadPacing = g_f4FrameTime ? (g_f4FrameTime() & 0xFF40u) : 0u;
    tl_loadStart = 0;
    if (tl_loadPacing & 0x40u) {
        LARGE_INTEGER li = {};
        QueryPerformanceCounter(&li);
        tl_loadStart = li.QuadPart;
    }
}

static void Mid_LoadLoop_AfterUnlock(safetyhook::Context&) {
    uint32_t flags = tl_loadPacing;
    uint32_t ms = (flags >> 8) & 0xFFu;
    uint32_t waitMs = 0;
    if (!(flags & 0x40u)) {
        waitMs = ms;
    } else {
        if (!ms) ms = 16;
        LARGE_INTEGER now = {};
        QueryPerformanceCounter(&now);
        long long freq = *reinterpret_cast<const long long*>(g_exe + 0x0339F410);
        if (freq <= 0) {
            LARGE_INTEGER f = {};
            QueryPerformanceFrequency(&f);
            freq = f.QuadPart;
        }
        long long spent = freq > 0 ? (now.QuadPart - tl_loadStart) * 1000 / freq : 0;
        if (spent < 0) spent = 0;
        uint32_t least = (ms + 1) / 2;
        waitMs = spent >= static_cast<long long>(ms - least) ? least : ms - static_cast<uint32_t>(spent);
    }
    if (waitMs) Sleep(waitMs);
}

static void Mid_Swap_MenuScale3(safetyhook::Context&) { CallLoadScaleStage(3); }
static void Mid_Swap_MenuScale2(safetyhook::Context&) { CallLoadScaleStage(2); }

// SetLoading(false), after releasing the UI lock but before the worker
// leaves its drawing loop. Let the renderer finish queued ray geometry.
static int (__cdecl* g_loadReady)() = nullptr;
static void Mid_LoadReady(safetyhook::Context&) {
    const auto until = GetTickCount64() + 16000;
    while (GetTickCount64() < until && !g_loadReady()) Sleep(8);
}

// ---- 7. Pip-Boy Render Scale (F4RHI_PipboyScale) --------------------------------------------------------------------
static safetyhook::InlineHook g_hkI3DRenderPre;

static void __fastcall Hook_I3D_RenderPrepassesAndMenus(void* self) {
    bool own = self && (*reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(self) + 0x68) == 0);
    if (own) CallPipboyScaleStage(1);
    g_hkI3DRenderPre.call<void>(self);
    if (own) CallPipboyScaleStage(2);
}

static void Mid_RTM_ForceFull(safetyhook::Context& ctx) {
    // At 0x01839EF2: r10 = RenderTargetManager*. Reached when uiForceFullResolution (+0xFE8) != 0 OR byte [+0xFE2] != 0.
    // Only suppress the force-full-resolution branch when it was triggered by uiForceFullResolution (+0xFE8) (Pip-Boy).
    auto* rtm = reinterpret_cast<uint8_t*>(ctx.r10);
    if (!rtm || !g_f4PipboyScale) return;
    uint32_t forceCount = *reinterpret_cast<const uint32_t*>(rtm + 0xFE8);
    if (forceCount != 0 && g_f4PipboyScale(0, rtm) != 0) {
        ctx.rip = g_exe + 0x01839F23;
    }
}

// ---- 8. Lens Flare Render Scale (F4RHI_FlareScale) ------------------------------------------------------------------
static void Mid_LensFlare_Copy(safetyhook::Context& ctx) {
    // At 0x021C2D68: rcx = mapped.pData (dst for 16 NiColorA = 256 bytes); src = g_exe + 0x03E5F130.
    if (!g_f4FlareScale) return;
    float ratios[2] = { 1.0f, 1.0f };
    if (!g_f4FlareScale(Fo4RenderTargetManager(), ratios)) return;
    auto* dst = reinterpret_cast<float*>(ctx.rcx);
    const auto* src = reinterpret_cast<const float*>(g_exe + 0x03E5F130);
    if (!dst) return;
    for (int i = 0; i < 16; ++i) {
        dst[i * 4 + 0] = src[i * 4 + 0] * ratios[0];
        dst[i * 4 + 1] = src[i * 4 + 1] * ratios[1];
        dst[i * 4 + 2] = src[i * 4 + 2];
        dst[i * 4 + 3] = src[i * 4 + 3];
    }
    ctx.rip = g_exe + 0x021C2DC7;
}

// ---- 9. In-Game Settings > Display Options (F4RHI_OptionsMenuRow & Change) ------------------------------------------
struct ScaleformValue {
    void*    objectInterface;
    uint32_t type;
    union {
        bool     boolean;
        uint32_t integer;
        double   number;
        void*    object;
    } data;
    void*    movie;

    bool IsDisplayObject() const { return (type & 0x8Fu) == 10u; }
    bool IsManaged() const { return (type & 0x40u) != 0u; }
};

static inline void SfCreateObject(void* movie, ScaleformValue* val) {
    using Fn = void(__fastcall*)(void*, ScaleformValue*, const char*, const ScaleformValue*, uint32_t);
    reinterpret_cast<Fn>(g_exe + 0x01B0BFE0)(movie, val, nullptr, nullptr, 0);
}
static inline void SfCreateArray(void* movie, ScaleformValue* val) {
    using Fn = void(__fastcall*)(void*, ScaleformValue*);
    reinterpret_cast<Fn>(g_exe + 0x01B0BB00)(movie, val);
}
static inline bool SfSetMember(void* objIface, void* obj, const char* name, ScaleformValue* val, bool isDisp) {
    using Fn = bool(__fastcall*)(void*, void*, const char*, ScaleformValue*, bool);
    return reinterpret_cast<Fn>(g_exe + 0x01AE6F00)(objIface, obj, name, val, isDisp);
}
static inline bool SfPushBack(void* objIface, void* arr, const ScaleformValue* val) {
    using Fn = bool(__fastcall*)(void*, void*, const ScaleformValue*);
    return reinterpret_cast<Fn>(g_exe + 0x01ADD860)(objIface, arr, val);
}
static inline void SfRelease(ScaleformValue& v) {
    if (v.IsManaged() && v.objectInterface) {
        using Fn = void(__fastcall*)(void*, ScaleformValue*, void*);
        reinterpret_cast<Fn>(g_exe + 0x01AD6BB0)(v.objectInterface, &v, v.data.object);
    }
}

static void SfSetString(ScaleformValue& obj, const char* name, const char* text) {
    ScaleformValue v = {};
    v.type = 6; // VT_String
    v.data.object = const_cast<char*>(text);
    SfSetMember(obj.objectInterface, obj.data.object, name, &v, obj.IsDisplayObject());
}
static void SfSetUInt(ScaleformValue& obj, const char* name, uint32_t n) {
    ScaleformValue v = {};
    v.type = 4; // VT_UInt
    v.data.integer = n;
    SfSetMember(obj.objectInterface, obj.data.object, name, &v, obj.IsDisplayObject());
}
static void SfSetNumber(ScaleformValue& obj, const char* name, double n) {
    ScaleformValue v = {};
    v.type = 5; // VT_Number
    v.data.number = n;
    SfSetMember(obj.objectInterface, obj.data.object, name, &v, obj.IsDisplayObject());
}

static safetyhook::InlineHook g_hkSendDisplayOpts;
static safetyhook::InlineHook g_hkOnSettingsChange;

static void __fastcall Hook_SendDisplayOptions(void* menu, const ScaleformValue* options, uint8_t arg3) {
    g_hkSendDisplayOpts.call<void>(menu, options, arg3);
    if (!g_f4OptRow || !menu || !options || !options->objectInterface) return;
    void* movie = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(menu) + 0x40); // IMenu::uiMovie
    if (!movie) return;

    for (int i = 0; i < 64; ++i) {
        F4RhiMenuRow row = {};
        row.size = sizeof(row);
        if (!g_f4OptRow(i, &row)) break;

        ScaleformValue entry = {};
        SfCreateObject(movie, &entry);
        if (!entry.objectInterface) break;

        SfSetString(entry, "text", row.text ? row.text : "");
        SfSetUInt  (entry, "movieType", static_cast<uint32_t>(row.movieType));
        SfSetUInt  (entry, "ID", row.id);
        SfSetNumber(entry, "value", row.value);
        SfSetNumber(entry, "defaultVal", row.value);

        if (row.movieType == 1) {
            ScaleformValue choices = {};
            SfCreateArray(movie, &choices);
            if (choices.objectInterface) {
                for (int c = 0; c < row.choiceCount && c < 8; ++c) {
                    ScaleformValue item = {};
                    item.type = 6;
                    item.data.object = const_cast<char*>(row.choices[c] ? row.choices[c] : "");
                    SfPushBack(choices.objectInterface, choices.data.object, &item);
                }
                SfSetMember(entry.objectInterface, entry.data.object, "options", &choices, false);
                SfRelease(choices);
            }
        }
        SfPushBack(options->objectInterface, options->data.object, &entry);
        SfRelease(entry);
    }
}

static void __fastcall Hook_OnSettingsValueChange(void* self, uint32_t id, double val) {
    if (id >= 0xFF400000u && id < 0xFF400100u && g_f4OptChange) {
        g_f4OptChange(id, val);
        return;
    }
    g_hkOnSettingsChange.call<void>(self, id, val);
}

// ---- 10. Motion Vector Corrections (F4RHI_MvFlags) ------------------------------------------------------------------
static void Mid_MV_Clear(safetyhook::Context& ctx) {
    // At 0x021F3149: call SetCurrentRenderTarget(5, 0x20, r9d=3) -> change r9d to 0 (clear) when MV_CLEAR (bit 2)
    if (g_f4MvFlags && (g_f4MvFlags() & 4u)) {
        ctx.r9 = 0;
    }
}

static void Mid_MV_LOD(safetyhook::Context& ctx) {
    // At 0x021D8593: rcx = BSGeometry* geom; copy m_kWorld (+0x80, 64B) to prevWorld (+0xC0) when MV_LOD (bit 1)
    if (g_f4MvFlags && (g_f4MvFlags() & 2u) && ctx.rcx) {
        auto* g = reinterpret_cast<uint8_t*>(ctx.rcx);
        memcpy(g + 0xC0, g + 0x80, 64);
    }
}

static float MvPreviousWind(uint32_t frame, float now) {
    static uint32_t s_frame = 0xFFFFFFFFu;
    static float    s_now = 0.0f;
    static float    s_prev = 0.0f;
    static bool     s_seen = false;
    if (frame != s_frame) {
        s_prev = (s_seen && (frame - s_frame) == 1u) ? s_now : now;
        s_now = now;
        s_frame = frame;
        s_seen = true;
    }
    return s_prev;
}

static void Mid_MV_WindBatch(safetyhook::Context& ctx) {
    // At 0x0222134F: [rdx + r8 + 0x90] = out[2] (prev wind), [rdx + r8 + 0x94] = out[3] (cur wind)
    if (g_f4MvFlags && (g_f4MvFlags() & 1u)) {
        float* out2 = reinterpret_cast<float*>(ctx.rdx + ctx.r8 + 0x90);
        uint32_t frame = *reinterpret_cast<const uint32_t*>(g_exe + 0x03D87238);
        out2[0] = MvPreviousWind(frame, out2[1]);
    }
}

// ---- 11. BSTimer::Update Precise Frame Delta (F4RHI_FrameTimeFlags bit 0) -------------------------------------------
struct F4TimerCount {
    volatile long long timer;
    long long last;
};
static F4TimerCount g_timerCounts[32] = {};

static bool PreciseTimerDelta(const void* timer, float* seconds) {
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    const long long key = reinterpret_cast<long long>(timer);
    long long freq = *reinterpret_cast<const long long*>(g_exe + 0x0339F410);
    if (freq <= 0) {
        LARGE_INTEGER f = {};
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart;
    }
    for (int i = 0; i < 32; ++i) {
        long long owner = g_timerCounts[i].timer;
        if (owner == 0) {
            owner = InterlockedCompareExchange64(&g_timerCounts[i].timer, key, 0);
            if (owner == 0) {
                g_timerCounts[i].last = now.QuadPart;
                return false;
            }
        }
        if (owner == key) {
            long long ticks = now.QuadPart - g_timerCounts[i].last;
            g_timerCounts[i].last = now.QuadPart;
            if (ticks <= 0 || freq <= 0) return false;
            *seconds = static_cast<float>(static_cast<double>(ticks) / static_cast<double>(freq));
            return true;
        }
    }
    return false;
}

static safetyhook::InlineHook g_hkTimerUpdate;

static void __fastcall Hook_BSTimerUpdate(void* self, uint32_t auiTime) {
    float precise = 0.0f;
    bool usePrecise = false;
    bool unclamped = false;
    if (self && g_f4FrameTime) {
        const auto* b = reinterpret_cast<const uint8_t*>(self);
        unclamped = (*reinterpret_cast<const uint32_t*>(b + 0x48) == 0) &&
                    (*reinterpret_cast<const float*>(b + 0x08) == 0.0f);
        usePrecise = PreciseTimerDelta(self, &precise) && ((g_f4FrameTime() & 1u) != 0);
    }
    g_hkTimerUpdate.call<void>(self, auiTime);
    if (unclamped && usePrecise && self) {
        float dt = precise > 0.166f ? 0.166f : (precise < 0.001f ? 0.001f : precise);
        auto* b = reinterpret_cast<uint8_t*>(self);
        float mult = *reinterpret_cast<const float*>(g_exe + 0x02F4BA38);
        *reinterpret_cast<float*>(b + 0x14) = dt;
        *reinterpret_cast<float*>(b + 0x10) = dt * mult;
    }
}

// GameVM holds timeLock here, and has already checked for pause. Both VM
// clocks consume the same truncated millisecond count. Carry the remainder
// once, before the first addition, preserving the game's menu-mode check.
static void Mid_ScriptClock(safetyhook::Context& ctx) {
    static double carry = 0.0;
    static uintptr_t owner = 0;
    static unsigned samples = 0;
    static double exactTotal = 0;
    static uint64_t clockTotal = 0;
    if (owner != ctx.rdi || !g_f4FrameTime || !(g_f4FrameTime() & 1u)) {
        carry = exactTotal = 0;
        samples = 0;
        clockTotal = 0;
        owner = ctx.rdi;
        if (!g_f4FrameTime || !(g_f4FrameTime() & 1u)) return;
    }
    const double ms = ctx.xmm1.f32[0];
    if (!(ms >= 0 && ms < 4294967295.0) || ctx.rcx != static_cast<uint64_t>(ms)) return;
    const double accumulated = ms + carry;
    ctx.rcx = static_cast<uint64_t>(accumulated);
    carry = accumulated - static_cast<double>(ctx.rcx);
    if (samples < 1200) {
        exactTotal += ms;
        clockTotal += ctx.rcx;
        if (++samples == 1200 && g_log)
            g_log("Papyrus timing: %u updates, %.3f ms supplied, %llu ms credited, %.3f ms carried",
                samples, exactTotal, static_cast<unsigned long long>(clockTotal), carry);
    }
}

// On shutdown the last cell destructors can run after the singleton
// providing the default value has been cleared. Treat a missing provider
// like an empty value and follow the original fallback and unlock path.
static void Mid_CellFallback(safetyhook::Context& ctx) {
    if (!ctx.rax) {
        ctx.rdi = 0;
        ctx.rip = g_exe + 0x004CB27C;
        static bool reported = false;
        if (!reported && g_log) {
            reported = true;
            g_log("Cell cleanup: empty provider, using engine fallback");
        }
    }
}

void InstallDlssUiHooks() {
    g_f4DlssGame    = ResolveRhi<FnDlssGame>("F4RHI_DlssGame");
    g_f4Jitter      = ResolveRhi<FnJitter>("F4RHI_Jitter");
    g_f4DlssHdr     = ResolveRhi<FnDlssHdr>("F4RHI_DlssHdr");
    g_f4FgHudless   = ResolveRhi<FnFgHudless>("F4RHI_FgHudless");
    g_f4ReflexMark  = ResolveRhi<FnReflexMark>("F4RHI_ReflexMark");
    g_f4LoadScale   = ResolveRhi<FnLoadScale>("F4RHI_LoadScale");
    g_f4PipboyScale = ResolveRhi<FnPipboyScale>("F4RHI_PipboyScale");
    g_f4FlareScale  = ResolveRhi<FnFlareScale>("F4RHI_FlareScale");
    g_f4FrameTime   = ResolveRhi<FnFrameTimeFlags>("F4RHI_FrameTimeFlags");
    g_f4MvFlags     = ResolveRhi<FnMvFlags>("F4RHI_MvFlags");
    g_f4OptRow      = ResolveRhi<FnOptionsMenuRow>("F4RHI_OptionsMenuRow");
    g_f4OptChange   = ResolveRhi<FnOptionsMenuChange>("F4RHI_OptionsMenuChange");

    if (g_log) {
        g_log("DLSS/UI exports: Dlss=%p Jitter=%p DlssHdr=%p Hudless=%p Reflex=%p LoadSc=%p PipSc=%p Flare=%p FT=%p MV=%p OptRow=%p OptChg=%p",
              g_f4DlssGame, g_f4Jitter, g_f4DlssHdr, g_f4FgHudless, g_f4ReflexMark,
              g_f4LoadScale, g_f4PipboyScale, g_f4FlareScale, g_f4FrameTime, g_f4MvFlags,
              g_f4OptRow, g_f4OptChange);
    }

    const uint8_t sigTaaAcq[]    = { 0x48, 0x8B, 0xCF, 0xE8, 0xCD, 0x01, 0x00, 0x00 };
    const uint8_t sigTaaRet[]    = { 0x41, 0x89, 0x1C, 0x24, 0x48, 0x8B, 0x9C, 0x24 };
    const uint8_t sigUpdTemp[]   = { 0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x83, 0xB9 };
    const uint8_t sigPreHdr0[]   = { 0x48, 0x8B, 0x0D, 0xF8, 0x7F, 0xC6, 0x01, 0x41 };
    const uint8_t sigImgHdr1[]   = { 0x80, 0x3D, 0x42, 0xD4, 0xD9, 0x00, 0x00, 0x48 };
    const uint8_t sigImgHdr2A[]  = { 0x33, 0xD2, 0x48, 0x8D, 0x0D, 0x8B, 0x34, 0xD5 };
    const uint8_t sigImgHdr2B[]  = { 0x48, 0x8B, 0x05, 0x14, 0x7F, 0xC6, 0x01, 0x0F };
    const uint8_t sigPauseH1[]   = { 0x48, 0x8B, 0x0D, 0x30, 0x47, 0x22, 0x03, 0xBB };
    const uint8_t sigPauseH2[]   = { 0x8D, 0x53, 0x35, 0x8B, 0xCB, 0xE8, 0xAA, 0xC2 };
    const uint8_t sigDwEnt[]     = { 0x48, 0x83, 0xEC, 0x28, 0x44, 0x8B, 0x05, 0xCD };
    const uint8_t sigDwHud[]     = { 0x48, 0x8B, 0x0D, 0xC7, 0x04, 0x4B, 0x02, 0xE8 };
    const uint8_t sigIdle0[]     = { 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48 };
    const uint8_t sigIdle1[]     = { 0x40, 0x38, 0x35, 0xB9, 0x90, 0x6A, 0x02, 0x0F };
    const uint8_t sigIdle2[]     = { 0xF3, 0x0F, 0x10, 0x35, 0x3F, 0xE3, 0x2F, 0x02 };
    const uint8_t sigLoadRnd[]   = { 0x40, 0x57, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00 };
    const uint8_t sigLoadTop[]   = { 0xE8, 0x54, 0xCA, 0x5E, 0x00, 0x48, 0x8B, 0xC8 };
    const uint8_t sigLoadUnl[]   = { 0xE8, 0xF1, 0x78, 0x21, 0x01, 0xF3, 0x0F, 0x10 };
    const uint8_t sigSwap3[]     = { 0xF3, 0x0F, 0x10, 0x05, 0xDC, 0x5F, 0xCF, 0x01 };
    const uint8_t sigSwap2[]     = { 0x40, 0x84, 0xFF, 0x74, 0x21, 0xBA, 0x3F, 0x00 };
    const uint8_t sigI3DRnd[]    = { 0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41 };
    const uint8_t sigRtmFull[]   = { 0xF3, 0x0F, 0x10, 0x1D, 0x5E, 0xF5, 0x0E, 0x01 };
    const uint8_t sigFlare[]     = { 0x48, 0x8D, 0x05, 0xC1, 0xC3, 0xC9, 0x01, 0xBA };
    const uint8_t sigDispOpt[]   = { 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48 };
    const uint8_t sigOptChg[]    = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x0F, 0x29 };
    const uint8_t sigMvClr[]     = { 0xE8, 0x22, 0x6A, 0x64, 0xFF, 0x45, 0x33, 0xC9 };
    const uint8_t sigMvLod[]     = { 0x49, 0x8B, 0x47, 0x20, 0x48, 0x89, 0x48, 0x18 };
    const uint8_t sigMvWind[]    = { 0xF3, 0x0F, 0x10, 0x05, 0xE9, 0xCA, 0xC3, 0x01 };
    const uint8_t sigTimer[]     = { 0x44, 0x8B, 0xCA, 0x4C, 0x8B, 0xC1, 0x8B, 0xD2 };

    AddMidHook   (0x0221504B, sigTaaAcq,   sizeof(sigTaaAcq),   Mid_TAA_AfterAcquire, "TAA_AfterAcquire");
    AddMidHook   (0x022151EC, sigTaaRet,   sizeof(sigTaaRet),   Mid_TAA_AfterReturn,  "TAA_AfterReturn");
    AddInlineHook(0x0182D580, sigUpdTemp,  sizeof(sigUpdTemp),  reinterpret_cast<void*>(Hook_UpdateTemporalData), g_hkUpdateTemporal, "UpdateTemporalData");
    AddMidHook   (0x021FA1D9, sigPreHdr0,  sizeof(sigPreHdr0),  Mid_PreUI_DlssHdr0,   "PreUI_DlssHdr0");
    AddMidHook   (0x021FA247, sigImgHdr1,  sizeof(sigImgHdr1),  Mid_ImgSpace_Hdr1,    "ImgSpace_Hdr1");
    AddMidHook   (0x021FA2BC, sigImgHdr2A, sizeof(sigImgHdr2A), Mid_ImgSpace_Hdr2,    "ImgSpace_Hdr2A");
    AddMidHook   (0x021FA2F5, sigImgHdr2B, sizeof(sigImgHdr2B), Mid_ImgSpace_Hdr2,    "ImgSpace_Hdr2B");
    AddMidHook   (0x00C39D79, sigPauseH1,  sizeof(sigPauseH1),  Mid_Pause_Hdr1,       "Pause_Hdr1");
    AddMidHook   (0x00C39D9C, sigPauseH2,  sizeof(sigPauseH2),  Mid_Pause_Hdr2,       "Pause_Hdr2");
    AddMidHook   (0x00C38240, sigDwEnt,    sizeof(sigDwEnt),    Mid_DrawWorldUI_Entry,       "DrawWorldUI_Entry");
    AddMidHook   (0x00C38462, sigDwHud,    sizeof(sigDwHud),    Mid_DrawWorldUI_BeforeMenus, "DrawWorldUI_Hudless");
    AddMidHook   (0x00C339D0, sigIdle0,    sizeof(sigIdle0),    Mid_OnIdle_Reflex0,   "OnIdle_Reflex0");
    AddMidHook   (0x00C3403A, sigIdle1,    sizeof(sigIdle1),    Mid_OnIdle_Reflex1,   "OnIdle_Reflex1");
    AddMidHook   (0x00C34621, sigIdle2,    sizeof(sigIdle2),    Mid_OnIdle_Reflex2,   "OnIdle_Reflex2");
    AddInlineHook(0x01067780, sigLoadRnd,  sizeof(sigLoadRnd),  reinterpret_cast<void*>(Hook_LoadingMenuRender), g_hkLoadMenuRender, "LoadingMenu::Render");
    AddMidHook   (0x00BD7517, sigLoadTop,  sizeof(sigLoadTop),  Mid_LoadLoop_Top,         "LoadLoop_Top");
    AddMidHook   (0x00BD763A, sigLoadUnl,  sizeof(sigLoadUnl),  Mid_LoadLoop_AfterUnlock, "LoadLoop_Yield");
    g_loadReady = ResolveRhi<decltype(g_loadReady)>("F4RHI_LoadReady");
    const uint8_t sigLoadEnd[] = {0x44,0x89,0x41,0x68,0xBA,0xFF,0xFF,0xFF,0xFF,0x48,0x8B,0x49,0x60};
    if (g_loadReady) AddMidHook(0x00BD5150, sigLoadEnd, sizeof(sigLoadEnd), Mid_LoadReady, "JobList::LoadReady");
    AddMidHook   (0x00C33474, sigSwap3,    sizeof(sigSwap3),    Mid_Swap_MenuScale3,  "Swap_MenuScale3");
    AddMidHook   (0x00C334FA, sigSwap2,    sizeof(sigSwap2),    Mid_Swap_MenuScale2,  "Swap_MenuScale2");
    AddInlineHook(0x00A3CE30, sigI3DRnd,   sizeof(sigI3DRnd),   reinterpret_cast<void*>(Hook_I3D_RenderPrepassesAndMenus), g_hkI3DRenderPre, "I3D::RenderPrepasses");
    AddMidHook   (0x01839EF2, sigRtmFull,  sizeof(sigRtmFull),  Mid_RTM_ForceFull,    "RTM_ForceFull");
    AddMidHook   (0x021C2D68, sigFlare,    sizeof(sigFlare),    Mid_LensFlare_Copy,   "LensFlare_Scale");
    AddInlineHook(0x00B069D0, sigDispOpt,  sizeof(sigDispOpt),  reinterpret_cast<void*>(Hook_SendDisplayOptions),    g_hkSendDisplayOpts,  "SendDisplayOptions");
    AddInlineHook(0x00B08270, sigOptChg,   sizeof(sigOptChg),   reinterpret_cast<void*>(Hook_OnSettingsValueChange), g_hkOnSettingsChange, "OnSettingsValueChange");
    AddMidHook   (0x021F3149, sigMvClr,    sizeof(sigMvClr),    Mid_MV_Clear,         "MV_Clear");
    AddMidHook   (0x021D8593, sigMvLod,    sizeof(sigMvLod),    Mid_MV_LOD,           "MV_LOD");
    AddMidHook   (0x0222134F, sigMvWind,   sizeof(sigMvWind),   Mid_MV_WindBatch,     "MV_WindBatch");
    const uint8_t sigClock[] = {0x01,0x8F,0x20,0x06,0x00,0x00};
    if (AddMidHook(0x010E9E62, sigClock, sizeof(sigClock), Mid_ScriptClock, "GameVM::UpdateTime"))
        AddInlineHook(0x0165BA10, sigTimer, sizeof(sigTimer), reinterpret_cast<void*>(Hook_BSTimerUpdate), g_hkTimerUpdate, "BSTimer::Update");
    const uint8_t sigCleanup[] = {0x48,0x8B,0x78,0x50,0x48,0x85,0xFF,0x75,0x14,0x48,0x8B,0x8E,0xC8,0,0,0};
    AddMidHook(0x004CB273, sigCleanup, sizeof(sigCleanup), Mid_CellFallback, "Cell::EmptyProvider");
}
