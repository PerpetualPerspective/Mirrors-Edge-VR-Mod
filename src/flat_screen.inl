// Flat virtual screen: how a mono frame (menus, pause, loading, videos, any non-stereo screen) is
// presented, and how Touch controllers drive the game's menus while it is shown.
//
// World mode (default) places one quad in LOCAL space in front of the head's yaw when the flat
// frame first appears, and keeps it there: the player can look around it, lean in, and the
// game camera stops following the head so the picture does not turn inside a fixed frame. It is
// placed again after a stereo stretch, on the recenter action, and when the tracking origin
// jumps. Head mode keeps the original head-locked quad. Nothing is drawn behind the screen, so
// the runtime shows a dark void. Included after the configuration code; called from the frame
// loop through the forward declarations at the top of d3d9.cpp.
#include "flat_screen_math.h"
#include "cutscene_state.h"
#include "vr_menu_state.h"

// ---- settings (mevr.ini and VR settings > Calibration and menu > Flat screen) ----
static int   g_flatMode = 0;              // 0 world-locked, 1 head-locked
static float g_flatDistance = 2.0f;       // metres from the eyes
static float g_flatWidth = 2.0f;          // metres; height follows the frame's aspect
static float g_flatHeight = -0.1f;        // metres from eye level to the screen centre
static bool  g_flatMenuControls = true;   // Touch controllers become a menu pad on menu screens
static int   g_cutsceneMode = 0;          // 0 flat: in-engine cutscenes on this screen; 1 stereo
static const float kFlatDistanceMin = 1.0f, kFlatDistanceMax = 4.0f;
static const float kFlatWidthMin = 1.0f, kFlatWidthMax = 5.0f;
static const float kFlatHeightMin = -0.5f, kFlatHeightMax = 0.5f;

// ---- runtime state; Present thread only ----
static mevr::FlatPlacement g_flatPlacement;
static mevr::FlatVec3      g_flatLastHead;
static bool                g_flatHaveLastHead = false;
static XrSpace             g_flatPlacementSpace = XR_NULL_HANDLE;
static LONG                g_flatRecenterSerial = -1;
static bool                g_flatShown = false;        // the flat layer was submitted this frame
static bool                g_flatOwnsHead = false;     // world screen: head does not turn the game
static bool                g_flatMenuWanted = false;
static bool                g_flatCutscenePad = false;  // cutscene pad: only Back (skip) and Start
static mevr::CutsceneDetector g_cutscene;
static mevr::FlatMenuGate  g_flatMenuGate;

static bool FlatScreenLoadSetting(const char* key, const char* val)
{
    char* end = nullptr;
    auto number = [&](float lo, float hi, float* out) {
        const float v = strtof(val, &end);
        if (end == val || *end || !std::isfinite(v) || v < lo || v > hi) return false;
        *out = v; return true;
    };
    if (!_stricmp(key, "FlatScreenMode")) {
        if (!_stricmp(val, "world")) { g_flatMode = 0; return true; }
        if (!_stricmp(val, "head"))  { g_flatMode = 1; return true; }
        return false;
    }
    if (!_stricmp(key, "FlatScreenDistance")) return number(kFlatDistanceMin, kFlatDistanceMax, &g_flatDistance);
    if (!_stricmp(key, "FlatScreenWidth"))    return number(kFlatWidthMin, kFlatWidthMax, &g_flatWidth);
    if (!_stricmp(key, "FlatScreenHeight"))   return number(kFlatHeightMin, kFlatHeightMax, &g_flatHeight);
    if (!_stricmp(key, "FlatScreenMenuControls")) {
        bool b = false;
        if (!SettingBool(val, &b)) return false;
        g_flatMenuControls = b; return true;
    }
    if (!_stricmp(key, "CutsceneMode")) {
        if (!_stricmp(val, "flat"))   { g_cutsceneMode = 0; return true; }
        if (!_stricmp(val, "stereo")) { g_cutsceneMode = 1; return true; }
        return false;
    }
    return false;
}

static void FlatScreenSaveEdits(std::vector<mevr::IniEdit>* edits)
{
    auto number = [&](const char* k, float v) { char s[48]; sprintf_s(s, "%.3g", (double)v); edits->push_back({k, s}); };
    edits->push_back({"FlatScreenMode", g_flatMode == 1 ? "head" : "world"});
    number("FlatScreenDistance", g_flatDistance);
    number("FlatScreenWidth", g_flatWidth);
    number("FlatScreenHeight", g_flatHeight);
    edits->push_back({"FlatScreenMenuControls", g_flatMenuControls ? "on" : "off"});
    edits->push_back({"CutsceneMode", g_cutsceneMode == 1 ? "stereo" : "flat"});
}

static void FlatScreenRestoreDefaults()
{
    g_flatMode = 0; g_flatDistance = 2.0f; g_flatWidth = 2.0f; g_flatHeight = -0.1f;
    g_flatMenuControls = true;
    g_cutsceneMode = 0;
    g_flatPlacement.valid = false;
}

// Any change to the geometry takes effect at once: the anchor is dropped and taken again in
// front of wherever the player is looking now, which is also what makes tuning it in the
// headset immediate.
static void FlatScreenSettingsChanged() { g_flatPlacement.valid = false; }

// Called when g_xrSpace is replaced (XrCheckLocalGravity): any world-locked anchor was placed
// in the old space (which may have been upside down or differently oriented) and must be
// re-placed in front of the player in the new space.
static void FlatScreenSpaceSwapped()
{
    g_flatPlacement.valid = false;
    g_flatHaveLastHead = false;
    g_flatOwnsHead = false;
    g_flatPlacementSpace = XR_NULL_HANDLE;
}

static bool FlatLocateHead(XrTime when, mevr::FlatVec3* position, mevr::FlatQuat* orientation)
{
    if (g_viewSpace == XR_NULL_HANDLE || g_xrSpace == XR_NULL_HANDLE || !when) return false;
    XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
    if (XR_FAILED(xrLocateSpace(g_viewSpace, g_xrSpace, when, &loc))) return false;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if ((loc.locationFlags & need) != need) return false;
    *position = { loc.pose.position.x, loc.pose.position.y, loc.pose.position.z };
    *orientation = { loc.pose.orientation.x, loc.pose.orientation.y, loc.pose.orientation.z, loc.pose.orientation.w };
    return true;
}

// Fills space, pose and size of the flat quad for this frame. `aspect` is the captured frame's
// width / height; the picture keeps it inside a 16:9 box FlatScreenWidth metres wide.
static void FlatScreenFillQuad(XrTime when, float aspect, XrCompositionLayerQuad* quad)
{
    float width = 0, height = 0;
    mevr::flatFitSize(g_flatWidth, aspect, &width, &height);
    quad->size = { width, height };

    if (g_flatPlacementSpace != g_xrSpace) {
        if (g_flatPlacementSpace != XR_NULL_HANDLE && g_flatPlacement.valid)
            Log("[flat] reference space changed - screen placed again");
        g_flatPlacementSpace = g_xrSpace;
        g_flatPlacement.valid = false;
        g_flatHaveLastHead = false;
    }

    mevr::FlatVec3 head; mevr::FlatQuat headQ;
    const bool haveHead = g_flatMode == 0 && FlatLocateHead(when, &head, &headQ);
    if (haveHead) {
        const LONG serial = g_motionRecenterSerial;
        if (serial != g_flatRecenterSerial) {
            if (g_flatRecenterSerial >= 0 && g_flatPlacement.valid) Log("[flat] recenter - screen placed again");
            g_flatRecenterSerial = serial;
            g_flatPlacement.valid = false;
        }
        if (mevr::flatNeedsPlacement(g_flatPlacement, g_flatHaveLastHead, g_flatLastHead, head)) {
            float yaw = g_flatPlacement.yaw;   // straight up or down: keep the last facing
            mevr::flatHeadYaw(headQ, &yaw);
            const bool jumped = g_flatPlacement.valid;
            g_flatPlacement = mevr::flatPlace(head, yaw, g_flatDistance, g_flatHeight);
            Log("[flat] screen placed%s: yaw %.1f deg, %.2f m away, %.2f m %s eye level, %.2f x %.2f m"
                " (%.0f deg wide), head (%.2f, %.2f, %.2f)",
                jumped ? " again after a tracking-origin jump" : "",
                (double)(g_flatPlacement.yaw * 57.2957795f), (double)g_flatDistance,
                (double)fabsf(g_flatHeight), g_flatHeight < 0 ? "below" : "above",
                (double)width, (double)height, (double)mevr::flatWidthDegrees(width, g_flatDistance),
                (double)head.x, (double)head.y, (double)head.z);
        }
        g_flatLastHead = head;
        g_flatHaveLastHead = true;
    }

    if (g_flatMode == 0 && g_flatPlacement.valid && g_xrSpace != XR_NULL_HANDLE) {
        quad->space = g_xrSpace;
        quad->pose.position = { g_flatPlacement.centre.x, g_flatPlacement.centre.y, g_flatPlacement.centre.z };
        quad->pose.orientation = { g_flatPlacement.orientation.x, g_flatPlacement.orientation.y,
                                   g_flatPlacement.orientation.z, g_flatPlacement.orientation.w };
        g_flatOwnsHead = true;
        return;
    }
    // Head-locked: the original presentation, and the fallback while the head pose is unknown.
    const mevr::FlatQuat q = mevr::flatScreenOrientation(0.f, mevr::flatFacingTilt(g_flatHeight, g_flatDistance));
    quad->space = (g_viewSpace != XR_NULL_HANDLE) ? g_viewSpace : g_xrSpace;
    quad->pose.position = { 0.0f, g_flatHeight, -g_flatDistance };
    quad->pose.orientation = { q.x, q.y, q.z, q.w };
    g_flatOwnsHead = false;
}

static const char* FlatScreenLayerName()
{
    return g_flatOwnsHead ? "world-locked screen - FLAT" : "head-locked quad - FLAT";
}

// Once per XR frame, after the layer choice. layerKind: 1 stereo projection, 0 flat quad, 2 none.
// Is the player placed in a level? The pawn's cached camera is the first test, but it is only
// written by the pawn's own CalcCamera: through a cutscene that opens a level the CameraActor
// is the view target, so the cache stays at the origin for the whole scene (measured
// 2026-11-27 on fakexr: Tutorial_p's opening cutscene read camera -1/0 UU until it ended).
// The pawn's Location is the fallback for that case. Distances are reported for the log.
static bool FlatLevelLive(float* camDist, float* pawnDist)
{
    *camDist = *pawnDist = -1.f;
    float loc[3], fwd[3];
    if (GetCameraPose(loc, fwd)) *camDist = sqrtf(loc[0]*loc[0] + loc[1]*loc[1] + loc[2]*loc[2]);
    if (g_playerPawn && g_offActorLocation >= 0 &&
        SafeRead(g_playerPawn + g_offActorLocation, loc, sizeof(loc)))
        *pawnDist = sqrtf(loc[0]*loc[0] + loc[1]*loc[1] + loc[2]*loc[2]);
    return *camDist >= kVMMinCamDist || *pawnDist >= kVMMinCamDist;
}

// Placed in a level, stereo not armed yet: the seconds the positional-tracking centre can use
// to settle before VR comes on (see the caller in the frame loop).
static bool LoadInPlayerPlaced()
{
    if (!g_xrReady || g_autoDone || !g_playerPawn || !g_playerCtl || MenuPaused() == 1) return false;
    float camDist, pawnDist;
    return FlatLevelLive(&camDist, &pawnDist);
}

static void FlatScreenFrameEnd(int layerKind)
{
    if (layerKind == 0 || layerKind == 1) g_flatShown = layerKind == 0;
    if (layerKind == 1) {
        // Back in stereo: the next menu appears wherever the player faces then.
        g_flatPlacement.valid = false;
        g_flatHaveLastHead = false;
        g_flatOwnsHead = false;
    }
    // A frame with no layer at all (nothing captured yet) keeps the previous state, so a
    // one-frame gap cannot re-place the screen or hand the camera back to the head.

    // Menu screens get the menu pad; flat frames during live, unpaused gameplay (a death camera,
    // a game-owned sequence, a level whose stereo never armed) keep the gameplay mapping.
    //
    // ⚠️ A pawn alone does not mean gameplay: the title and main menu run in a level with a
    // spawned TdPlayerPawn and an unpaused world (measured 2026-11-26 on fakexr: pawn 1,
    // controller 1, paused 0 at the main menu). What the front end does not have is a placed
    // player - its camera sits at the world origin, the same test the view-matrix scan uses
    // (kVMMinCamDist) to recognise the menu. A level that has not placed the player yet reads
    // the same way, which only matters while it is still loading.
    int paused = -1;
    float camDist = -1.f, pawnDist = -1.f;
    bool live = false;
    if (g_playerPawn && g_playerCtl && (paused = MenuPaused()) != 1)
        live = FlatLevelLive(&camDist, &pawnDist);
    // A cutscene on the flat screen gets its own pad (cutscene_state.h): only skip and pause.
    const mevr::FlatPadMode mode = mevr::flatPadMode(g_flatShown, live, g_flatMenuControls, g_cutsceneFlat);
    const bool wanted = mode == mevr::FlatPadMode::Menu;
    const bool cutscenePad = mode == mevr::FlatPadMode::Cutscene;
    if (wanted != g_flatMenuWanted || cutscenePad != g_flatCutscenePad) {
        g_flatMenuWanted = wanted;
        g_flatCutscenePad = cutscenePad;
        Log("[flat] %s (flat %d, pawn %d, controller %d, paused %d, camera %.0f / pawn %.0f UU from origin)",
            wanted ? "menu controls ON - sticks navigate, A/trigger confirm, grips page"
                   : cutscenePad ? "cutscene controls ON - B or left stick tap skips, Menu or left stick hold pauses, nothing else"
                                 : "menu controls off - gameplay mapping",
            g_flatShown ? 1 : 0, g_playerPawn ? 1 : 0, g_playerCtl ? 1 : 0, paused, (double)camDist, (double)pawnDist);
    }
}

// The world screen holds the head while it is shown; a flat cutscene holds it from the frame it
// starts (in either screen mode) — including frame 0 of TdMove_Cutscene / bCinematicMode before
// CutsceneDetector's 2-frame debounce — so ApplyHeadTracking never overwrites the leveled pitch.
static bool FlatScreenOwnsHead() { return g_flatOwnsHead || g_cutsceneFlat || g_cutsceneHoldHead; }
static bool FlatScreenMenuInputWanted() { return g_flatMenuWanted; }
static bool FlatScreenCutscenePadWanted() { return g_flatCutscenePad; }

// ---- the cutscene theatre ----
//
// Evidence, from the user's Quest / Steam Link session of 2026-11-26: the opening cutscene read
// ViewTarget "CameraActor" with bCinematicMode, bCinemaDisableInputMove/Look and
// bIgnoreButtonInput set on every sample; the tutorial's scripted stops after stereo armed read
// bIgnoreMoveInput, bIgnoreLookInput and bIgnoreButtonInput together while Walking, with
// bCinematicMode clear and the pawn still the ViewTarget (the "scripted render head look" spans,
// where the script turned the view). All three are read here; cutscene_state.h decides.
// The game's own skip lock, TdPlayerController.bDisableSkipCutscenes, into g_cutsceneSkipLock
// (d3d9.cpp): -1 unknown, else 0/1.
// Diagnostic only - when it is set, Back reaches the game and SkipCutscene declines, so a
// scene that will not skip is the game's choice, not a dropped button.
static FlagRef g_cutsceneSkipRef{ -1, 0 };
static bool g_cutsceneSkipResolved = false;
static mevr::InteractCinematicFilter g_interactCineFilter;
static uintptr_t g_interactCinePawn = 0;

static void CutsceneReadSignals(mevr::CutsceneSignals* s, char* viewClass, size_t viewClassSize)
{
    viewClass[0] = 0;
    const uintptr_t ctl = g_playerCtl, pawn = g_playerPawn;
    s->controller = pawn && LooksLikePlayerController(ctl);
    if (!s->controller) { g_interactCineFilter.reset(); g_interactCinePawn = 0; return; }
    if (!g_cutsceneSkipResolved && g_gateCount > 0) {   // reflection is up once the gates are
        g_cutsceneSkipResolved = true;
        if (!LookupFlag("TdPlayerController", "bDisableSkipCutscenes", &g_cutsceneSkipRef))
            Log("[cine] bDisableSkipCutscenes not found - skip lock will read unknown");
    }
    uint32_t skipLock = 0;
    g_cutsceneSkipLock = g_cutsceneSkipRef.off >= 0 && ReadFlag(ctl, g_cutsceneSkipRef, &skipLock)
                             ? (skipLock ? 1 : 0) : -1;
    s->paused = MenuPaused();
    float camDist, pawnDist;
    s->live = FlatLevelLive(&camDist, &pawnDist);
    for (int i = 0; i < g_gateCount; ++i) {
        uint32_t v = 0;
        if (!ReadFlag(ctl, g_gates[i].ref, &v) || !v) continue;
        const char* n = g_gates[i].name;
        if (!_stricmp(n, "bCinematicMode")) s->cinematicMode = true;
        else if (!_stricmp(n, "bIgnoreMoveInput") || !_stricmp(n, "IgnoreMoveInput")) s->ignoreMove = true;
        else if (!_stricmp(n, "bIgnoreLookInput") || !_stricmp(n, "IgnoreLookInput")) s->ignoreLook = true;
        else if (!_stricmp(n, "bIgnoreButtonInput")) s->ignoreButtons = true;
    }
    uint32_t cam = 0, target = 0;
    if (g_offCtlCamera >= 0 && g_offCamViewTarget >= 0 &&
        SafeU32(ctl + g_offCtlCamera, &cam) && cam >= 0x10000 &&
        SafeU32(cam + g_offCamViewTarget, &target) && target >= 0x10000) {
        s->viewTargetKnown = true;
        s->viewTargetIsPawn = target == (uint32_t)pawn;
        uint32_t cls = 0;
        if (!s->viewTargetIsPawn && SafeU32(target + 0x34, &cls) && cls >= 0x10000)
            ReadObjName(cls, viewClass, viewClassSize);
    }
    uint8_t move = 255;
    if (g_offMoveState >= 0 && SafeRead(pawn + g_offMoveState, &move, 1)) s->moveState = move;

    // Keep Interact(39)-triggered pawn-camera locks (elevator buttons and rides) in stereo VR
    // with free head-look, while letting unprompted pawn-camera cutscenes (e.g. Chapter 6 intro)
    // play on the flat theatre screen. Physical button presses exit Interact(39) on tick 0 before
    // the render thread sees move 39, so bridge g_physButtonInteractFrame into the filter too.
    const bool pawnChanged = pawn != g_interactCinePawn;
    g_interactCinePawn = pawn;
    const uint8_t savedMove = s->moveState;
    if (g_frames - g_physButtonInteractFrame >= 0 && g_frames - g_physButtonInteractFrame <= 90 &&
        s->moveState != 93) {
        s->moveState = 39;
    }
    g_interactCineFilter.apply(s, g_frames, pawnChanged);
    s->moveState = savedMove;
}

// Applies one frame of evidence. Split from the reads so the state changes can be driven from
// the tests with no game.
static void CutsceneApply(const mevr::CutsceneSignals& s, const char* viewClass)
{
    mevr::CutsceneReason reason = mevr::CutsceneReason::None;
    const mevr::CutsceneEvidence evidence = mevr::cutsceneEvidence(s, &reason);
    const int edge = g_cutscene.update(evidence, reason);
    if (edge > 0) {
        g_cutsceneStartFrame = g_frames;
        // A pipe's absolute yaw reference must not outlive a scene that moved the player.
        g_climbYawRefOk = false; g_climbYawHold = 0;
        Log("*** [cine] cutscene start (%s%s%s) - %s; game skip lock %s", mevr::cutsceneReasonName(reason),
            viewClass && viewClass[0] ? ", target class " : "", viewClass ? viewClass : "",
            g_cutsceneMode == 0 ? "shown on the flat screen; B or left stick click skips"
                                : "CutsceneMode = stereo, left in stereo",
            g_cutsceneSkipLock < 0 ? "unknown" : g_cutsceneSkipLock ? "ON (bDisableSkipCutscenes: the game declines SkipCutscene)" : "off");
    } else if (edge < 0) {
        Log("*** [cine] cutscene end (%s, cleared for %d frames after %ld frames) - %s",
            mevr::cutsceneReasonName(g_cutscene.reason), mevr::CutsceneDetector::kEndFrames,
            g_frames - g_cutsceneStartFrame,
            g_cutsceneMode == 0 ? "stereo resumes from Faith's position and facing" : "stereo continues");
        // Both modes: the scene has moved Faith, so the 6-DOF centre goes back under the head
        // (in stereo the cutscene view was carried by the scene camera, not the capsule).
        InterlockedExchange(&g_sixDofRebaseRequest, 1);
        g_climbYawRefOk = false; g_climbYawHold = 0;
    }
    g_cutsceneFlat = g_cutscene.active && g_cutsceneMode == 0;
    g_cutsceneActive = g_cutscene.active;
    // First-person cutscenes (bCinematicMode / TdMove_Cutscene) layer CameraJoint animation on
    // top of Controller.Rotation.Pitch. Clear the player's pre-cutscene VR head pitch ONCE on
    // cutscene entry (f+0..f+1, before CutsceneDetector's 2-frame debounce), and hold head
    // tracking immediately via g_cutsceneHoldHead — then stop writing Pitch so the cutscene's
    // own scripted vertical look-at pans (e.g. tutorial scenes) play smoothly without fighting us.
    const bool wantLevelPitch = (g_cutsceneMode == 0) && s.viewTargetIsPawn &&
        (g_cutsceneFlat || s.cinematicMode || s.moveState == 93);
    g_cutsceneHoldHead = wantLevelPitch;
    static bool g_cutsceneLevelWasActive = false;
    static long g_cutsceneLevelStartFrame = -1000;
    if (wantLevelPitch && !g_cutsceneLevelWasActive) {
        g_cutsceneLevelStartFrame = g_frames;
    }
    g_cutsceneLevelWasActive = wantLevelPitch;
    const long sinceStart = g_frames - g_cutsceneLevelStartFrame;
    if (wantLevelPitch && sinceStart <= 1 && g_offActorRotation >= 0 && LooksLikePlayerController(g_playerCtl)) {
        int32_t pitch = 0;
        if (SafeRead(g_playerCtl + g_offActorRotation, &pitch, sizeof(pitch))) {
            int32_t signedPitch = pitch & 0xFFFF;
            if (signedPitch > 32767) signedPitch -= 65536;
            if (signedPitch != 0) {
                const int32_t zero = 0;
                SIZE_T wrote = 0;
                WriteProcessMemory(GetCurrentProcess(), (LPVOID)(g_playerCtl + g_offActorRotation),
                                   &zero, sizeof(zero), &wrote);
                int32_t camRot[3] = { 0, 0, 0 };
                if (g_offCamRot >= 0 && LooksLikePlayerPawn(g_playerPawn))
                    SafeRead(g_playerPawn + g_offCamRot, camRot, sizeof(camRot));
                int32_t camP = camRot[0] & 0xFFFF; if (camP > 32767) camP -= 65536;
                Log("[cine] leveled entry controller pitch %.1f -> 0.0 deg (camPitch %.1f, move %u, cine %d, f+%ld)",
                    (float)signedPitch * (360.0f / 65536.0f),
                    (float)camP * (360.0f / 65536.0f),
                    (unsigned)s.moveState, s.cinematicMode ? 1 : 0, sinceStart);
            }
        }
        if (LooksLikePlayerPawn(g_playerPawn)) {
            int32_t pPitch = 0;
            if (SafeRead(g_playerPawn + g_offActorRotation, &pPitch, sizeof(pPitch))) {
                int32_t sp = pPitch & 0xFFFF;
                if (sp > 32767) sp -= 65536;
                if (sp != 0) {
                    const int32_t zero = 0;
                    SIZE_T wrote = 0;
                    WriteProcessMemory(GetCurrentProcess(), (LPVOID)(g_playerPawn + g_offActorRotation),
                                       &zero, sizeof(zero), &wrote);
                }
            }
        }
    }
}

static void CutsceneTick()
{
    mevr::CutsceneSignals s;
    char viewClass[64];
    CutsceneReadSignals(&s, viewClass, sizeof(viewClass));
    CutsceneApply(s, viewClass);
    // Switch Mirror's Edge's native in-game pause menu onto the flat theatre screen so both
    // the VR laser pointer and menu controls work immediately, without affecting our VR Settings overlay.
    g_pauseMenuFlat = !VrMenuSuppressesPauseFlat() && (s.paused == 1);
}
