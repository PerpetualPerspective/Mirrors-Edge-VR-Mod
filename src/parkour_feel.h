#pragma once

#include <cmath>

// Parkour feel tuning helpers.
namespace mevr {
// B1: scale the game's stock jump impulse by how hard the player thrust their hands upward.
struct JumpPowerParams {
    // Feature switch; false forces the stock 1.0f scale.
    bool  enabled     = true;
    // m/s upward hand speed at/below which a thrust jump uses weakScale.
    float minSpeed    = 1.5f;
    // m/s at/above which it uses strongScale.
    float fullSpeed   = 3.0f;
    // Scale used at/below minSpeed.
    float weakScale   = 0.90f;
    // Scale used at/above fullSpeed.
    float strongScale = 1.20f;
    // Scale for a jump with no thrust measurement.
    float buttonScale = 1.0f;
};

// thrust == false -> buttonScale; enabled == false -> 1.0f always.
// Smoothstep between weakScale and strongScale over [minSpeed, fullSpeed].
inline float jumpPowerScale(bool thrust, float upwardHandSpeed, const JumpPowerParams& p)
{
    if (!p.enabled) {
        return 1.0f;
    }

    if (!thrust) {
        return p.buttonScale;
    }

    if (p.fullSpeed <= p.minSpeed) {
        return (upwardHandSpeed < p.minSpeed) ? p.weakScale : p.strongScale;
    }

    const float t = (upwardHandSpeed - p.minSpeed) / (p.fullSpeed - p.minSpeed);
    const float c = (t < 0.0f) ? 0.0f : ((t > 1.0f) ? 1.0f : t);
    const float s = c * c * (3.0f - 2.0f * c);
    return p.weakScale + (p.strongScale - p.weakScale) * s;
}

// C: optional speed vignette.
struct VignetteParams {
    // m/s ground speed where the vignette begins.
    float startSpeed  = 3.0f;
    // m/s where it reaches maxStrength.
    float fullSpeed   = 7.0f;
    // Maximum vignette strength; 0.0f disables.
    float maxStrength = 0.6f;
    // Time for a full 0.0f -> maxStrength change.
    float easeSeconds = 0.2f;
};

// Linear ramp from 0.0f at startSpeed to maxStrength at fullSpeed, clamped.
// Negative speed counts as 0.0f; fullSpeed <= startSpeed is a step at startSpeed.
inline float vignetteTarget(float speed, const VignetteParams& p)
{
    if (p.maxStrength <= 0.0f) {
        return 0.0f;
    }

    if (speed < 0.0f) {
        speed = 0.0f;
    }

    if (p.fullSpeed <= p.startSpeed) {
        return (speed >= p.startSpeed) ? p.maxStrength : 0.0f;
    }

    const float t = (speed - p.startSpeed) / (p.fullSpeed - p.startSpeed);
    const float c = (t < 0.0f) ? 0.0f : ((t > 1.0f) ? 1.0f : t);
    return p.maxStrength * c;
}

// Rate-limited follower of the target.
struct VignetteFilter {
    // Current vignette strength.
    float value = 0.0f;

    // Reset the follower to zero.
    void reset()
    {
        value = 0.0f;
    }

    // Advance value toward target without overshoot, limited by maxStrength / easeSeconds.
    float step(float target, float dt, const VignetteParams& p)
    {
        if (p.maxStrength <= 0.0f) {
            value = 0.0f;
            return 0.0f;
        }

        if (target < 0.0f) {
            target = 0.0f;
        }
        if (target > p.maxStrength) {
            target = p.maxStrength;
        }

        if (dt < 0.0f) {
            dt = 0.0f;
        }
        if (dt > 0.1f) {
            dt = 0.1f;
        }

        if (p.easeSeconds <= 0.0f) {
            value = target;
            return value;
        }

        const float maxStep = (p.maxStrength / p.easeSeconds) * dt;
        if (value < target) {
            value += maxStep;
            if (value > target) {
                value = target;
            }
        } else if (value > target) {
            value -= maxStep;
            if (value < target) {
                value = target;
            }
        }

        return value;
    }
};
}
