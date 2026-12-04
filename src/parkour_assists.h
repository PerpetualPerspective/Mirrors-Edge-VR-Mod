#pragma once

#include <cmath>

namespace mevr {

// 2-D float vector; used for world-axis and head-frame directions.
struct Vec2f {
    float x;
    float y;
};

// B2: wall-jump steering; active stick passes through, idle blends head-forward and wall-away.
inline Vec2f wallJumpStick(Vec2f stick, Vec2f headForward, Vec2f headRight,
                           Vec2f wallAway, float awayBlend)
{
    const float stickLen = std::sqrt(stick.x * stick.x + stick.y * stick.y);
    if (stickLen > 0.15f) {
        return stick;
    }

    const float blend = awayBlend < 0.0f ? 0.0f : (awayBlend > 1.0f ? 1.0f : awayBlend);
    Vec2f dir;
    dir.x = (1.0f - blend) * headForward.x + blend * wallAway.x;
    dir.y = (1.0f - blend) * headForward.y + blend * wallAway.y;

    float dirLen = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (dirLen < 1e-4f) {
        dir = wallAway;
        dirLen = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    }

    if (dirLen > 0.0f) {
        const float inv = 1.0f / dirLen;
        dir.x *= inv;
        dir.y *= inv;
    }

    return { dir.x * headRight.x + dir.y * headRight.y,
            dir.x * headForward.x + dir.y * headForward.y };
}

// B3: mantle detector tuning values.
struct MantleParams {
    // Metres of downward hand travel needed for a two-hand pull.
    float pullDrop      = 0.20f;
    // Multiplier applied to pullDrop for a single-hand pull.
    float oneHandFactor = 1.5f;
    // Peak decay in metres per sample.
    float decayPerFrame = 0.002f;
};

// B3: one-shot mantle detector; tracks per-hand peaks and fires once per pull.
struct MantleDetector {
    // Highest left-hand height seen while anchored.
    float peakL = 0.0f;
    // Highest right-hand height seen while anchored.
    float peakR = 0.0f;
    // Whether the left hand currently has a valid peak.
    bool hasPeakL = false;
    // Whether the right hand currently has a valid peak.
    bool hasPeakR = false;
    // Suppresses further firing until both hands release.
    bool refractory = false;

    // Clear all peaks and the refractory flag.
    void reset()
    {
        peakL = 0.0f;
        peakR = 0.0f;
        hasPeakL = false;
        hasPeakR = false;
        refractory = false;
    }

    // Advance one frame; returns true only on the frame the pull-up fires.
    bool sample(bool anchoredL, bool anchoredR, float relYL, float relYR, const MantleParams& p)
    {
        if (!anchoredL) {
            hasPeakL = false;
            peakL = 0.0f;
        } else if (!hasPeakL) {
            hasPeakL = true;
            peakL = relYL;
        } else {
            peakL = relYL > (peakL - p.decayPerFrame) ? relYL : (peakL - p.decayPerFrame);
        }

        if (!anchoredR) {
            hasPeakR = false;
            peakR = 0.0f;
        } else if (!hasPeakR) {
            hasPeakR = true;
            peakR = relYR;
        } else {
            peakR = relYR > (peakR - p.decayPerFrame) ? relYR : (peakR - p.decayPerFrame);
        }

        const float dropL = peakL - relYL;
        const float dropR = peakR - relYR;

        if (!anchoredL && !anchoredR) {
            refractory = false;
            return false;
        }

        if (refractory) {
            return false;
        }

        const bool both = anchoredL && anchoredR;
        const bool fire =
            (both && dropL >= p.pullDrop && dropR >= p.pullDrop) ||
            (!both && ((anchoredL && dropL >= p.pullDrop * p.oneHandFactor) ||
                       (anchoredR && dropR >= p.pullDrop * p.oneHandFactor)));

        if (fire) {
            refractory = true;
            return true;
        }

        return false;
    }
};

// B4: climb motion smoothing parameters (STRIDE spec T14: ~50-80 ms follow, no per-rung jerk).
struct ClimbSmoothParams {
    // Smoothing time constant in seconds; 0.05..0.08 is the intended range.
    float smoothSec = 0.065f;
    // Maximum integration step in seconds; larger dt hitches are clamped.
    float maxStepDt = 0.05f;
};

// B4: 1-D critically damped position follower (exact closed-form integration, no overshoot).
struct ClimbSmoother {
    float value = 0.0f;
    float velocity = 0.0f;
    bool initialized = false;

    void reset()
    {
        value = 0.0f;
        velocity = 0.0f;
        initialized = false;
    }

    void snap(float target)
    {
        if (!std::isfinite(target)) {
            reset();
            return;
        }
        value = target;
        velocity = 0.0f;
        initialized = true;
    }

    float step(float target, float dt, const ClimbSmoothParams& p = {})
    {
        if (!std::isfinite(target)) {
            return value;
        }

        if (!initialized) {
            snap(target);
            return value;
        }

        if (!std::isfinite(dt) || dt <= 0.0f) {
            return value;
        }

        const float smoothTime =
            (std::isfinite(p.smoothSec) && p.smoothSec >= 0.001f) ? p.smoothSec : 0.001f;
        const float maxDt =
            (std::isfinite(p.maxStepDt) && p.maxStepDt > 0.0f) ? p.maxStepDt : 0.05f;

        if (dt > maxDt) {
            dt = maxDt;
        }

        const float omega = 2.0f / smoothTime;
        const float e = std::exp(-omega * dt);

        const float prev = value;
        const float prevVelocity = velocity;
        const float delta = prev - target;
        const float temp = prevVelocity + omega * delta;
        const float newDelta = (delta + temp * dt) * e;
        const float newVelocity = (prevVelocity - omega * temp * dt) * e;

        value = target + newDelta;
        velocity = newVelocity;

        if (!std::isfinite(value) || !std::isfinite(velocity)) {
            snap(target);
            return value;
        }

        // Prevent overshoot if moving toward target and crossing it.
        const float dir = target - prev;
        if (dir * prevVelocity > 0.0f && dir * (target - value) < 0.0f) {
            value = target;
            velocity = 0.0f;
        }

        return value;
    }
};

} // namespace mevr
