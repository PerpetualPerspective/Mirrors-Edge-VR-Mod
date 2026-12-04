// CrouchViewHold: keep the VR view at the player's real head height while the game crouches or
// slides.
//
// The view's height is the game camera plus the tracked head's offset from standing. When the
// player physically crouches, the head offset drops AND the mod presses crouch, so the game's
// camera drops as well - two drops for one crouch, and a deep squat put the eyes under the
// floor. Slides did the same with no squat at all.
//
// This measures how far the game's camera has sunk below its standing eye height (both judged
// from the pawn's feet, so stairs and slopes do not count) and hands that back to the view. The
// result: the eyes are where the player's head is, however the game animates its camera.
// Pure and header-only so tools/test-crouch-view-hold.cpp can drive it.
#pragma once

namespace mevr {

struct CrouchViewHold {
    float eyeStand  = 0.0f;   // learned game eye height above the feet while standing, UU
    bool  haveStand = false;
    float weight    = 0.0f;   // 0 = game camera untouched, 1 = its crouch drop fully undone
    float viewPrev  = 0.0f;   // last returned view eye height above the feet (eyeNow + lift)
    float liftPrev  = 0.0f;
    bool  havePrev  = false;
    float holdT     = 0.0f;   // time held in a non-walking, non-crouch state while still low
    float walkAnchor = 0.0f;  // eye height at the start of the current steady-walking window
    float walkSteadyT = 0.0f; // how long walking eye height has stayed within kSteadyBandUU
    bool  haveWalkAnchor = false;

    static constexpr float kMaxCompUU    = 200.0f;  // covers both crouch drop and ~170 UU stand-up overshoot
    static constexpr float kLearnBandUU  = 25.0f;   // standing samples further off are not standing
    static constexpr float kLearnTauSec  = 1.0f;
    static constexpr float kSteadyBandUU = 6.0f;    // max drift while waiting for stand-up to settle
    static constexpr float kStandSettleSec = 0.25f; // steady walking required before seeding eyeStand
    static constexpr float kStandReseedSec = 0.50f; // steady walking at a new height re-seeds eyeStand
    static constexpr float kResidualUU   = 3.0f;    // still rising out of a crouch
    static constexpr float kReleaseSec   = 0.15f;
    // A transition state between crouch and walking (or a frame where the pawn's location and
    // collision height disagree) must not let the view fall to the game camera and bounce back.
    static constexpr float kHoldUnknownSec = 0.25f;
    // While the hold is engaged or letting go, the view's eye height never moves faster than this
    // because of the hold itself. The game updates the pawn's location and its collision height a
    // frame apart when it crouches or stands, so for a frame the eye reads 30-45 UU off - which
    // was the camera "jump". A real head is unaffected: head tracking is added separately.
    static constexpr float kSlewUUps     = 150.0f;

    void reset() { *this = CrouchViewHold(); }

    // walking: grounded standing move. crouchish: crouch or slide. eyeNow: game camera Z minus
    // the pawn's feet Z. Returns the correction in UU to add to the view (normally upward; briefly
    // downward to absorb a one-frame upward spike in eyeNow).
    float update(bool walking, bool crouchish, float eyeNow, float dtSec)
    {
        if (!(dtSec >= 0.0f)) dtSec = 0.0f;
        if (dtSec > 0.1f) dtSec = 0.1f;
        if (!(eyeNow == eyeNow)) return 0.0f;               // NaN

        if (walking && !crouchish && weight <= 0.0f) {
            // Wait for walking eye height to settle before seeding (or re-seeding) eyeStand:
            // CylHeightFinder finishes during the first crouch, so the very first walking frame
            // is still at crouched eye height (~109 UU) while the camera is rising to ~155 UU.
            if (!haveWalkAnchor || eyeNow - walkAnchor > kSteadyBandUU || walkAnchor - eyeNow > kSteadyBandUU) {
                walkAnchor = eyeNow;
                walkSteadyT = 0.0f;
                haveWalkAnchor = true;
            } else {
                walkSteadyT += dtSec;
            }
            if (!haveStand) {
                if (walkSteadyT >= kStandSettleSec) { eyeStand = eyeNow; haveStand = true; }
            } else {
                const float d = eyeNow - eyeStand;
                if (d < kLearnBandUU && d > -kLearnBandUU) {
                    float a = dtSec / kLearnTauSec; if (a > 1.0f) a = 1.0f;
                    eyeStand += d * a;
                } else if (walkSteadyT >= kStandReseedSec) {
                    eyeStand = eyeNow;
                }
            }
        } else {
            haveWalkAnchor = false;
            walkSteadyT = 0.0f;
        }
        if (!haveStand) { havePrev = false; return 0.0f; }

        const float drop = eyeStand - eyeNow;
        // Standing up from crouch in Mirror's Edge overshoots the rendered camera up to ~321 UU
        // above feet (~169 UU above standing) for ~0.5 s before settling back to ~155 UU.
        // Hold weight at 1 and cancel both the rise AND the upward overshoot while walking so the
        // view stays pinned at eyeStand until the camera actually returns to standing height.
        const bool standOvershoot = walking && (drop < -kResidualUU);
        if (crouchish) {
            weight = 1.0f; holdT = 0.0f;
        } else if (standOvershoot && weight > 0.0f) {
            // Re-lock weight to 1.0 if a single frame passed through eyeStand +- kResidualUU
            // on the way up into the stand-up overshoot.
            weight = 1.0f; holdT = 0.0f;
        } else if (drop > kResidualUU && weight > 0.0f && (walking || holdT < kHoldUnknownSec)) {
            // Standing back up: the game's camera rises over a few frames and the correction
            // shrinks with it, exactly, so the view does not bob on the way out. A brief
            // transition state on the way (neither walking nor crouching) holds too.
            if (walking) holdT = 0.0f; else holdT += dtSec;
        } else if (weight > 0.0f) {
            weight -= dtSec / kReleaseSec;
            if (weight < 0.0f) weight = 0.0f;
        }
        float c = drop;
        if (!standOvershoot && c < 0.0f) c = 0.0f;
        if (c >  kMaxCompUU) c =  kMaxCompUU;
        if (c < -kMaxCompUU) c = -kMaxCompUU;
        c *= weight;

        if (havePrev && (weight > 0.0f || liftPrev != 0.0f)) {
            const float want = eyeNow + c, step = kSlewUUps * dtSec;
            if (want > viewPrev + step) c = viewPrev + step - eyeNow;
            else if (want < viewPrev - step) c = viewPrev - step - eyeNow;
            if (c >  kMaxCompUU) c =  kMaxCompUU;
            if (c < -kMaxCompUU) c = -kMaxCompUU;
            if (weight <= 0.0f && c < 0.5f && c > -0.5f) c = 0.0f;   // released: hand back
        }
        viewPrev = eyeNow + c; liftPrev = c; havePrev = true;
        return c;
    }
};

// Lifts an eye that would sit below feet + minAboveFeet back up to it. Returns the lift (>= 0).
inline float FloorClampLift(float eyeZ, float feetZ, float minAboveFeet)
{
    const float lo = feetZ + minAboveFeet;
    return (eyeZ < lo) ? (lo - eyeZ) : 0.0f;
}

// CylHeightFinder: locates the collision half height inside the pawn's cylinder component by
// watching it, because the engine's reflection data for component classes is unreadable here
// (their class objects carry no property chain).
//
// Fed a window of floats from the component every frame. The half height is the float that
//   - holds perfectly still for a while when standing, and again when crouched (world
//     coordinates in the component - its transform, its bounds origin - drift as the player
//     moves, and sit at the pawn's height, which is excluded outright),
//   - reads a plausible standing value (35..130 UU) and a clearly smaller crouched one.
// The collision fields are the component's own, declared after everything it inherits, so of
// several candidates (the bounds extent also shrinks) the one at the highest offset wins.
struct CylHeightFinder {
    static constexpr int kN = 240;              // floats scanned
    static constexpr int kStableFrames = 12;
    float prev[kN] = {}, standVal[kN] = {};
    unsigned char stable[kN] = {};
    bool  haveStand[kN] = {};
    int   lastState = 0, stateFrames = 0;
    int   found = -1;
    float foundStand = 0.0f, foundCrouch = 0.0f;
    float standLocZ = 0.0f, standCamZ = 0.0f;
    float foundStandEye = 0.0f;

    void reset() { *this = CylHeightFinder(); }

    // state: 1 standing on the ground, 2 crouched (not sliding), 0 anything else.
    // locZ/camZ: world heights that must not be mistaken for the half height.
    int update(const float* cur, int state, float locZ, float camZ)
    {
        if (found >= 0) return found;
        if (state != lastState) {
            lastState = state; stateFrames = 0;
            for (int i = 0; i < kN; ++i) { stable[i] = 0; prev[i] = cur[i]; }
            return -1;
        }
        ++stateFrames;
        for (int i = 0; i < kN; ++i) {
            const float d = cur[i] - prev[i];
            if (d < 0.001f && d > -0.001f) { if (stable[i] < 255) ++stable[i]; } else stable[i] = 0;
            prev[i] = cur[i];
        }
        if (state == 1) {
            if (stateFrames >= kStableFrames) { standLocZ = locZ; standCamZ = camZ; }
            for (int i = 0; i < kN; ++i)
                if (stable[i] >= kStableFrames) { standVal[i] = cur[i]; haveStand[i] = true; }
        } else if (state == 2 && stateFrames >= kStableFrames) {
            for (int i = kN - 1; i >= 0; --i) {
                const float c = cur[i], st = standVal[i];
                if (!haveStand[i] || stable[i] < kStableFrames) continue;
                if (!(st >= 35.0f && st <= 130.0f && c >= 12.0f && c <= st - 8.0f)) continue;
                if (fabsAbs(c - locZ) < 2.0f || fabsAbs(c - camZ) < 2.0f) continue;
                found = i; foundStand = st; foundCrouch = c;
                foundStandEye = standCamZ - (standLocZ - st);
                break;
            }
        }
        return found;
    }
    static float fabsAbs(float v) { return v < 0.0f ? -v : v; }
};

}  // namespace mevr
