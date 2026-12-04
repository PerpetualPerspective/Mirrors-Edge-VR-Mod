// Pure decisions for the cutscene theatre: when an in-engine cutscene is playing, how the frame
// is presented (stereo projection or the flat screen), which pad mapping the Touch controllers
// drive, and how the head is handed back when it ends. No game memory, OpenXR or D3D here; the
// runtime glue lives in flat_screen.inl and is tested through tools/test-cutscene.cpp.
#pragma once
#include <cstdint>
#include "flat_screen_math.h"

namespace mevr {

// ---- what this frame says about the game ----

enum class CutsceneReason : int { None = 0, Cinematic, ViewTarget, Scripted, CutsceneMove };
inline const char* cutsceneReasonName(CutsceneReason r) {
    switch (r) {
        case CutsceneReason::Cinematic:    return "bCinematicMode set on the player controller";
        case CutsceneReason::ViewTarget:   return "camera ViewTarget is not the player pawn";
        case CutsceneReason::Scripted:     return "scripted sequence: move, look and button input all ignored";
        case CutsceneReason::CutsceneMove: return "pawn movement state is TdMove_Cutscene(93)";
        default:                           return "none";
    }
}

struct CutsceneSignals {
    bool controller = false;       // a validated player controller and pawn
    bool live = false;             // placed in a level: camera at least 1000 UU from the origin
    int  paused = -1;              // WorldInfo.Pauser: 1 paused, 0 running, -1 unknown
    bool cinematicMode = false;    // TdPlayerController.bCinematicMode (SetCinematicMode)
    bool viewTargetKnown = false;  // Camera.ViewTarget.Target was readable
    bool viewTargetIsPawn = true;
    bool ignoreMove = false, ignoreLook = false, ignoreButtons = false;  // byte counters, non-zero
    uint8_t moveState = 255;       // TdPawn.MovementState; 1 Walking, 15 Crouch
};

enum class CutsceneEvidence { Off, On, Hold };

// One frame's verdict before debouncing. Hold means the frame cannot tell - a paused world (the
// pause menu, possibly opened during a cutscene) or no readable controller (a load) - and the
// current state stands. The front end has a pawn and controller but its camera sits at the world
// origin; it is never a cutscene, so its menus keep the menu pad.
inline CutsceneEvidence cutsceneEvidence(const CutsceneSignals& s, CutsceneReason* reason) {
    *reason = CutsceneReason::None;
    if (s.paused == 1 || !s.controller) return CutsceneEvidence::Hold;
    if (!s.live) return CutsceneEvidence::Off;
    if (s.cinematicMode) { *reason = CutsceneReason::Cinematic; return CutsceneEvidence::On; }
    if (s.viewTargetKnown && !s.viewTargetIsPawn) { *reason = CutsceneReason::ViewTarget; return CutsceneEvidence::On; }
    if (s.moveState == 93) { *reason = CutsceneReason::CutsceneMove; return CutsceneEvidence::On; }
    // Tutorial-style stops: the script owns Controller.Rotation and turns the view while every
    // input is ignored. Parkour moves set look/move gates briefly but leave buttons alone, and
    // they are never Walking or Crouch.
    if (s.ignoreMove && s.ignoreLook && s.ignoreButtons && (s.moveState == 1 || s.moveState == 15)) {
        *reason = CutsceneReason::Scripted; return CutsceneEvidence::On;
    }
    return CutsceneEvidence::Off;
}

// Elevator buttons and elevator rides run Interact(39) -> Walking(1) and then set bCinematicMode
// while keeping ViewTarget on Faith's pawn (not a CameraActor or Cutscene(93)). Keep those
// interact-triggered pawn-camera sequences in stereo VR with free head-look for the duration of
// that cinematic span, while letting unprompted pawn-camera cutscenes (such as Chapter 6's
// opening cutscene, which starts on Walking(1) with bCinematicMode=1 and no Interact(39)) play
// on the flat theatre screen.
struct InteractCinematicFilter {
    static const uint8_t kInteractMove = 39;
    static const uint8_t kCutsceneMove = 93;
    static const long kInteractWindowFrames = 240;
    long lastInteractFrame = -100000;
    bool latched = false;

    void reset() { lastInteractFrame = -100000; latched = false; }

    void apply(CutsceneSignals* s, long frame, bool pawnChanged) {
        if (!s->controller || !s->live || pawnChanged) {
            reset();
            return;
        }
        if (s->paused == 1) return;
        if (s->moveState == kInteractMove) lastInteractFrame = frame;

        const bool pawnOnly = s->viewTargetKnown && s->viewTargetIsPawn && s->moveState != kCutsceneMove;
        const bool hasLock = s->cinematicMode || (s->ignoreMove && s->ignoreLook && s->ignoreButtons);
        if (!pawnOnly || !hasLock) {
            latched = false;
            return;
        }
        if (!latched && (frame - lastInteractFrame) <= kInteractWindowFrames) latched = true;
        if (latched) {
            s->cinematicMode = false;
            s->ignoreMove = false;
            s->ignoreLook = false;
            s->ignoreButtons = false;
        }
    }
};

// Debounced state. Start needs a short run of evidence so a one-frame ViewTarget mismatch at a
// respawn (new pawn, pointer not refreshed yet) cannot flash the screen; the end waits a little
// longer so a flag that drops for a frame between two shots does not bounce back to stereo.
struct CutsceneDetector {
    static const int kStartFrames = 6;
    static const int kEndFrames = 12;
    bool active = false;
    CutsceneReason reason = CutsceneReason::None;
    int on = 0, off = 0;
    // Returns +1 on the frame the cutscene starts, -1 on the frame it ends, 0 otherwise.
    int update(CutsceneEvidence e, CutsceneReason r) {
        if (e == CutsceneEvidence::Hold) { on = off = 0; return 0; }
        if (e == CutsceneEvidence::On) {
            off = 0;
            if (active) return 0;
            if (++on < kStartFrames) return 0;
            on = 0; active = true; reason = r; return +1;
        }
        on = 0;
        if (!active) return 0;
        if (++off < kEndFrames) return 0;
        off = 0; active = false; return -1;
    }
};

// ---- the layer ----

// monoRun counts frames in a row that the duplication path did not touch; a frame is presented
// as stereo while it is short of kMonoHoldFrames. A cutscene shown on the flat screen skips that
// hold: duplication is switched off for it, so the first frame without duplicated draws is
// already the game's normal flat picture and goes to the screen at once.
const int kMonoHoldFrames = 10;
inline int nextMonoRun(int monoRun, long dupThisFrame, bool cutsceneFlat) {
    if (dupThisFrame >= 4) return 0;
    int r = monoRun < 1000 ? monoRun + 1 : monoRun;
    if (cutsceneFlat && r < kMonoHoldFrames) r = kMonoHoldFrames;
    return r;
}
inline bool monoRunIsStereo(int monoRun) { return monoRun < kMonoHoldFrames; }

// eyesReady: views located and both eye swapchains filled this frame. Simultaneous stereo asks
// the frame (a duplicated frame is the only valid stereo picture). Alternate-eye rendering never
// duplicates, so there the cutscene decides directly.
inline bool chooseStereoLayer(bool eyesReady, bool simul, bool frameIsStereo, bool cutsceneFlat) {
    if (!eyesReady) return false;
    if (!simul) return !cutsceneFlat;
    return frameIsStereo;
}

// ---- the controllers ----

enum class FlatPadMode { Gameplay, Menu, Cutscene };
// Menus win: the pause menu opened during a cutscene is navigated with the menu pad. live is the
// same test as for the menu pad (pawn, controller, unpaused, camera away from the origin).
inline FlatPadMode flatPadMode(bool flatShown, bool live, bool menuControls, bool cutsceneFlat) {
    if (menuControls && flatShown && !live) return FlatPadMode::Menu;
    if (cutsceneFlat) return FlatPadMode::Cutscene;
    return FlatPadMode::Gameplay;
}

// During a cutscene only two things reach the game. The game binds SkipCutscene to Back
// (DefaultInput.ini: GBA_InGameMenu = "OnRelease SkipCutscene | OnRelease OpenIngameMenu",
// XboxTypeS_Back = GBA_InGameMenu), so B and a left-stick-click tap (leftClick) both send Back;
// Menu and a 0.8 s left-stick-click hold (leftHoldStart, for SteamVR where the Touch Menu button
// belongs to the dashboard) send Start (pause). Sticks, triggers, grips, A, X and Y send nothing,
// so no jump, fire, use or melee can land in the middle of a scene or on its first gameplay frame.
inline FlatMenuPad cutsceneComposePad(const FlatMenuControls& c) {
    FlatMenuPad p;
    if (c.menu || c.leftHoldStart) p.buttons |= kFlatPadStart;
    if (c.b || c.leftClick) p.buttons |= kFlatPadBack;
    return p;
}

// ---- the head, on the way back ----

// Yaw is written to the controller as a delta from the last head sample (ApplyHeadTracking).
// While the screen holds the head, HoldHeadReference refreshes that sample every frame, so the
// first write after it is one frame of head motion on top of whatever yaw the cutscene left the
// controller with - Faith's new facing - and never the turn accumulated while watching.
// Pitch is absolute (the real head's pitch), so it has nothing to re-base.
//
// The 6-DOF offset is the head's room position relative to a centre. Walking around the room
// while a cutscene plays must not leave the view displaced from Faith's eye when gameplay
// resumes, so the centre's horizontal position is moved under the head. Height stays: it carries
// the crouch and floor calibration.
inline void sixDofRebaseHorizontal(float centre[3], const float head[3]) {
    centre[0] = head[0];
    centre[2] = head[2];
}

} // namespace mevr
