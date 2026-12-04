#pragma once
#include <cmath>

// Roomscale Physical Walking (6-DOF -> Pawn Body Follow + Out-of-Bounds Camera Reset).
//
// When the player physically walks in their play space while on walkable ground:
//   - Drives a gentle walk stick (LX, LY) toward the head's horizontal offset from g_centre so
//     UE3's own physics and collision move Faith's body underneath the player's real head.
//   - Reports how much of Faith's actual pawn displacement should be absorbed into g_centre so
//     the VR camera stays stationary in the world while the body catches up.
//   - If Faith cannot move (blocked by a wall, or in a non-walkable / parkour state) and the
//     head offset exceeds outOfBoundsM, triggers a clean horizontal camera reset back onto Faith.
// Pure and header-only so tools/test-roomscale-walk.cpp can verify every branch deterministically.
namespace mevr {

struct RoomscaleWalkConfig {
    bool  enabled        = true;
    float deadbandM      = 0.10f;  // ignore small leans/head sway (< 10 cm)
    float fullWalkM      = 0.35f;  // offset at which roomscale walk reaches maxStick
    float minStick       = 0.42f;  // just above UE3's 0.40 walk floor so Faith actually steps
    float maxStick       = 0.70f;  // stay below 0.784 sprint gate (walk only, never accidental sprint)
    float outOfBoundsM   = 0.55f;  // reset camera back to Faith if blocked/unwalkable past 55 cm
    float oobHoldSec     = 0.15f;  // brief grace so a quick lean doesn't snap immediately
};

struct RoomscaleWalkInput {
    float dtSec          = 1.0f / 72.0f;
    bool  walkableState  = false;  // Walking(1) or Crouch(15), grounded, not in parkour/cutscene
    bool  manualMoving   = false;  // player is actively using thumbstick or arm-swing
    // Horizontal head offset from g_centre in head-local metres (+right, +forward).
    float offRightM      = 0.0f;
    float offFwdM        = 0.0f;
    // Actual pawn displacement since last tick in head-local metres (+right, +forward).
    float pawnMovedRightM = 0.0f;
    float pawnMovedFwdM   = 0.0f;
};

struct RoomscaleWalkOutput {
    bool  injectStick    = false;
    float stickX         = 0.0f;   // +right
    float stickY         = 0.0f;   // +forward
    // Amount (metres, head-local) to advance g_centre horizontally to absorb Faith's real step.
    float consumeRightM  = 0.0f;
    float consumeFwdM    = 0.0f;
    // True when head exceeded outOfBoundsM while blocked or in an unwalkable section -> rebase centre.
    bool  resetCamera    = false;
};

struct RoomscaleWalk {
    bool  drivingLastFrame = false;
    float oobTimer         = 0.0f;

    void reset() { drivingLastFrame = false; oobTimer = 0.0f; }

    RoomscaleWalkOutput update(const RoomscaleWalkInput& in,
                               const RoomscaleWalkConfig& cfg = RoomscaleWalkConfig{})
    {
        RoomscaleWalkOutput out;
        float dt = in.dtSec;
        if (!(dt > 0.0f)) dt = 0.0f;
        if (dt > 0.1f) dt = 0.1f;

        if (!cfg.enabled || !std::isfinite(in.offRightM) || !std::isfinite(in.offFwdM)) {
            reset();
            return out;
        }

        // First, if we were driving Faith last frame on walkable ground, absorb the portion of
        // Faith's real movement that closed the gap toward the player's head.
        float remR = in.offRightM;
        float remF = in.offFwdM;
        if (drivingLastFrame && in.walkableState && !in.manualMoving) {
            const float dist0 = std::sqrt(remR * remR + remF * remF);
            if (dist0 > 1e-4f) {
                const float ux = remR / dist0, uy = remF / dist0;
                const float toward = in.pawnMovedRightM * ux + in.pawnMovedFwdM * uy;
                if (toward > 0.0f) {
                    const float take = (toward < dist0) ? toward : dist0;
                    out.consumeRightM = ux * take;
                    out.consumeFwdM   = uy * take;
                    remR -= out.consumeRightM;
                    remF -= out.consumeFwdM;
                }
            }
        }

        const float dist = std::sqrt(remR * remR + remF * remF);
        const bool canDrive = in.walkableState && !in.manualMoving;

        if (canDrive && dist > cfg.deadbandM) {
            const float span = cfg.fullWalkM - cfg.deadbandM;
            float t = (span > 1e-4f) ? (dist - cfg.deadbandM) / span : 1.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            const float mag = cfg.minStick + t * (cfg.maxStick - cfg.minStick);
            out.injectStick = true;
            out.stickX = (remR / dist) * mag;
            out.stickY = (remF / dist) * mag;
            drivingLastFrame = true;
        } else {
            drivingLastFrame = false;
        }

        // Out-of-bounds guard: if the player walked past outOfBoundsM and Faith cannot follow
        // (either blocked against a wall so dist stays > outOfBoundsM, or in a non-walkable
        // section), reset the horizontal camera centre back onto Faith cleanly.
        if (dist > cfg.outOfBoundsM) {
            oobTimer += dt;
            if (oobTimer >= cfg.oobHoldSec) {
                out.resetCamera = true;
                out.injectStick = false;
                out.stickX = out.stickY = 0.0f;
                drivingLastFrame = false;
                oobTimer = 0.0f;
            }
        } else {
            oobTimer = 0.0f;
        }

        return out;
    }
};

// Playspace-as-Ground-Truth: direct 1:1 swept capsule sync via UE3 Actor.MoveSmooth.
//
// Instead of injecting fake thumbstick input (which has latency, minimum walk speed, and
// animation inertia), every frame on walkable ground we sweep Faith's real collision cylinder
// by the exact horizontal delta between the HMD and g_centre (using the same XrRoomOffsetToUE
// basis as BuildDirectEyeMatrix), then advance g_centre by the exact displacement MoveSmooth
// achieved. In open walkable space g_centre glides 1:1 under the player with zero leash; only
// genuine wall/geometry blocking allows residual offset to accumulate and trigger pushback.
struct PlayspaceGroundTruthConfig {
    bool  enabled            = true;
    float epsilonM           = 0.002f; // 2 mm: zero deadband, skips idle zero-vector sweeps
    float maxStepM           = 0.35f;  // max single-tick sweep (35 cm) so parkour exits don't tunnel
    float stairStepHeightUU  = 35.0f;  // UE3 Pawn.MaxStepHeight for physical stair step-up
    float wallBlockM         = 0.45f;  // allow corner peeks / leans up to 45 cm when blocked by a wall
    float wallBlockHoldSec   = 0.20f;  // brief grace while pressed into a solid wall
    float nonWalkableOobM    = 0.85f;  // generous roomscale freedom during ledges/pipes/cutscenes
    float nonWalkableHoldSec = 0.25f;
};

struct PlayspaceStepRequest {
    bool  shouldMove    = false;
    float reqWorldXY[2] = { 0.0f, 0.0f };
    float reqDistM      = 0.0f;
};

inline PlayspaceStepRequest EvalPlayspaceStep(const float headXZ[2],
                                              const float centreXZ[2],
                                              float worldScale,
                                              float worldYawRad,
                                              const PlayspaceGroundTruthConfig& cfg = PlayspaceGroundTruthConfig{})
{
    PlayspaceStepRequest r;
    if (!cfg.enabled || !(worldScale > 1.0f) ||
        !std::isfinite(headXZ[0]) || !std::isfinite(headXZ[1]) ||
        !std::isfinite(centreXZ[0]) || !std::isfinite(centreXZ[1]) ||
        !std::isfinite(worldYawRad)) {
        return r;
    }
    float dx = headXZ[0] - centreXZ[0];
    float dz = headXZ[1] - centreXZ[1];
    const float distM = std::sqrt(dx * dx + dz * dz);
    if (!(distM > cfg.epsilonM)) return r;

    float stepM = distM;
    if (cfg.maxStepM > 0.0f && distM > cfg.maxStepM) {
        const float k = cfg.maxStepM / distM;
        dx *= k;
        dz *= k;
        stepM = cfg.maxStepM;
    }
    // Same basis as view_anchor.h::XrRoomOffsetToUE: tx = -dz * scale, ty = dx * scale
    const float tx = -dz * worldScale;
    const float ty =  dx * worldScale;
    const float cy = std::cos(worldYawRad), sy = std::sin(worldYawRad);
    r.reqWorldXY[0] = tx * cy - ty * sy;
    r.reqWorldXY[1] = tx * sy + ty * cy;
    r.reqDistM      = stepM;
    r.shouldMove    = true;
    return r;
}

inline void EvalPlayspaceConsume(const float beforeWorldXY[2],
                                 const float afterWorldXY[2],
                                 const float reqWorldXY[2],
                                 float reqDistM,
                                 float worldScale,
                                 float worldYawRad,
                                 float outRoomXZ[2],
                                 bool* outBlocked)
{
    outRoomXZ[0] = 0.0f;
    outRoomXZ[1] = 0.0f;
    if (outBlocked) *outBlocked = false;
    if (!(worldScale > 1.0f) || !(reqDistM > 0.0f) ||
        !std::isfinite(beforeWorldXY[0]) || !std::isfinite(beforeWorldXY[1]) ||
        !std::isfinite(afterWorldXY[0]) || !std::isfinite(afterWorldXY[1]) ||
        !std::isfinite(reqWorldXY[0]) || !std::isfinite(reqWorldXY[1]) ||
        !std::isfinite(worldYawRad)) {
        return;
    }
    float dUE[2] = { afterWorldXY[0] - beforeWorldXY[0], afterWorldXY[1] - beforeWorldXY[1] };
    // Guard against MoveSmooth depenetration pushing the capsule opposite to the requested step
    // or jumping farther than requested (which would push g_centre away from the head and cause
    // a frame-to-frame oscillation / screen shake against walls and button consoles).
    const float reqLenUU = std::sqrt(reqWorldXY[0] * reqWorldXY[0] + reqWorldXY[1] * reqWorldXY[1]);
    if (reqLenUU > 1e-4f) {
        const float dot = dUE[0] * reqWorldXY[0] + dUE[1] * reqWorldXY[1];
        if (dot <= 0.0f) {
            if (outBlocked) *outBlocked = (reqDistM > 0.02f);
            return;
        }
        const float actLenUU = std::sqrt(dUE[0] * dUE[0] + dUE[1] * dUE[1]);
        if (actLenUU > reqLenUU) {
            const float k = reqLenUU / actLenUU;
            dUE[0] *= k;
            dUE[1] *= k;
        }
    }
    const float cy = std::cos(worldYawRad), sy = std::sin(worldYawRad);
    const float tx = ( dUE[0] * cy + dUE[1] * sy) / worldScale;
    const float ty = (-dUE[0] * sy + dUE[1] * cy) / worldScale;
    outRoomXZ[0] =  ty;
    outRoomXZ[1] = -tx;
    const float actualDistM = std::sqrt(outRoomXZ[0] * outRoomXZ[0] + outRoomXZ[1] * outRoomXZ[1]);
    if (outBlocked) {
        *outBlocked = (reqDistM > 0.02f) && (actualDistM < reqDistM * 0.5f);
    }
}

struct PlayspaceWallGuard {
    float timer = 0.0f;

    void reset() { timer = 0.0f; }

    bool update(float dtSec,
                float residualDistM,
                bool walkableState,
                bool blocked,
                const PlayspaceGroundTruthConfig& cfg = PlayspaceGroundTruthConfig{})
    {
        if (!cfg.enabled || !std::isfinite(residualDistM)) {
            timer = 0.0f;
            return false;
        }
        float dt = dtSec;
        if (!(dt > 0.0f)) dt = 0.0f;
        if (dt > 0.1f) dt = 0.1f;

        if (walkableState) {
            // In open walkable space, never push back — MoveSmooth moves Faith 1:1 with the player.
            if (!blocked || residualDistM <= cfg.wallBlockM) {
                timer = 0.0f;
                return false;
            }
            timer += dt;
            if (timer >= cfg.wallBlockHoldSec) {
                timer = 0.0f;
                return true;
            }
            return false;
        }

        // Non-walkable states (parkour, air, cutscenes): allow generous roomscale freedom.
        if (residualDistM <= cfg.nonWalkableOobM) {
            timer = 0.0f;
            return false;
        }
        timer += dt;
        if (timer >= cfg.nonWalkableHoldSec) {
            timer = 0.0f;
            return true;
        }
        return false;
    }
};

} // namespace mevr
