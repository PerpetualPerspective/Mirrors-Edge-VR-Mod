#pragma once
#include <cmath>
#include <cstdint>

// STRIDE-feel Phase A (docs/STRIDE_FEEL_PLAN.md): the body-to-pad mapping, kept free of game
// memory and OpenXR so every rule can be driven by synthetic traces in
// tools/test-parkour-gestures.cpp. d3d9.cpp only feeds these and applies their outputs.
//
// Units: time in seconds (any monotonic origin), positions in metres, hand speeds in m/s and
// head-relative (grip minus head, room axes, +Y up), pawn velocity in Unreal units per second.
// Move states are TdPawn.EMovement bytes; -1 means "could not be read".
namespace mevr {

enum JumpMode { JumpModeThrust = 0, JumpModeOverhead = 1, JumpModeButton = 2 };
// Thrust mode keeps the AS.2 hands-overhead jump as a second trigger. Button mode turns both
// gestures off; the right-stick and grip jump paths never depend on this.
inline bool JumpModeAllowsThrust(int mode)   { return mode == JumpModeThrust; }
inline bool JumpModeAllowsOverhead(int mode) { return mode == JumpModeThrust || mode == JumpModeOverhead; }

enum MoveStateId {
    MoveWalking = 1, MoveFalling = 2, MoveWallRunRight = 4, MoveWallRunLeft = 5,
    MoveWallClimbing = 6, MoveJump = 11, MoveWallRunJump = 12, MoveGrabJump = 13,
    MoveCrouch = 15, MoveSlide = 16, MoveLanding = 20, MoveZipLine = 28, MoveWallRun = 40,
    MoveFallingUncontrolled = 72, MoveSoftLanding = 78, MoveSkillRoll = 91
};
inline bool MoveIsAirborne(int s) {
    return s == MoveFalling || s == MoveJump || s == MoveWallRunJump || s == MoveGrabJump ||
           s == MoveFallingUncontrolled;
}
inline bool MoveIsLanding(int s)  { return s == MoveLanding || s == MoveSoftLanding || s == MoveSkillRoll; }
inline bool MoveIsWallRun(int s)  { return s == MoveWallRunRight || s == MoveWallRunLeft || s == MoveWallRun; }
// Animated parkour transitions entered from a sprint where the player shouldn't have to pump
// their arms while the animation plays: hold SwingCoast with zero decay until back on foot.
inline bool MoveIsParkourAnimation(int s) {
    switch (s) {
        case MoveWallRunRight: // 4
        case MoveWallRunLeft:  // 5
        case MoveWallClimbing: // 6
        case 7:  // SpringBoard
        case 8:  // SpeedVault
        case 9:  // VaultOver
        case 10: // GrabPullUp
        case 19: // Barge
        case 27: // IntoZipLine
        case MoveZipLine:      // 28
        case 37: // StepUp
        case 38: // RumpSlide
        case MoveWallRun:      // 40
        case 53: // MeleeVault
        case 61: // Coil
        case 73: // SwingJump
        case 85: // AirBarge
            return true;
        default:
            return false;
    }
}
inline bool MovePreservesMomentum(int s) {
    return MoveIsAirborne(s) || MoveIsLanding(s) || s == MoveSlide || MoveIsParkourAnimation(s);
}
// A thrust in these states is held in the jump buffer instead of being pressed at once.
inline bool MoveBuffersJump(int s) { return MoveIsAirborne(s) || s == MoveLanding; }
// Leaving one of these straight into Falling, without a jump of ours, opens the coyote window.
inline bool MoveIsGroundRun(int s) { return s == MoveWalking || s == MoveCrouch || s == MoveSlide; }

// ============================================================ A1: thrust jump
struct ThrustJumpConfig {
    float meanUp = 2.0f;        // mean head-relative upward speed of both hands
    float eachUp = 1.2f;        // and each hand on its own
    float worldUpMin = 0.6f;    // each hand must also rise in the ROOM: a squat lifts hands only relative to the head
    float windDown = 0.8f;      // both hands falling together, relative to the head...
    float windWorld = 0.4f;     // ...and in the room (standing up from a squat is not a wind-up)
    float rearmBelow = 0.5f;    // mean upward speed must fall below this before another thrust
    int   confirmSamples = 2;   // consecutive qualifying samples; one noisy frame is not a jump
    double windupFreezeSec = 0.5;
    double windupCooldownSec = 1.0;  // after an unused freeze, so unison pumping cannot hold speed
    double pressSec = 0.30;     // how long the synthesised button is held
    double bufferSec = 0.15;    // T10: a thrust while airborne waits this long for the ground
    double coyoteSec = 0.0;     // T10: off by default (harness 2026-11-26: game ignores jump in Falling; buffer instead)
};

struct ThrustJumpOutput {
    bool press = false;         // hold the jump button this frame
    bool started = false;       // the press began this frame
    bool fired = false;         // a thrust was recognised this frame
    bool buffered = false;      // ...and went into the buffer
    bool fromBuffer = false;    // a buffered thrust was released on the first grounded frame
    bool coyote = false;        // ...or was pressed inside the coyote window
    bool expired = false;       // a buffered thrust ran out without a grounded frame
    bool windup = false;        // a wind-up was recognised this frame
    bool freeze = false;        // freeze the swing envelope this frame
};

struct ThrustJump {
    bool armed = false, haveHead = false;
    int upCount = 0, downCount = 0, lastState = -1;
    float prevHeadY = 0.0f, headVel = 0.0f;
    double lastTime = 0.0, pressUntil = 0.0, bufferUntil = 0.0, freezeUntil = 0.0;
    double windupReadyAt = 0.0, leftGroundAt = -100.0, lastPressAt = -100.0;

    void reset() { *this = ThrustJump{}; }

    ThrustJumpOutput sample(double now, int mode, bool enabled, bool bothTracked,
                            float relVelL, float relVelR, float headY, int moveState,
                            const ThrustJumpConfig& c = ThrustJumpConfig{}) {
        ThrustJumpOutput out;
        const double prevTime = lastTime;
        // The head's own vertical speed, so hand speed can be checked in the room as well.
        const double dt = now - lastTime;
        const bool continuous = lastTime > 0.0 && dt >= 0.002 && dt <= 0.05;
        const bool headOk = std::isfinite(headY);
        if (haveHead && headOk && continuous) {
            const float v = (headY - prevHeadY) / static_cast<float>(dt);
            headVel += (v - headVel) * 0.5f;
        } else {
            headVel = 0.0f;
        }
        haveHead = headOk;
        if (headOk) prevHeadY = headY;
        lastTime = now;

        // Coyote bookkeeping runs whether or not the gesture is enabled: it is a fact about
        // the pawn. Only a direct ground-to-Falling step counts; our own jump goes via Jump.
        if (moveState == MoveFalling && MoveIsGroundRun(lastState) && now - lastPressAt > 0.3)
            leftGroundAt = now;
        lastState = moveState;

        if (!enabled || !JumpModeAllowsThrust(mode) || !bothTracked ||
            !std::isfinite(relVelL) || !std::isfinite(relVelR)) {
            // Not re-armed here: a hand that blinks out mid-thrust must not hand back a fresh
            // press the instant it returns. Everything held is dropped.
            armed = false; upCount = downCount = 0;
            pressUntil = bufferUntil = freezeUntil = 0.0;
            return out;
        }

        const float mean = 0.5f * (relVelL + relVelR);
        if (!armed && mean < c.rearmBelow) armed = true;

        const float worldL = relVelL + headVel, worldR = relVelR + headVel;
        const bool up = relVelL >= c.eachUp && relVelR >= c.eachUp && mean >= c.meanUp &&
                        worldL >= c.worldUpMin && worldR >= c.worldUpMin;
        upCount = up ? upCount + 1 : 0;

        // Wind-up: both hands dropping together. An anti-phase run never does this.
        const bool down = relVelL <= -c.windDown && relVelR <= -c.windDown &&
                          worldL <= -c.windWorld && worldR <= -c.windWorld;
        downCount = down ? downCount + 1 : 0;
        if (downCount >= c.confirmSamples && now >= windupReadyAt && now >= freezeUntil) {
            freezeUntil = now + c.windupFreezeSec;
            windupReadyAt = freezeUntil + c.windupCooldownSec;
            out.windup = true;
        }

        auto press = [&]() {
            pressUntil = now + c.pressSec; lastPressAt = now; out.started = true;
        };
        if (armed && upCount >= c.confirmSamples) {
            armed = false; upCount = 0; out.fired = true;
            windupReadyAt = now;    // a jump may chain straight into the next wind-up
            if (moveState < 0 || !MoveBuffersJump(moveState)) {
                press();
            } else if (moveState == MoveFalling && now - leftGroundAt <= c.coyoteSec) {
                press(); out.coyote = true;
            } else {
                bufferUntil = now + c.bufferSec; out.buffered = true;
            }
        }
        if (bufferUntil > 0.0) {
            // Grounded is checked BEFORE expiry. The first grounded frame still counts when the
            // buffer was live on the frame before it: the touchdown happened inside the window,
            // we only saw it one sample late. Desktop harness 2026-11-26: a thrust buffered in
            // Jump(11) expired on the very Walking frame and was lost.
            const bool grounded = moveState >= 0 && !MoveBuffersJump(moveState);
            const bool live = now <= bufferUntil || (continuous && prevTime <= bufferUntil);
            if (grounded && live) {
                bufferUntil = 0.0; press(); out.fromBuffer = true;
            } else if (now > bufferUntil) {
                bufferUntil = 0.0; out.expired = true;
            }
        }
        out.press = now < pressUntil;
        out.freeze = now < freezeUntil;
        return out;
    }
};

// ============================================================ A2: swing curve
// SwingEffort is the effort REQUIRED: 0.5 needs half the arm speed (seated, low energy), 1.5
// needs half as much again. It scales the measured swing before the envelope.
inline float SwingEffortClamp(float effort) {
    if (!std::isfinite(effort)) return 1.0f;
    return effort < 0.5f ? 0.5f : (effort > 1.5f ? 1.5f : effort);
}
inline float SwingEffortScale(float measured, float effort) {
    return measured / SwingEffortClamp(effort);
}
// T6: once sprinting, hold it down to `fraction` of the engage threshold. Never above a
// release value already tuned lower by hand.
inline float SwingSprintRelease(float sprintOn, float tunedOff, float fraction) {
    if (!std::isfinite(fraction) || fraction <= 0.0f) return tunedOff;
    const float f = fraction * sprintOn;
    return f < tunedOff ? f : tunedOff;
}

// ---- strokes must alternate (2026-12-01) ----
// "when running (after a run was recent) im able to run with just one arm ... two consecutive on
// one arm is fine, but otherwise should alternate". The both-arms-recent rule only asks that the
// idle arm moved a little (0.30 m/s) in the last 700 ms, which body sway during a hard one-armed
// swing easily satisfies. This counts FORWARD strokes per arm instead: a stroke is the hand's
// forward speed (head-forward axis) rising through onMS, re-armed once it falls below rearmMS. A
// real swing alternates L R L R. One arm alone produces every stroke, so the run of strokes by the
// same arm grows, and past maxSameArm the swing is vetoed until the other arm strokes.
struct SwingStrokeAlternation {
    static constexpr int kMaxSameArm = 2;
    bool armed[2] = { true, true };
    int lastArm = -1;
    int sameArmRun = 0;
    int altRun = 0;                     // strokes in a row that each switched arm (L R L = 3)
    double lastStrokeAt = -1e9;
    int strokes[2] = { 0, 0 };          // totals, for the report

    void reset() { *this = SwingStrokeAlternation{}; }

    // fwdMS[i]: hand i's forward speed along the levelled head forward, m/s (negative = backward).
    // tracked[i]: that hand is tracked. effort: SwingEffort (scales both thresholds). Returns the
    // arm that stroked this sample, or -1.
    int sample(double now, const float fwdMS[2], const bool tracked[2], float effort,
               float onMS = 0.45f, float rearmMS = 0.10f, double forgetSec = 1.2) {
        const float e = SwingEffortClamp(effort);
        const float on = onMS * e, rearm = rearmMS * e;
        // After a pause the old run is forgotten, so restarting with the same arm is not vetoed.
        if (now - lastStrokeAt > forgetSec) { sameArmRun = 0; altRun = 0; lastArm = -1; }
        int stroked = -1;
        for (int i = 0; i < 2; ++i) {
            if (!tracked[i] || !std::isfinite(fwdMS[i])) { armed[i] = true; continue; }
            if (armed[i] && fwdMS[i] > on) {
                armed[i] = false;
                // Both arms crossing on the same sample is unison, which has its own veto; count it
                // once against neither run.
                if (stroked >= 0) { sameArmRun = 0; altRun = 0; lastArm = -1; stroked = -1; continue; }
                stroked = i;
            } else if (!armed[i] && fwdMS[i] < rearm) {
                armed[i] = true;
            }
        }
        if (stroked >= 0) {
            ++strokes[stroked];
            sameArmRun = (stroked == lastArm) ? sameArmRun + 1 : 1;
            altRun = (lastArm >= 0 && stroked != lastArm) ? altRun + 1 : 1;
            lastArm = stroked;
            lastStrokeAt = now;
        }
        return stroked;
    }
    // The arm doing all the work, while the run is past the allowance; -1 when strokes alternate.
    int oneArmed(int maxSameArm = kMaxSameArm) const { return sameArmRun > maxSameArm ? lastArm : -1; }

    // ---- crouched (2026-12-01: "i was crouched and trying to cycle bolt but that made me move") ----
    // Crouched, the arms are usually doing something else (working a bolt, reaching), so a run may
    // only START after a clear alternating swing: kCrouchStartAlt strokes in a row, each on the
    // other arm (L R L). A bolt cycle gives one forward stroke, a reach none. Once moving, a crouch
    // walk carries on as normal, but no two strokes in a row on one arm.
    static constexpr int kCrouchStartAlt = 3;
    static constexpr int kCrouchMaxSameArm = 1;
    bool crouchMayStart() const { return altRun >= kCrouchStartAlt; }
};

// T5: on the ground the deflection falls linearly to the walk floor over coastSec after the
// player stops swinging, then releases. Airborne time does not count (capped). Only a SOFT
// stop coasts; every veto or safety collapse (stick back, tracking loss, grip, ledge) is 0 now.
struct SwingCoast {
    bool coasting = false;
    float last = 0.0f, from = 0.0f;
    double prev = 0.0, elapsed = 0.0, paused = 0.0;

    void reset() { *this = SwingCoast{}; }

    float sample(double now, float live, bool softStop, bool airborne, float floor,
                 double coastSec = 1.0, double maxPauseSec = 3.0) {
        if (std::isfinite(live) && live > 0.0f) {
            // A weaker live blip while coasting must NEVER cancel and restart the coast (neither
            // mid-air from hands returning after a thrust, nor on the ground from a brief hand
            // settle which stretched a 1.0 s coast to 1.5 s in harness run phaseA-04). Advance
            // the coast timer normally and only hand back to live once live >= held.
            if (coasting && coastSec > 0.0) {
                double step = now - prev;
                if (!(step >= 0.0)) step = 0.0;
                if (step > 0.05) step = 0.05;
                const double nextElapsed = (airborne && paused < maxPauseSec) ? elapsed : (elapsed + step);
                const float held = (nextElapsed >= coastSec || from <= floor)
                    ? 0.0f
                    : (from + (floor - from) * static_cast<float>(nextElapsed / coastSec));
                if (live < held) {
                    prev = now;
                    if (airborne && paused < maxPauseSec) paused += step; else elapsed = nextElapsed;
                    return held;
                }
            }
            last = live; coasting = false; elapsed = paused = 0.0; prev = now;
            return live;
        }
        if (!softStop || last <= 0.0f || coastSec <= 0.0) { reset(); return 0.0f; }
        if (!coasting) { coasting = true; from = last; elapsed = paused = 0.0; prev = now; }
        double step = now - prev;
        if (!(step >= 0.0)) step = 0.0;
        if (step > 0.05) step = 0.05;   // a hitch must not skip the coast, nor stretch it
        prev = now;
        if (airborne && paused < maxPauseSec) paused += step; else elapsed += step;
        if (elapsed >= coastSec || from <= floor) { reset(); return 0.0f; }
        return from + (floor - from) * static_cast<float>(elapsed / coastSec);
    }
};

// A jump is the player still running, not a veto. Desktop harness 2026-11-26: after a thrust
// jump the envelope's jump hold ran out mid-air and collapsed hard, then the hands coming back
// down together from the thrust tripped the unison veto, also hard - so the pawn landed on a
// neutral stick and stopped dead (712 -> 15 UU/s in 0.4 s). Those two collapses coast instead
// (the coast pauses while airborne) when the pawn is in the air or the jump grace ended at most
// `window` seconds ago. Every other veto stays immediate.
inline bool SwingStopAfterJumpCoasts(bool airborne, bool jumped, double sinceGraceEndSec,
                                     double window = 1.0) {
    if (airborne) return true;
    return jumped && std::isfinite(sinceGraceEndSec) && sinceGraceEndSec <= window;
}

struct StickComposeOutput { float x = 0.0f; float y = 0.0f; };

// Compose physical stick (mx, my), head-roll balance strafe, and arm-swing deflection (0..1).
// When walkOnly is false: legacy vector sum (mx + balance, my + swing) clamped to unit disc (r <= 1).
// When walkOnly is true (STRIDE-style: stick walks/steers, arms sprint):
//   - Physical stick radius is capped to walkCap (default 0.68f, safely below the 0.784 sprint gate).
//   - Forward component takes max(capMy, swing) when capMy >= 0 (otherwise capMy + swing).
//   - Combined (fx, fy) = (capMx + balance, fy) is clamped to radius <= (swing >= sprintGate ? 1.0f : max(walkCap, swing)),
//     so neither stick-alone nor stick-strafe + gentle swing can accidentally cross sprintGate, while brisk arm swing
//     (>= sprintGate) reaches full 1.0 sprint with stick steering preserved.
inline StickComposeOutput ComposeLocomotionStick(
    float mx, float my, float swing, float balance,
    bool walkOnly, float walkCap = 0.68f, float sprintGate = 0.784f)
{
    if (!std::isfinite(mx)) mx = 0.0f;
    if (!std::isfinite(my)) my = 0.0f;
    if (!std::isfinite(swing)) swing = 0.0f;
    if (swing < 0.0f) swing = 0.0f;
    if (swing > 1.0f) swing = 1.0f;
    if (!std::isfinite(balance)) balance = 0.0f;
    if (!std::isfinite(walkCap)) walkCap = 0.68f;
    if (walkCap < 0.0f) walkCap = 0.0f;
    if (walkCap > 1.0f) walkCap = 1.0f;
    if (!std::isfinite(sprintGate)) sprintGate = 0.784f;
    if (sprintGate < 0.0f) sprintGate = 0.0f;
    if (sprintGate > 1.0f) sprintGate = 1.0f;

    float fx = 0.0f;
    float fy = 0.0f;
    float maxR = 1.0f;

    if (!walkOnly) {
        fx = mx + balance;
        fy = my + swing;
        maxR = 1.0f;
    } else {
        float capMx = mx;
        float capMy = my;
        const float mr2 = capMx * capMx + capMy * capMy;
        if (mr2 > walkCap * walkCap) {
            if (walkCap <= 0.0f) {
                capMx = 0.0f;
                capMy = 0.0f;
            } else {
                const float s = walkCap / std::sqrt(mr2);
                capMx *= s;
                capMy *= s;
            }
        }
        fx = capMx + balance;
        fy = (capMy >= 0.0f) ? (capMy > swing ? capMy : swing) : (capMy + swing);
        maxR = (swing >= sprintGate) ? 1.0f : (walkCap > swing ? walkCap : swing);
    }

    const float r2 = fx * fx + fy * fy;
    if (r2 > maxR * maxR) {
        if (maxR <= 0.0f) {
            fx = 0.0f;
            fy = 0.0f;
        } else {
            const float s = maxR / std::sqrt(r2);
            fx *= s;
            fy *= s;
        }
    }
    return StickComposeOutput{ fx, fy };
}

// F.E.A.R. VR Addendum #1: optional controller-directed movement heading with automatic fallback
// to head heading when hand tracking drops or controller pitches near vertical (>= maxPitchRad).
// Input (x, y) is stick-space (+x right, +y forward) in the chosen heading frame; output is
// head-frame stick (+x right, +y forward) ready for UE3's head-yaw movement axis.
// Yaw convention: OpenXR right-handed +Y up (yaw increases turning LEFT, counter-clockwise from
// above), so delta = handYaw - headYaw rotates forward (0, 1) to (-sin(delta), cos(delta)).
inline StickComposeOutput ApplyMoveHeading(
    float x, float y, float headYawRad, float handYawRad,
    float handPitchAbsRad, bool handTracked, bool controllerDirected,
    float maxPitchRad = 1.15f)
{
    if (!std::isfinite(x)) x = 0.0f;
    if (!std::isfinite(y)) y = 0.0f;

    const float limit = std::isfinite(maxPitchRad) ? maxPitchRad : 1.15f;
    if (!controllerDirected || !handTracked ||
        !std::isfinite(headYawRad) || !std::isfinite(handYawRad) ||
        !std::isfinite(handPitchAbsRad) || std::fabs(handPitchAbsRad) >= limit) {
        return StickComposeOutput{ x, y };
    }

    const float delta = handYawRad - headYawRad;
    const float c = std::cos(delta);
    const float s = std::sin(delta);
    return StickComposeOutput{ x * c - y * s, x * s + y * c };
}

// ============================================================ A3: slide rate gate
// T18: the head must have dropped at least `drop` metres within `window` seconds. A slow
// look-down crosses the standing-baseline threshold too, but never quickly.
struct SlideRateGate {
    static const int kN = 96;   // 0.3 s at up to 300 Hz
    double t[kN] = {};
    float y[kN] = {};
    int next = 0, count = 0;

    void reset() { next = 0; count = 0; }

    bool sample(double now, float headY, float drop, double window = 0.3) {
        if (!std::isfinite(headY) || !std::isfinite(now)) { reset(); return false; }
        if (count > 0) {
            const double last = t[(next + kN - 1) % kN];
            if (now <= last || now - last > 0.1) reset();   // a gap is not a squat
        }
        t[next] = now; y[next] = headY;
        next = (next + 1) % kN;
        if (count < kN) ++count;
        float highest = headY;
        for (int i = 1; i <= count; ++i) {
            const int k = (next + kN - i) % kN;
            if (now - t[k] > window) break;
            if (y[k] > highest) highest = y[k];
        }
        return highest - headY >= drop;
    }
};
// A fraction of standing height when a floor-referenced height is known (STAGE space);
// clamped to [0.16, 0.35] m for comfort across short and tall players; otherwise baseline-relative metres.
inline float SlideDropThreshold(float metres, float fraction, float standingHeight) {
    if (fraction > 0.0f && std::isfinite(standingHeight) && standingHeight > 0.5f) {
        const float raw = fraction * standingHeight;
        return (raw < 0.16f) ? 0.16f : (raw > 0.45f) ? 0.45f : raw;
    }
    return metres;
}
inline bool CrouchShouldStart(float baselineDrop, float threshold, bool rateGateOn, bool fastDrop) {
    return baselineDrop > threshold && (!rateGateOn || fastDrop);
}

// ============================================================ A4: haptic cues
struct HapticPulse { float amplitude = 0.0f; float seconds = 0.0f; };
struct HapticConfig {
    float strength = 1.0f;      // 0..2, multiplies every cue; amplitude still clamps at 1
    bool grab = true, wallRun = true, landing = true, zipline = true, stroke = false;
};
struct HapticOutput { HapticPulse pulse[2]; bool stop[2] = { false, false }; };

// Landing strength from the last airborne |Velocity.Z| (UU/s). Small drops stay silent.
inline float LandingAmplitude(float speedZ) {
    const float v = std::fabs(speedZ);
    if (!std::isfinite(v) || v < 250.0f) return 0.0f;
    float t = (v - 250.0f) / 850.0f;
    if (t > 1.0f) t = 1.0f;
    return 0.3f + 0.7f * t;
}

struct HapticCues {
    int lastState = -1;
    bool anchored[2] = { false, false }, zipping = false;
    float preLandVz = 0.0f, secondAmp = 0.0f, prevVelY[2] = { 0.0f, 0.0f };
    double secondAt = 0.0, zipNext = 0.0;

    void reset() { *this = HapticCues{}; }

    HapticOutput sample(double now, const HapticConfig& c, int moveState, const bool anchoredNow[2],
                        float velZ, bool swingEngaged, const bool tracked[2], const float relVelY[2]) {
        HapticOutput out;
        float strength = std::isfinite(c.strength) ? c.strength : 0.0f;
        if (strength < 0.0f) strength = 0.0f;
        if (strength > 2.0f) strength = 2.0f;
        auto add = [&](int h, float amp, float sec) {
            float a = amp * strength;
            if (a > 1.0f) a = 1.0f;
            if (a <= 0.0f) return;
            if (a > out.pulse[h].amplitude) out.pulse[h].amplitude = a;
            if (sec > out.pulse[h].seconds) out.pulse[h].seconds = sec;
        };
        const bool known = moveState >= 0, wasKnown = lastState >= 0;

        for (int h = 0; h < 2; ++h) {
            if (c.grab && anchoredNow[h] && !anchored[h]) add(h, 0.7f, 0.04f);
            anchored[h] = anchoredNow[h];
        }
        if (known && wasKnown && c.wallRun && MoveIsWallRun(moveState) && !MoveIsWallRun(lastState)) {
            add(0, 0.5f, 0.08f); add(1, 0.5f, 0.08f);
        }
        if (known && MoveIsAirborne(moveState) && std::isfinite(velZ)) preLandVz = std::fabs(velZ);
        // A touchdown is entry to a landing move OR straight from the air to running: an
        // ordinary jump goes Falling(2) -> Walking(1) with no Landing state at all (desktop
        // harness 2026-11-26), so keying on 20/78/91 alone never buzzed a normal landing.
        // FallingUncontrolled -> ground is the respawn teleport after a death fall, not a landing.
        const bool touchdown = known && wasKnown &&
            ((MoveIsLanding(moveState) && !MoveIsLanding(lastState)) ||
             (MoveIsAirborne(lastState) && lastState != MoveFallingUncontrolled &&
              MoveIsGroundRun(moveState)));
        if (known && wasKnown && MoveIsGroundRun(moveState) && lastState == MoveFallingUncontrolled)
            preLandVz = 0.0f;
        if (touchdown) {
            const float amp = c.landing ? LandingAmplitude(preLandVz) : 0.0f;
            if (amp > 0.0f) {
                add(0, amp, 0.05f); add(1, amp, 0.05f);
                secondAt = now + 0.09; secondAmp = amp * 0.7f;   // the heavier double pulse
            }
            preLandVz = 0.0f;
        }
        if (secondAt > 0.0 && now >= secondAt) {
            add(0, secondAmp, 0.05f); add(1, secondAmp, 0.05f); secondAt = 0.0;
        }
        const bool zip = known && moveState == MoveZipLine && c.zipline;
        if (zip && now >= zipNext) { add(0, 0.2f, 0.12f); add(1, 0.2f, 0.12f); zipNext = now + 0.1; }
        if (!zip && zipping) { out.stop[0] = out.stop[1] = true; zipNext = 0.0; }
        zipping = zip;
        for (int h = 0; h < 2; ++h) {
            const float v = tracked[h] && std::isfinite(relVelY[h]) ? relVelY[h] : 0.0f;
            if (c.stroke && swingEngaged && tracked[h] && prevVelY[h] > 0.6f && v <= 0.0f)
                add(h, 0.25f, 0.015f);   // the top of each counted upstroke
            prevVelY[h] = v;
        }
        lastState = moveState;
        return out;
    }
};

}  // namespace mevr
