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

struct JogStride {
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
            reset();
            return 0.0f;
        }
        if ((baselineY - neckY) > cfg.crouchCutoffM) {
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
                if (amp >= cfg.minBounceM && amp <= cfg.maxBounceM && sinceLast >= cfg.minStepSec) {
                    if (sinceLast <= cfg.maxStepSec && consecutiveSteps > 0) {
                        const float instHz = 1.0f / (float)sinceLast;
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
            return deflection(walkFloor, cfg);
        }
        if ((tSec - lastStepT) > cfg.holdSec) {
            consecutiveSteps = 0;
            cadenceHz = 0.0f;
            active = false;
        }
        return 0.0f;
    }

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
