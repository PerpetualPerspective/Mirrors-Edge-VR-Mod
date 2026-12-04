// JumpConfirm: a jump gesture (arm swing or physical IRL hop) only counts while A is held,
// and the jump happens when A is let go.
//
// Swinging arms up is also what running, reaching and catching do, so a bare gesture jump fired
// by accident. Now the player says "ready" by holding A, swings or jumps IRL, and releases A to commit:
//   hold A, swing up or jump IRL, release A -> jump (pressed for kJumpPressSec from the release)
//   tap A (under kTapSec), no gesture       -> the game's Use, as A always was
//   hold A, no gesture, release             -> nothing (changed their mind)
// While A is held the game does not see A, so holding it never fires Use.
// Pure and header-only so tools/test-jump-confirm.cpp can drive it.
#pragma once

#include <cmath>

namespace mevr {

// PhysicalJump: detects an IRL hop/jump from neck-pivot vertical motion while rejecting
// standing sway, jogging in place, and standing up from a crouch.
//
// Tuned against measured headset [jog-probe] data (2026-11-28):
//   - Standing sway:    rise -0.02..+0.02 m, velY -0.15..+0.15 m/s
//   - Jogging in place: rise -0.12..+0.04 m (peak velY ~0.9-1.1 m/s below baseline, ~0 at +0.03 m)
//   - Standing up:      high velY while below baseline, decelerates before baseline
//   - IRL hop/jump:     either fast takeoff (rise >= +0.025 m && velY >= 1.10 m/s)
//                       or clear hop apex (rise >= +0.075 m)
struct PhysicalJump {
    static constexpr float  kTakeoffRiseM  = 0.025f; // +2.5 cm above standing baseline
    static constexpr float  kTakeoffVelMps = 1.10f;  // +1.10 m/s upward launch speed
    static constexpr float  kApexRiseM     = 0.075f; // +7.5 cm above standing baseline (gentle hop)
    static constexpr float  kRearmRiseM    = 0.040f; // back within +4 cm of baseline to re-arm
    static constexpr double kPulseSec      = 0.14;   // hold active for 140 ms (catches slightly-late A press)
    static constexpr double kCooldownSec   = 0.35;   // minimum time between physical jumps

    bool   inited     = false;
    bool   armed      = true;
    double prevT      = 0.0;
    float  prevY      = 0.0f;
    float  velY       = 0.0f;
    double pulseUntil = -1.0;
    double lastFireT  = -10.0;

    struct Out {
        bool  active  = false;
        bool  started = false;
        float riseM   = 0.0f;
        float velYMps = 0.0f;
    };

    void reset()
    {
        inited = false;
        armed = true;
        velY = 0.0f;
        pulseUntil = -1.0;
    }

    Out update(double tSec, float neckY, float baselineY, bool enabled)
    {
        Out o;
        if (!enabled || !std::isfinite(neckY) || !std::isfinite(baselineY)) {
            reset();
            return o;
        }
        const float rise = neckY - baselineY;
        o.riseM = rise;
        if (!inited) {
            inited = true;
            prevT = tSec;
            prevY = neckY;
            velY = 0.0f;
            armed = (rise < kRearmRiseM);
            return o;
        }
        const double dt = tSec - prevT;
        if (dt > 0.25) {
            prevT = tSec;
            prevY = neckY;
            velY = 0.0f;
            armed = (rise < kRearmRiseM);
            return o;
        }
        if (dt > 0.001) {
            const float instVel = (neckY - prevY) / (float)dt;
            velY = 0.5f * velY + 0.5f * instVel;
            prevT = tSec;
            prevY = neckY;
        }
        o.velYMps = velY;

        if (!armed && rise < kRearmRiseM && (tSec - lastFireT) >= kCooldownSec)
            armed = true;

        const bool takeoff = (rise >= kTakeoffRiseM) && (velY >= kTakeoffVelMps);
        const bool apex    = (rise >= kApexRiseM);
        if (armed && (takeoff || apex) && (tSec - lastFireT) >= kCooldownSec) {
            armed = false;
            lastFireT = tSec;
            pulseUntil = tSec + kPulseSec;
            o.started = true;
        }
        o.active = (tSec < pulseUntil);
        return o;
    }
};

struct JumpConfirm {
    static constexpr double kJumpPressSec = 0.12;
    static constexpr double kUsePressSec  = 0.10;
    static constexpr double kTapSec       = 0.30;

    bool   held = false, swingSeen = false;
    double downAt = 0.0, jumpUntil = -1.0, useUntil = -1.0;

    struct Out { bool jump = false; bool use = false; bool holdingA = false; bool confirmed = false; };

    // aDown: A this frame. gesture: a thrust/overhead jump gesture was detected this frame.
    // allowed: a jump may be sent now (not hanging from a ledge, pad live).
    // allowHoldUse: when standing near-still on the ground, holding A past kTapSec without a
    // jump swing passes Use straight through so valve wheels (which require holding Use) work.
    Out update(double t, bool aDown, bool gesture, bool allowed, bool allowHoldUse = false)
    {
        Out o;
        if (aDown && !held) { held = true; swingSeen = false; downAt = t; }
        if (held && aDown && gesture) swingSeen = true;
        if (held && !aDown) {
            held = false;
            if (swingSeen && allowed) { jumpUntil = t + kJumpPressSec; o.confirmed = true; }
            else if (!swingSeen && (t - downAt) < kTapSec) useUntil = t + kUsePressSec;
            swingSeen = false;
        }
        if (!allowed) jumpUntil = -1.0;
        o.jump = t < jumpUntil;
        const bool holdUse = allowHoldUse && held && aDown && !swingSeen && (t - downAt) >= kTapSec;
        o.use = (t < useUntil) || holdUse;
        o.holdingA = held;
        return o;
    }
};

}  // namespace mevr
