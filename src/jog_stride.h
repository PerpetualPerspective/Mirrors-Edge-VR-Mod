// JogStride: optional jog-in-place locomotion from neck-pivot vertical bounce.
//
// Tuned to real headset [jog-probe] measurements (2026-11-28):
//   - Standing / calm walking: p2p 0.5-3.1 cm, 0 Hz
//   - Jogging in place:        p2p 10.5-15.4 cm, 2.0-3.0 Hz, neckY -12..+4 cm
//   - Crouching / squatting:   neckY drops > 18-25 cm below standing baseline
//
// Pure and header-only so tools/test-jog-stride.cpp can verify every gate deterministically.
#pragma once

#include <cmath>

namespace mevr {

struct JogStrideConfig {
    bool  enabled         = true;
    float minBounceM      = 0.035f; // 3.5 cm min peak-to-trough bounce (ignores standing sway)
    float maxBounceM      = 0.22f;  // 22 cm max single bounce (ignores deep squats/jumps)
    float crouchCutoffM   = 0.17f;  // ignore if neckY dropped > 17 cm below standing baseline
    float minStepSec      = 0.20f;  // <= 5.0 Hz max cadence
    float maxStepSec      = 0.60f;  // >= 1.67 Hz min cadence
    float holdSec         = 0.48f;  // drop immediately if a footstrike is missed
    float walkCadenceHz   = 1.65f;  // cadence for walk floor
    float sprintCadenceHz = 2.05f;  // cadence for full 1.0 sprint (measured jog: 2.0-3.0 Hz)
};

// What the detector saw, for the periodic [jog] log line. Pure counters: update() never reads
// them, so they cannot change behaviour. "Stopped by" events are counted only when there was a
// stride in progress to lose, so standing still or playing on the stick counts nothing.
enum JogEvent {
    kJogStep,        // a bounce accepted as a footstrike
    kJogTooSmall,    // a real bounce (>= 1.5 cm) below minBounceM
    kJogTooBig,      // a bounce above maxBounceM
    kJogTooSoon,     // a bounce faster than minStepSec after the last one
    kJogTimeout,     // no footstrike within holdSec: the stride lapsed
    kJogNotGround,   // stopped: the caller's groundOk went false
    kJogStickBack,   // stopped: stick pulled back
    kJogCrouchCut,   // stopped: neck dropped past crouchCutoffM below the baseline
    kJogHitch,       // stopped: a frame gap over 0.25 s
    kJogEventCount
};

struct JogStats {
    int    n[kJogEventCount] = {};
    float  ampMin = 1e9f, ampMax = 0.0f, ampSum = 0.0f;   // accepted bounces only
    int    ampN = 0;
    float  hzSum = 0.0f;        // step rate of each accepted step that followed another
    int    hzN = 0;
    float  dipMax = 0.0f;       // deepest baseline - neck seen on the ground (vs crouchCutoffM)
    double activeSec = 0.0;     // time spent driving the stick
    void clear() { *this = JogStats{}; }
};

struct JogStride {
    JogStats stats;
    bool   inited           = false;
    bool   goingDown        = false;
    double prevT            = 0.0;
    float  prevY            = 0.0f;
    float  peakY            = 0.0f;
    float  troughY          = 0.0f;
    double lastStepT        = -10.0;
    int    consecutiveSteps = 0;
    float  cadenceHz        = 0.0f;
    bool   active           = false;

    void reset()
    {
        inited = false;
        goingDown = false;
        consecutiveSteps = 0;
        cadenceHz = 0.0f;
        active = false;
        lastStepT = -10.0;
    }

    // Returns virtual stick deflection in [0, 1] (0 when not jogging, walkFloor..1.0 when jogging).
    float update(double tSec, float neckY, float baselineY, bool groundOk, bool stickBack,
                 float walkFloor, const JogStrideConfig& cfg = JogStrideConfig{})
    {
        if (!cfg.enabled || !groundOk || stickBack ||
            !std::isfinite(neckY) || !std::isfinite(baselineY)) {
            if (inProgress()) {
                if (!groundOk) ++stats.n[kJogNotGround];
                else if (stickBack) ++stats.n[kJogStickBack];
            }
            reset();
            return 0.0f;
        }
        if (baselineY - neckY > stats.dipMax) stats.dipMax = baselineY - neckY;
        if ((baselineY - neckY) > cfg.crouchCutoffM) {
            if (inProgress()) ++stats.n[kJogCrouchCut];
            reset();
            return 0.0f;
        }
        if (!inited) {
            inited = true;
            prevT = tSec;
            prevY = peakY = troughY = neckY;
            return 0.0f;
        }
        const float dt = (float)(tSec - prevT);
        if (dt <= 0.001f) return active ? deflection(walkFloor, cfg) : 0.0f;
        if (dt > 0.25f) {
            if (inProgress()) ++stats.n[kJogHitch];
            reset();
            inited = true;
            prevT = tSec;
            prevY = peakY = troughY = neckY;
            return 0.0f;
        }
        const float velY = (neckY - prevY) / dt;
        prevT = tSec;
        prevY = neckY;

        if (velY < -0.06f) {
            if (!goingDown) {
                goingDown = true;
                troughY = neckY;
            } else if (neckY < troughY) {
                troughY = neckY;
            }
        } else if (velY > 0.08f) {
            if (goingDown) {
                goingDown = false;
                const float amp = peakY - troughY;
                const double sinceLast = tSec - lastStepT;
                if (amp >= 0.015f && amp < cfg.minBounceM) ++stats.n[kJogTooSmall];
                else if (amp > cfg.maxBounceM) ++stats.n[kJogTooBig];
                else if (amp >= cfg.minBounceM && sinceLast < cfg.minStepSec) ++stats.n[kJogTooSoon];
                if (amp >= cfg.minBounceM && amp <= cfg.maxBounceM && sinceLast >= cfg.minStepSec) {
                    ++stats.n[kJogStep];
                    if (amp < stats.ampMin) stats.ampMin = amp;
                    if (amp > stats.ampMax) stats.ampMax = amp;
                    stats.ampSum += amp; ++stats.ampN;
                    if (sinceLast <= cfg.maxStepSec && consecutiveSteps > 0) {
                        const float instHz = 1.0f / (float)sinceLast;
                        stats.hzSum += instHz; ++stats.hzN;
                        cadenceHz = (cadenceHz > 0.1f) ? (0.6f * cadenceHz + 0.4f * instHz) : instHz;
                        if (consecutiveSteps < 4) ++consecutiveSteps;
                    } else {
                        consecutiveSteps = 1;
                        cadenceHz = cfg.walkCadenceHz;
                    }
                    lastStepT = tSec;
                }
                peakY = neckY;
            } else if (neckY > peakY) {
                peakY = neckY;
            }
        }

        if (consecutiveSteps >= 2 && (tSec - lastStepT) <= cfg.holdSec) {
            active = true;
            stats.activeSec += dt;
            return deflection(walkFloor, cfg);
        }
        if ((tSec - lastStepT) > cfg.holdSec) {
            if (consecutiveSteps > 0) ++stats.n[kJogTimeout];
            consecutiveSteps = 0;
            cadenceHz = 0.0f;
            active = false;
        }
        return 0.0f;
    }

    bool inProgress() const { return consecutiveSteps > 0 || active; }

private:
    float deflection(float walkFloor, const JogStrideConfig& cfg) const
    {
        const float span = cfg.sprintCadenceHz - cfg.walkCadenceHz;
        float t = (span > 1e-4f) ? (cadenceHz - cfg.walkCadenceHz) / span : 1.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        return walkFloor + t * (1.0f - walkFloor);
    }
};

} // namespace mevr
