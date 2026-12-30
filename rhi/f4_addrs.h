// Centralized Fallout 4 executable RVAs & struct offsets for f4rhi.dll.
// Supports both Fallout 4 PC 1.10.163 (upstream f4_decomp) and Fallout 4 PC 1.11.240.0 (Steam).
// Any RVA left at 0 is treated as unavailable (f4addr::Ptr returns nullptr), preventing wrong-version memory access.
#pragma once
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include "f4_extern_addrs.h"

namespace f4addr {

struct Table {
    int version; // 0 = unknown/test, 110 = 1.10.163, 111 = 1.11.240.0

    // Core renderer / graphics globals (RVAs from Fallout4.exe base)
    size_t rendererDataPtr;        // BSGraphics::RendererData** (1.10: 0x609bf80, 1.11: 0x38e13a0)
    size_t presentBarrier;         // volatile unsigned (1.10: 0x609bfa0, 1.11: 0x38e13c0)
    size_t rendererLock;           // RTL_CRITICAL_SECTION (1.10: 0x61e2e90; 1.11: RendererData + 0x2580 -> dynamic)
    size_t rendererLockInRdOff;    // offset inside RendererData if non-zero (1.11: 0x2580)
    size_t nvapiInit;              // bool bNvAPIInitialized (1.10: 0x61e2ec8; 1.11: RendererData + 0x25b8 -> dynamic)
    size_t nvapiInitInRdOff;       // offset inside RendererData if non-zero (1.11: 0x25b8)
    size_t mainContextPtr;         // BSGraphics::Context** (1.10: 0x61ddc68, 1.11: 0x38e1398)
    size_t tlsIndex;               // uint32_t _tls_index (1.10: 0x6a8cb20, 1.11: 0x3e73018)
    size_t tlsContextOff;          // offset in TLS block for BSGraphics::Context* (1.10: 0x2d00?, 1.11: 0xb20)
    size_t renderTargetManager;    // BSGraphics::RenderTargetManager (1.10: 0x384fd30, 1.11: 0x2f4d750)
    size_t gfxState;               // BSGraphics::State (1.10: 0x6541ef0, 1.11: 0x3d871a0)
    size_t gfxStateOffsetX;        // +0x04
    size_t gfxStateFrameCount;     // +0x98 (1.10: 0x6541f88, 1.11: 0x3d87238)
    size_t gfxStateLogInt;         // +0xA8 (1.10: 0x6541f98, 1.11: 0x3d87248)
    size_t gfxStateResetFlag;      // +0x3B1 (1.10: 0x65422a1)

    // RenderTargetManager struct offsets
    size_t rtmRtIds;               // 1.10: 3524 (0xdc4), 1.11: 3572 (0xdf4)
    size_t rtmDsIds;               // 1.10: 3924 (0xf54), 1.11: 3972 (0xf84)
    size_t rtmRatios;              // 1.10: 0xf88, 1.11: 0xfb8
    size_t rtmHeld;                // 1.10: 0xfa5, 1.11: 0xfe2
    size_t rtmDynVp;               // 1.10: 0xfa7, 1.11: 0xfe4
    size_t rtmPipboyCount;         // 1.10: 0xfb4, 1.11: 0xfe8

    // Engine struct member offsets that shifted between 1.10.163 and 1.11.240.0
    size_t ssnSunLightOff;         // ShadowSceneNode::sunLight (1.10: 0x1f8, 1.11: 0x210)
    size_t uiMenuCountOff;         // UI menu count / map (1.10: 0x1a0, 1.11: 0x1a8)
    size_t uiPauseCountOff;        // UI::numPauseGame (1.10: 0x1e0, 1.11: 0x1e0)
    size_t uiFreezeCountOff;       // UI::numFreezeFrame (1.10: 0x1f0, 1.11: 0x1ec)
    size_t uiPauseCapturedOff;     // UI pause screenshot captured bool (1.10: 0x24a, 1.11: 0x25a)

    // VTables (RVAs from Fallout4.exe base)
    size_t vtLightingProperty;     // BSLightingShaderProperty (1.10: 0x30859f8, 1.11: 0x29037b8)
    size_t vtEffectProperty;       // BSEffectShaderProperty   (1.10: 0x30857c8, 1.11: 0x29032e0)
    size_t vtGlowMaterial;         // BSLightingShaderMaterialGlowmap (1.10: 0x3095fa8, 1.11: 0x2913658)
    size_t vtNiNode;               // NiNode                   (1.10: 0x2e14818)
    size_t vtBSFadeNode;           // BSFadeNode               (1.10: 0x3085ee8)

    // Scene / DrawWorld / Shadow / Lighting globals
    size_t shadowSceneNodePtr;     // ShadowSceneNode**        (1.10: 0x6721b70)
    size_t bInterior;              // uint8_t                  (1.10: 0x6721bc4)
    size_t sunMatrix;              // float[16]                (1.10: 0x6721c30)
    size_t bSunNotDrawn;           // uint8_t                  (1.10: 0x6721f58)
    size_t imageSpaceMgrPtr;       // ImageSpaceManager**      (1.10: 0x67220e8)
    size_t distantObjRendererPtr;  // BSDistantObjectInstanceRenderer** (1.10: 0x6723068)
    size_t focusedShadowLights;    // uint32_t                 (1.10: 0x67231d0)
    size_t nearZ;                  // float                    (1.10: 0x672325c)
    size_t farZ;                   // float                    (1.10: 0x6723260)
    size_t drawWorldDestTarget;    // int                      (1.10: 0x6723268)
    size_t bTiledLighting;         // uint8_t                  (1.10: 0x672327c)
    size_t fpCameraPtr;            // NiCamera**               (1.10: 0x67232f8)
    size_t bWorldEffectsActive;    // uint8_t                  (1.10: 0x38c5200)
    size_t lastActiveEffectIdx;    // int                      (1.10: 0x38c5204)
    size_t hairLightingParams;     // float[]                  (1.10: 0x38c4d60)
    size_t skinPaletteThreshold;   // float                    (1.10: 0x2c68f70)

    // World / Player / UI / Timer / Main globals
    size_t playerPtr;              // PlayerCharacter**        (1.10: 0x5aa4388)
    size_t tesPtr;                 // TES**                    (1.10: 0x5aa4288)
    size_t mainObjPtr;             // Main**                   (1.10: 0x5aa4278)
    size_t lodRootPtr;             // NiNode**                 (1.10: 0x5aa4168)
    size_t bGameLoaded;            // bool                     (1.10: 0x5aa425d)
    size_t bMainFlag267;           // uint8_t                  (1.10: 0x5aa4267)
    size_t bDrawingPause;          // uint8_t                  (1.10: 0x5aa467d)
    size_t bLoadingScreen;         // uint8_t                  (1.10: 0x5adbe0f)
    size_t worldObjPtr;            // void**                   (1.10: 0x5adb420)
    size_t uiPtr;                  // UI**                     (1.10: 0x58d0898)
    size_t playerCameraPtr;        // PlayerCamera**           (1.10: 0x58ceb28)
    size_t grassManagerPtr;        // BGSGrassManager**        (1.10: 0x58d0a98)
    size_t terrainManagerPtr;      // BGSTerrainManager**      (1.10: 0x5a54488)
    size_t ioManagerPtr;           // IOManager**              (1.10: 0x5fff088)
    size_t timerAppDelta;          // float BSTimer+0x10       (1.10: 0x5b5b6d0)
    size_t timerRealDelta;         // float BSTimer+0x14       (1.10: 0x5b5b6d4)
    size_t taskQueuePtr;           // void**                   (1.10: 0x5ac64f0)
    size_t taskQueueLock;          // volatile long            (1.10: 0x5ac6528)
    size_t texRangeFloat;          // float                    (1.10: 0x5ac65a8)
    size_t texBrakeFlag;           // uint8_t                  (1.10: 0x5ac65dc)
    size_t texListHeadPtr;         // void**                   (1.10: 0x5c08f60)

    // INI Settings (RVAs of the value field unless noted)
    size_t iniUseCombined;         // bool  bUseCombinedObjects:General  (1.10: 0x36e9c00, 1.11: 0x2ee42c8)
    size_t iniUsePreCulled;        // bool  bUsePreCulledObjects:Display (1.10: 0x38c7890, 1.11: 0x2f976b8)
    size_t iniIntroSequenceVal;    // char* sIntroSequence:General+8     (1.10: 0x378a840, 1.11: 0x2f31d30)
    size_t iniTiledLighting;       // bool  bComputeShaderDeferredTiledLighting (1.10: 0x38c9410, 1.11: 0x2f97bc8)
    size_t iniSaoEnable;           // bool  bSAOEnable:Display           (1.10: 0x38c9b28, 1.11: 0x2f986d0)
    size_t iniSettingObj378e610;   // SettingT* (1.10: 0x378e610)
    size_t iniBatchedCulling;      // bool  (1.10: 0x384e778)
    size_t iniSunShadowsOn;        // bool  (1.10: 0x38c938c)
    size_t iniFov1stPerson;        // float fDefault1stPersonFOV:Display (1.10: 0x384e990, 1.11: 0x2f4cf78)
    size_t iniFovWorld;            // float fDefaultWorldFOV:Display     (1.10: 0x384e978, 1.11: 0x2f4cf60)
    size_t iniGridsToLoad;         // int   uGridsToLoad:General         (1.10: 0x36d9b50, 1.11: 0x2edd680)
    size_t iniGrassStartFade;      // float fGrassStartFadeDistance      (1.10: 0x36d8b68, 1.11: 0x2edd198)
    size_t iniProgressiveAttach;   // bool  bProgressiveCellAttach       (1.10: 0x36d9b90, 1.11: 0x2edd6b0)
    size_t iniProgressiveRemove;   // bool  bProgressiveCellRemove       (1.10: 0x36d9ba8)
    size_t iniPostProcessMs;       // uint  iPostProcessMilliseconds     (1.10: 0x384dce0, 1.11: 0x2f4cd28)
    size_t iniTexLeastSpeed;       // float (1.10: 0x3791ea8)
    size_t iniLoadHoldFloat;       // float (1.10: 0x36d4ab0)

    // Game functions called by f4rhi.dll (RVAs, 0 = disabled)
    size_t fnConsoleCmd;           // (1.10: 0x125b4a0)
    size_t fnTogglePauseMenu;      // (1.10: 0xb7f980)
    size_t fnTogglePipboyLight;    // (1.10: 0xeb9380)
    size_t fnMaterialRead;         // BSShaderData::LoadBinary, a material file's reader (1.10: 0x27bf030)
    size_t callMaterialRead;       // ... and the one call of it (1.10: 0x1c9cb18)
    size_t fnCellGridGet;          // (1.10: 0x1d2d00)
    size_t fnCellGetCoords;        // (1.10: 0x3b1080)
    size_t fnCellExtraList;        // (1.10: 0x99210)
    size_t fnGrassLoadType;        // (1.10: 0x192910)
    size_t fnGrassAddGroup;        // (1.10: 0x1cc3670)
    size_t fnGrassRemoveGroup;     // (1.10: 0x1cc4400)
    size_t fnGrassUpdateDist;      // (1.10: 0x191d60)
    size_t fnCellStep;             // (1.10: 0x1d38e0)
    size_t jobTableBegin;          // (1.10: 0x3788d80)
    size_t jobTableEnd1;           // (1.10: 0x37891f0)
    size_t jobTableBegin2;         // (1.10: 0x3789268)
    size_t jobTableEnd2;           // (1.10: 0x37892a8)
    size_t jobSignalRenderOk;      // (1.10: 0xcbd640)
};

inline char* ExeBase() {
    static char* const base = reinterpret_cast<char*>(GetModuleHandleA(nullptr));
    return base;
}

inline size_t ExeSize() {
    static size_t sz = []() -> size_t {
        const char* b = ExeBase();
        if (!b) return 0;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(b);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(b + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        return nt->OptionalHeader.SizeOfImage;
    }();
    return sz;
}

inline const Table& Get() {
    static const Table t = []() -> Table {
        Table x = {};
        const size_t sz = ExeSize();
        if (f4ext::Get().ok) {
            // Fallout 4 PC Steam 1.11.240.0
            x.version = 111;
            x.rendererDataPtr      = 0x38E13A0;
            x.presentBarrier       = 0x38E13C0;
            x.rendererLock         = 0;
            x.rendererLockInRdOff  = 0x2580;
            x.nvapiInit            = 0;
            x.nvapiInitInRdOff     = 0x25B8;
            x.mainContextPtr       = 0x38E1398;
            x.tlsIndex             = 0x3E73018;
            x.tlsContextOff        = 0xB20;
            x.renderTargetManager  = 0x2F4D750;
            x.gfxState             = 0x3D871A0;
            x.gfxStateOffsetX      = 0x3D871A4;
            x.gfxStateFrameCount   = 0x3D87238;
            x.gfxStateLogInt       = 0x3D8724C; // TaaState (+0xAC in 1.11)
            x.gfxStateResetFlag    = 0x3D87551; // +0x3B1

            x.rtmRtIds             = 0xDF4; // 3572
            x.rtmDsIds             = 0xF84; // 3972
            x.rtmRatios            = 0xFB8;
            x.rtmHeld              = 0xFE1; // verified in FUN_141d31b90 (0x01839FBD: bUseLowest)
            x.rtmDynVp             = 0xFE4;
            x.rtmPipboyCount       = 0xFE8;

            x.ssnSunLightOff       = 0x208; // verified in DeferredLightsImpl 0x021F5CD3 & Render_PreUI 0x021FA188 (+0x10 vs 1.10)
            x.uiMenuCountOff       = 0x1A8; // shifted +0x08
            x.uiPauseCountOff      = 0x1E0;
            x.uiFreezeCountOff     = 0x1EC; // verified in UI::IsFreezeFrame 0x01A80480
            x.uiPauseCapturedOff   = 0x25A; // shifted +0x10 (verified in DrawGamePause 0x00C39D59)

            x.vtLightingProperty   = 0x29037B8;
            x.vtEffectProperty     = 0x29032E0;
            x.vtGlowMaterial       = 0x2913658;
            x.vtNiNode             = 0x26849B8;
            x.vtBSFadeNode         = 0x2903BA8;

            x.shadowSceneNodePtr   = 0x3E5DF60;
            x.bInterior            = 0x3E5DFB4; // verified in SetInterior 0x02182350
            x.sunMatrix            = 0x3E5E020;
            x.bSunNotDrawn         = 0x3E5E348; // verified in Render_PreUI 0x021F9CA2
            x.imageSpaceMgrPtr     = 0x3E5E4B0;
            x.distantObjRendererPtr= 0x3E5F530;
            x.focusedShadowLights  = 0x3E621A8;
            x.nearZ                = 0x3E62234;
            x.farZ                 = 0x3E62238;
            x.drawWorldDestTarget  = 0x3E62240;
            x.bTiledLighting       = 0x3E62254;
            x.fpCameraPtr          = 0x3E622D0;
            x.bWorldEffectsActive  = 0x2F97690;
            x.lastActiveEffectIdx  = 0x2F97694;

            x.playerPtr            = 0x32DD370;
            x.tesPtr               = 0x32DD158;
            x.mainObjPtr           = 0x32DD130;
            x.lodRootPtr           = 0x32DD100;
            x.bGameLoaded          = 0x32DD0FB; // DAT_145aa425d (bGameDataLoaded; 0x32DD0FA is bWorldLoaded)
            x.bMainFlag267         = 0x32DD63C; // freeze-frame active byte in DrawWorld_And_UI
            x.bDrawingPause        = 0x32DD63D;
            x.bLoadingScreen       = 0x3313037; // verified in LoadingMenu::Render 0x010678DF
            x.worldObjPtr          = 0x32DD158; // TES* (non-null once game data is loaded)
            x.uiPtr                = 0x30E8930;
            x.playerCameraPtr      = 0x30E6E58;
            x.terrainManagerPtr    = 0x3269198;
            x.ioManagerPtr         = 0x356F028; // verified in Main::OnIdle 0x00C33F68
            x.timerAppDelta        = 0x339F430;
            x.timerRealDelta       = 0x339F434;
            x.texRangeFloat        = 0x32FF848;
            x.texBrakeFlag         = 0x32FF87C;

            x.iniUseCombined       = 0x2EE42C8;
            x.iniUsePreCulled      = 0x2F976B8;
            x.iniIntroSequenceVal  = 0x2F31D30;
            x.iniTiledLighting     = 0x2F97BC8;
            x.iniSaoEnable         = 0x2F986D0;
            x.iniSettingObj378e610 = 0x2F321B0;
            x.iniBatchedCulling    = 0x2F4CE90; // verified in BatchedCulling 0x017DE920
            x.iniSunShadowsOn      = 0x2F97B44;
            x.iniFov1stPerson      = 0x2F4CF78;
            x.iniFovWorld          = 0x2F4CF60;
            x.iniGridsToLoad       = 0x2EDD680;
            x.iniGrassStartFade    = 0x2EDD198;
            x.iniProgressiveAttach = 0x2EDD6B0;
            x.iniProgressiveRemove = 0x2EDD6C8;
            x.iniPostProcessMs     = 0x2F4CD28;
            x.iniTexLeastSpeed     = 0x2F33400;
            x.iniLoadHoldFloat     = 0x2EDADF0;

            x.fnConsoleCmd         = 0x1036250;
            x.fnTogglePauseMenu    = 0x0AD2EB0;
            x.fnTogglePipboyLight  = 0x0D76930;
            x.fnMaterialRead       = 0x216BF20;
            x.callMaterialRead     = 0x17A95E0;
            // Another build of it: the addresses (all above 0x10000; the rest are offsets in structures) through its address file
            static_assert(offsetof(Table, rendererDataPtr) == sizeof(size_t) && sizeof(Table) % sizeof(size_t) == 0, "Table: one int, then size_t only");
            if (!f4ext::Get().steam) for (size_t* p = &x.rendererDataPtr; p < reinterpret_cast<size_t*>(&x + 1); ++p) if (*p > 0x10000) *p = f4ext::Map(*p);
            return x;
        }
        if (sz > 0x6000000u) {
            // Fallout 4 PC 1.10.163
            x.version = 110;
            x.rendererDataPtr      = 0x609BF80;
            x.presentBarrier       = 0x609BFA0;
            x.rendererLock         = 0x61E2E90;
            x.nvapiInit            = 0x61E2EC8;
            x.mainContextPtr       = 0x61DDC68;
            x.tlsIndex             = 0x6A8CB20;
            x.tlsContextOff        = 0; // 1.10 uses GameThreadLocal directly
            x.renderTargetManager  = 0x384FD30;
            x.gfxState             = 0x6541EF0;
            x.gfxStateOffsetX      = 0x6541EF4;
            x.gfxStateFrameCount   = 0x6541F88;
            x.gfxStateLogInt       = 0x6541F98;
            x.gfxStateResetFlag    = 0x65422A1;

            x.rtmRtIds             = 3524;
            x.rtmDsIds             = 3924;
            x.rtmRatios            = 0xF88;
            x.rtmHeld              = 0xFA5;
            x.rtmDynVp             = 0xFA7;
            x.rtmPipboyCount       = 0xFB4;

            x.ssnSunLightOff       = 0x1F8;
            x.uiMenuCountOff       = 0x1A0;
            x.uiPauseCountOff      = 0x1E0;
            x.uiFreezeCountOff     = 0x1F0;
            x.uiPauseCapturedOff   = 0x24A;

            x.vtLightingProperty   = 0x30859F8;
            x.vtEffectProperty     = 0x30857C8;
            x.vtGlowMaterial       = 0x3095FA8;
            x.vtNiNode             = 0x2E14818;
            x.vtBSFadeNode         = 0x3085EE8;

            x.shadowSceneNodePtr   = 0x6721B70;
            x.bInterior            = 0x6721BC4;
            x.sunMatrix            = 0x6721C30;
            x.bSunNotDrawn         = 0x6721F58;
            x.imageSpaceMgrPtr     = 0x67220E8;
            x.distantObjRendererPtr= 0x6723068;
            x.focusedShadowLights  = 0x67231D0;
            x.nearZ                = 0x672325C;
            x.farZ                 = 0x6723260;
            x.drawWorldDestTarget  = 0x6723268;
            x.bTiledLighting       = 0x672327C;
            x.fpCameraPtr          = 0x67232F8;
            x.bWorldEffectsActive  = 0x38C5200;
            x.lastActiveEffectIdx  = 0x38C5204;
            x.hairLightingParams   = 0x38C4D60;
            x.skinPaletteThreshold = 0x2C68F70;

            x.playerPtr            = 0x5AA4388;
            x.tesPtr               = 0x5AA4288;
            x.mainObjPtr           = 0x5AA4278;
            x.lodRootPtr           = 0x5AA4168;
            x.bGameLoaded          = 0x5AA425D;
            x.bMainFlag267         = 0x5AA4267;
            x.bDrawingPause        = 0x5AA467D;
            x.bLoadingScreen       = 0x5ADBE0F;
            x.worldObjPtr          = 0x5ADB420;
            x.uiPtr                = 0x58D0898;
            x.playerCameraPtr      = 0x58CEB28;
            x.grassManagerPtr      = 0x58D0A98;
            x.terrainManagerPtr    = 0x5A54488;
            x.ioManagerPtr         = 0x5FFF088;
            x.timerAppDelta        = 0x5B5B6D0;
            x.timerRealDelta       = 0x5B5B6D4;
            x.taskQueuePtr         = 0x5AC64F0;
            x.taskQueueLock        = 0x5AC6528;
            x.texRangeFloat        = 0x5AC65A8;
            x.texBrakeFlag         = 0x5AC65DC;
            x.texListHeadPtr       = 0x5C08F60;

            x.iniUseCombined       = 0x36E9C00;
            x.iniUsePreCulled      = 0x38C7890;
            x.iniIntroSequenceVal  = 0x378A840;
            x.iniTiledLighting     = 0x38C9410;
            x.iniSaoEnable         = 0x38C9B28;
            x.iniSettingObj378e610 = 0x378E610;
            x.iniBatchedCulling    = 0x384E778;
            x.iniSunShadowsOn      = 0x38C938C;
            x.iniFov1stPerson      = 0x384E990;
            x.iniFovWorld          = 0x384E978;
            x.iniGridsToLoad       = 0x36D9B50;
            x.iniGrassStartFade    = 0x36D8B68;
            x.iniProgressiveAttach = 0x36D9B90;
            x.iniProgressiveRemove = 0x36D9BA8;
            x.iniPostProcessMs     = 0x384DCE0;
            x.iniTexLeastSpeed     = 0x3791EA8;
            x.iniLoadHoldFloat     = 0x36D4AB0;

            x.fnConsoleCmd         = 0x125B4A0;
            x.fnTogglePauseMenu    = 0xB7F980;
            x.fnTogglePipboyLight  = 0xEB9380;
            x.fnMaterialRead       = 0x27BF030;
            x.callMaterialRead     = 0x1C9CB18;
            x.fnCellGridGet        = 0x1D2D00;
            x.fnCellGetCoords      = 0x3B1080;
            x.fnCellExtraList      = 0x99210;
            x.fnGrassLoadType      = 0x192910;
            x.fnGrassAddGroup      = 0x1CC3670;
            x.fnGrassRemoveGroup   = 0x1CC4400;
            x.fnGrassUpdateDist    = 0x191D60;
            x.fnCellStep           = 0x1D38E0;
            x.jobTableBegin        = 0x3788D80;
            x.jobTableEnd1         = 0x37891F0;
            x.jobTableBegin2       = 0x3789268;
            x.jobTableEnd2         = 0x37892A8;
            x.jobSignalRenderOk    = 0xCBD640;
            return x;
        }
        // Another program (the offline tests): no address of the game's, but the offsets inside the structures it hands over, as 1.10.163 has them
        x.rtmRtIds = 3524; x.rtmDsIds = 3924; x.rtmRatios = 0xF88; x.rtmHeld = 0xFA5; x.rtmDynVp = 0xFA7; x.rtmPipboyCount = 0xFB4;
        return x;
    }();
    return t;
}

template <typename T>
inline T* Ptr(size_t rva) {
    if (!rva || rva >= ExeSize()) return nullptr;
    return reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(ExeBase()) + rva);
}

inline const char* CPtr(size_t rva) {
    if (!rva || rva >= ExeSize()) return nullptr;
    return ExeBase() + rva;
}

inline bool* NvApiInitFlag() {
    const auto& a = Get();
    if (a.nvapiInit) return Ptr<bool>(a.nvapiInit);
    if (a.nvapiInitInRdOff && a.rendererDataPtr) {
        char** pp = Ptr<char*>(a.rendererDataPtr);
        if (pp && *pp) return reinterpret_cast<bool*>(*pp + a.nvapiInitInRdOff);
    }
    return nullptr;
}

inline const RTL_CRITICAL_SECTION* RendererLockPtr() {
    const auto& a = Get();
    if (a.rendererLock) return Ptr<RTL_CRITICAL_SECTION>(a.rendererLock);
    if (a.rendererLockInRdOff && a.rendererDataPtr) {
        char** pp = Ptr<char*>(a.rendererDataPtr);
        if (pp && *pp) return reinterpret_cast<const RTL_CRITICAL_SECTION*>(*pp + a.rendererLockInRdOff);
    }
    return nullptr;
}

} // namespace f4addr
