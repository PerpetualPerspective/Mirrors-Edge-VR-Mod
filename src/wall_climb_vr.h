#pragma once
#include <cmath>
#include <cstdint>

// Native-VR Vertical Wall-Run, Apex Slow-Mo, Double-Hand Shove, Cross-Gap Spin,
// Anti-Infinite-Climb Lock, Two-Stage Haptics, and Horizontal Wall-Run Alignment.
// Pure and header-only so tools/test-wall-climb-vr.cpp can drive every transition deterministically.
namespace mevr {

struct Vec3f {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline float dot2(float ax, float ay, float bx, float by) { return ax * bx + ay * by; }
inline float len2(float x, float y) { return std::sqrt(x * x + y * y); }

enum class WallClimbState : int {
    Idle = 0,
    WallAscent = 1,
    ApexSlowMo = 2,
    CrossGapSpin = 3
};

struct WallClimbConfig {
    bool  enabled             = true;
    float entryLockoutSec     = 0.15f;   // blocks shove detection right after wall-climb entry
    float apexVelZUU          = 140.0f;  // entering ApexSlowMo when vertical velocity drops below this
    float slowMoScale         = 0.22f;   // target TimeDilation at top of vertical wall-run (ApexSlowMo)
    float spinSlowMoScale     = 0.22f;   // stays slowed down throughout CrossGapSpin airtime until grab/wall/ground
    float slowMoRampInSec     = 0.04f;   // snappy ramp into slow-mo at apex
    float slowMoRampOutSec    = 0.12f;   // smooth ramp back to 1.0x on grab/vault/landing
    float apexGraceSec        = 0.28f;   // 200..300 ms hang grace window (wall-clock seconds)
    float maxSpinAirSec       = 3.00f;   // safety cap for CrossGapSpin slow-mo on huge drops
    float reachRatio          = 0.24f;   // d_inward >= 0.24 * playerHeight (~38 cm)
    float contactPlaneRatio   = 0.18f;   // soft haptic contact plane during ApexSlowMo
    float shoveSpeedMS        = 1.00f;   // inward hand push velocity threshold
    float launchOutSpeedUU    = 440.0f;  // outward launch speed strictly along Wall A normal
    float launchUpSpeedUU     = 470.0f;  // fixed upward boost on shove launch
    float alignExitDeg        = 40.0f;   // (unused for midair exit; kept for struct compatibility)
    float oppositeDotMax      = -0.50f;  // n_new . n_old < -0.5 means opposing wall
    int   maxBounces          = 3;       // cap consecutive rebounds to prevent dizziness/cable twist
    float wallRunBadAngleDeg  = 55.0f;   // horizontal wall-run alignment warning threshold
};

struct WallClimbInput {
    float dtRealSec     = 1.0f / 72.0f;
    int   moveState     = 0;             // TdPawn EMovement byte
    bool  grounded      = false;         // Walking / Crouch / Slide / Landing
    bool  grabbing      = false;         // Grabbing(3) / Climb(21) / IntoGrab(14) / IntoClimb(22)
    bool  wallClimbing  = false;         // MoveWallClimbing(6)
    bool  wallRunning   = false;         // MoveWallRunLeft(5) / MoveWallRunRight(4) / MoveWallRun(40)
    bool  nearClimbable = false;         // ledge/pipe inside grab volume (suppresses shove)
    bool  gripL         = false;
    bool  gripR         = false;
    bool  weaponHeld    = false;
    bool  weaponInLeft  = false;         // if weaponHeld, off-hand is the opposite hand
    float playerHeightM = 1.65f;         // StandingEyeHeightM
    float velZUU        = 0.0f;          // Pawn.Velocity.Z (UU/s)
    // Outward normal of the current wall (world XY, unit length) when wallClimbing/wallRunning.
    bool  haveWallNormal = false;
    float wallNx        = 0.0f, wallNy = 0.0f;
    // Player headset horizontal forward direction (world XY, unit length).
    float headFwdX      = 1.0f, headFwdY = 0.0f;
    // Head-relative hand positions (metres, world XY) and velocities (m/s, world XY).
    bool  trackedL      = false, trackedR = false;
    float handRelLX     = 0.0f, handRelLY = 0.0f;
    float handRelRX     = 0.0f, handRelRY = 0.0f;
    float handVelLX     = 0.0f, handVelLY = 0.0f;
    float handVelRX     = 0.0f, handVelRY = 0.0f;
    // Horizontal wall-run tangent (world XY, unit length) for alignment check.
    bool  haveWallRunTangent = false;
    float wallTanX      = 0.0f, wallTanY = 0.0f;
};

struct WallClimbOutput {
    WallClimbState state       = WallClimbState::Idle;
    float timeScale            = 1.0f;   // desired WorldInfo.TimeDilation (1.0 when inactive)
    bool  controlTimeScale     = false;  // true while mod owns TimeDilation (including ramp-out)
    bool  launchNow            = false;  // true on the exact frame Double-Hand Shove launches
    Vec3f launchVelUU          = {};     // outward normal + upward boost velocity to write
    bool  suppressCameraYaw    = false;  // true during CrossGapSpin so UE3 cannot yank yaw 180
    bool  hapticContact        = false;  // Stage 1: soft tap when hands hit wall plane in ApexSlowMo
    bool  hapticLaunch         = false;  // Stage 2: heavy pulse on shove launch
    bool  blockedSameWall      = false;  // Anti-infinite-climb blocked same wall plane
    bool  wallRunBadAlignment  = false;  // horizontal wall-run drift warning
    bool  hapticWallRunWarn    = false;  // one-shot pulse when entering bad horizontal alignment
};

struct WallClimbVR {
    WallClimbState state       = WallClimbState::Idle;
    float stateTime            = 0.0f;
    float currentScale         = 1.0f;
    float targetScale          = 1.0f;
    bool  controllingTime      = false;
    bool  contactHapticSent    = false;
    bool  alignedForExit       = false;
    bool  prevBadAlign         = false;

    // Wall A normal (unit XY, pointing OUTWARD from Wall A into the room).
    bool  haveActiveWall       = false;
    float activeNx             = 0.0f, activeNy = 0.0f;

    // Anti-infinite-climb lock: remembered across air time until grounded or opposing wall.
    bool  hasLastWall          = false;
    float lastNx               = 0.0f, lastNy = 0.0f;
    int   bounceCount          = 0;

    void reset() { *this = WallClimbVR{}; }

    WallClimbOutput update(const WallClimbInput& in, const WallClimbConfig& cfg = WallClimbConfig{})
    {
        WallClimbOutput out;
        float dt = in.dtRealSec;
        if (!(dt > 0.0f)) dt = 0.0f;
        if (dt > 0.1f) dt = 0.1f;

        if (!cfg.enabled) {
            if (controllingTime) {
                currentScale = 1.0f;
                controllingTime = false;
                out.timeScale = 1.0f;
                out.controlTimeScale = true; // one final restore frame to 1.0
            }
            state = WallClimbState::Idle;
            return out;
        }

        // Normalize wall normal & head forward safely.
        float wnX = in.wallNx, wnY = in.wallNy;
        bool wnOk = in.haveWallNormal;
        if (wnOk) {
            const float l = len2(wnX, wnY);
            if (l > 1e-4f) { wnX /= l; wnY /= l; } else wnOk = false;
        }
        float hfX = in.headFwdX, hfY = in.headFwdY;
        {
            const float l = len2(hfX, hfY);
            if (l > 1e-4f) { hfX /= l; hfY /= l; } else { hfX = 1.0f; hfY = 0.0f; }
        }

        // Horizontal wall-run alignment check.
        if (in.wallRunning && in.haveWallRunTangent) {
            const float tl = len2(in.wallTanX, in.wallTanY);
            if (tl > 1e-4f) {
                const float tx = in.wallTanX / tl, ty = in.wallTanY / tl;
                const float cosLim = std::cos(cfg.wallRunBadAngleDeg * 0.0174532925f);
                const float d = std::fabs(dot2(hfX, hfY, tx, ty));
                if (d < cosLim) {
                    out.wallRunBadAlignment = true;
                    if (!prevBadAlign) out.hapticWallRunWarn = true;
                }
            }
        }
        prevBadAlign = out.wallRunBadAlignment;

        // Grounding resets anti-infinite-climb lock and bounce cap.
        if (in.grounded) {
            hasLastWall = false;
            bounceCount = 0;
            if (state != WallClimbState::Idle) {
                state = WallClimbState::Idle;
                stateTime = 0.0f;
                targetScale = 1.0f;
            }
        }

        // Grabbing a ledge/pipe always takes priority and exits slow-mo cleanly.
        if (in.grabbing && state != WallClimbState::Idle) {
            state = WallClimbState::Idle;
            stateTime = 0.0f;
            targetScale = 1.0f;
        }

        auto startAscent = [&](float nx, float ny, bool snapScaleNow) {
            state = WallClimbState::WallAscent;
            stateTime = 0.0f;
            haveActiveWall = true;
            activeNx = nx; activeNy = ny;
            contactHapticSent = false;
            alignedForExit = false;
            targetScale = 1.0f;
            if (snapScaleNow) currentScale = 1.0f;
        };

        // Check entry into WALL_ASCENT (either from Idle or chaining from CrossGapSpin onto Wall B).
        if (in.wallClimbing && !in.grabbing) {
            const float nx = wnOk ? wnX : -hfX;
            const float ny = wnOk ? wnY : -hfY;
            if (state == WallClimbState::Idle) {
                const bool sameWall = hasLastWall && (dot2(nx, ny, lastNx, lastNy) >= cfg.oppositeDotMax);
                if (sameWall || bounceCount >= cfg.maxBounces) {
                    out.blockedSameWall = true;
                } else {
                    startAscent(nx, ny, false);
                }
            } else if (state == WallClimbState::CrossGapSpin) {
                // Contact with opposing wall chains straight into WALL_ASCENT and snaps time to 1.0x.
                const bool opposing = haveActiveWall && (dot2(nx, ny, activeNx, activeNy) < cfg.oppositeDotMax);
                if (opposing && bounceCount < cfg.maxBounces) {
                    startAscent(nx, ny, true);
                }
            }
        }

        // Helper: evaluate Double-Hand Shove (or single off-hand shove when weapon is held).
        auto checkShove = [&](bool* outInContactPlane) -> bool {
            if (outInContactPlane) *outInContactPlane = false;
            if (!haveActiveWall) return false;
            // Climb priority: suppress if either Grip is held or a climbable surface is in reach.
            if (in.gripL || in.gripR || in.nearClimbable) return false;

            const float heightM = (in.playerHeightM > 1.0f && in.playerHeightM < 2.3f)
                                ? in.playerHeightM : 1.65f;
            const float reachDist   = cfg.reachRatio * heightM;
            const float contactDist = cfg.contactPlaneRatio * heightM;

            // Inward wall normal is (-activeNx, -activeNy).
            const float inNx = -activeNx, inNy = -activeNy;
            const float dL = dot2(in.handRelLX, in.handRelLY, inNx, inNy);
            const float dR = dot2(in.handRelRX, in.handRelRY, inNx, inNy);
            const float vL = dot2(in.handVelLX, in.handVelLY, inNx, inNy);
            const float vR = dot2(in.handVelRX, in.handVelRY, inNx, inNy);

            const bool lContact = in.trackedL && dL >= contactDist;
            const bool rContact = in.trackedR && dR >= contactDist;
            const bool lShove   = in.trackedL && dL >= reachDist && vL >= cfg.shoveSpeedMS;
            const bool rShove   = in.trackedR && dR >= reachDist && vR >= cfg.shoveSpeedMS;

            if (in.weaponHeld) {
                // Relax to single off-hand shove when a weapon is held.
                const bool offContact = in.weaponInLeft ? rContact : lContact;
                const bool offShove   = in.weaponInLeft ? rShove   : lShove;
                if (outInContactPlane) *outInContactPlane = offContact;
                return offShove;
            }
            if (outInContactPlane) *outInContactPlane = (lContact && rContact);
            return lShove && rShove;
        };

        auto fireShoveLaunch = [&]() {
            state = WallClimbState::CrossGapSpin;
            stateTime = 0.0f;
            alignedForExit = false;
            hasLastWall = true;
            lastNx = activeNx; lastNy = activeNy;
            ++bounceCount;
            // Snap immediately to full airtime slow-mo on push-off so early shoves feel slowed right away.
            currentScale = cfg.spinSlowMoScale;
            targetScale = cfg.spinSlowMoScale;
            controllingTime = true;
            out.launchNow = true;
            out.suppressCameraYaw = true;
            out.launchVelUU = {
                activeNx * cfg.launchOutSpeedUU,
                activeNy * cfg.launchOutSpeedUU,
                cfg.launchUpSpeedUU
            };
            out.hapticLaunch = true;
        };

        // Per-state update.
        stateTime += dt;
        switch (state) {
        case WallClimbState::Idle:
            targetScale = 1.0f;
            break;

        case WallClimbState::WallAscent:
            if (!in.wallClimbing) {
                state = WallClimbState::Idle;
                stateTime = 0.0f;
                targetScale = 1.0f;
                break;
            }
            if (stateTime >= cfg.entryLockoutSec) {
                if (checkShove(nullptr)) {
                    fireShoveLaunch();
                    break;
                }
                if (in.velZUU <= cfg.apexVelZUU) {
                    state = WallClimbState::ApexSlowMo;
                    stateTime = 0.0f;
                    contactHapticSent = false;
                    targetScale = cfg.slowMoScale;
                    controllingTime = true;
                }
            }
            break;

        case WallClimbState::ApexSlowMo: {
            bool inContact = false;
            const bool shoved = checkShove(&inContact);
            if (inContact && !contactHapticSent) {
                contactHapticSent = true;
                out.hapticContact = true;
            }
            if (shoved) {
                fireShoveLaunch();
                break;
            }
            if (stateTime >= cfg.apexGraceSec || (!in.wallClimbing && stateTime > 0.08f)) {
                // Grace window expired: record wall for anti-infinite-climb and drop at 1.0x.
                hasLastWall = true;
                lastNx = activeNx; lastNy = activeNy;
                state = WallClimbState::Idle;
                stateTime = 0.0f;
                targetScale = 1.0f;
            }
            break;
        }

        case WallClimbState::CrossGapSpin: {
            out.suppressCameraYaw = true;
            // Stay at full slow-mo for the ENTIRE airtime! Slow-mo exits cleanly when:
            //   - chaining into an opposing wall (WallClimbing -> snaps to 1.0x, then slows at apex)
            //   - grabbing / vaulting a ledge, pipe, or bar (in.grabbing -> ramps to 1.0x)
            //   - landing on ground (in.grounded -> ramps to 1.0x)
            //   - or the safety cap (maxSpinAirSec) expires on an open drop.
            targetScale = cfg.spinSlowMoScale;
            if (stateTime >= cfg.maxSpinAirSec) {
                state = WallClimbState::Idle;
                stateTime = 0.0f;
                targetScale = 1.0f;
            }
            break;
        }
        }

        // Smoothly ramp TimeDilation toward targetScale.
        if (controllingTime || std::fabs(currentScale - targetScale) > 1e-4f) {
            const float rampSec = (targetScale < currentScale) ? cfg.slowMoRampInSec : cfg.slowMoRampOutSec;
            const float step = (rampSec > 1e-4f) ? (dt / rampSec) * (1.0f - cfg.slowMoScale) : 1.0f;
            if (currentScale > targetScale) {
                currentScale -= step;
                if (currentScale < targetScale) currentScale = targetScale;
            } else if (currentScale < targetScale) {
                currentScale += step;
                if (currentScale > targetScale) currentScale = targetScale;
            }
            out.timeScale = currentScale;
            out.controlTimeScale = true;
            if (state == WallClimbState::Idle && std::fabs(currentScale - 1.0f) <= 1e-4f) {
                currentScale = 1.0f;
                out.timeScale = 1.0f;
                controllingTime = false; // one last frame with controlTimeScale=true restores 1.0
            }
        }

        out.state = state;
        return out;
    }
};

} // namespace mevr
