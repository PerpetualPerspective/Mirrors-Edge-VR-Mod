#pragma once
// VR-native slow-mo disarm (2026-12-01). Pure logic, no game memory - tools/test-disarm-choreo.cpp
// tests it directly, and tools/sim/combat_sim.py ports it.
//
// The rule: Y while the enemy's weapon flashes (TdMOVE_Disarm.DisarmState >= 2) starts this, and
// from then on it always ends with the enemy disarmed and down - unless the player dies, the level
// changes, or the player deliberately walks away. There is no way to fail it by being slow: after
// autoFinishSec of real time it completes by itself.
//
// Never enters TdMOVE_Disarm (move 18): Faith stays in free VR Walking. Targets are the enemy's live
// 3P weapon and head bones in world space.
//   Beat 1 (GrabGun):     near-frozen time. Close a hand within grabRadiusCm of the enemy's gun.
//   Beat 2 (StrikeOrRip): punch the enemy with the OTHER hand (a physical hit after the grab), or
//                         pull the gripped gun ripDistCm from where it was grabbed.
//   Finish:               the game layer takes the gun into the grabbing hand and knocks the enemy
//                         out; time returns to normal.
#include <cmath>
#include <cstdint>

namespace mevr {

struct DisarmVec { float x, y, z; };

enum class DisarmPhase { Idle, GrabGun, StrikeOrRip };

struct DisarmChoreoConfig {
    float grabRadiusCm   = 28.0f;   // reach radius around the enemy's weapon bone
    float ripDistCm      = 18.0f;   // pull the gripped gun this far from the grab point to rip it free
    float ripSpeedMs     = 0.0f;    // 0 = any deliberate pull counts, at any speed
    float maxRangeCm     = 320.0f;  // walking this far away is the only player-chosen cancel
    float waitScale      = 0.02f;   // near-frozen while waiting for the player's action
    float moveScale      = 0.55f;   // flow speed while a hand moves briskly in beat 2
    float surgeScale     = 0.35f;   // brief surge right after latching the gun
    float surgeSec       = 0.14f;
    float gripOn         = 0.65f;
    float gripOff        = 0.30f;
    float tauUpSec       = 0.05f;
    float tauDownSec     = 0.10f;
    float autoFinishSec  = 20.0f;   // real seconds; then it completes by itself (0 = never)
};

struct DisarmChoreoInput {
    bool      startRequest = false;     // Y pressed while the weapon flashed
    uintptr_t targetPawn = 0;
    bool      targetAlive = false;
    DisarmVec weaponPos{};              // enemy's live weapon bone (cm)
    DisarmVec headPos{};                // enemy's live head bone (cm)
    DisarmVec playerPos{};              // player body position (cm)
    bool      handValid[2]   = { false, false };
    DisarmVec handPos[2]{};             // player's rendered hand positions (cm)
    float     handGrip[2]    = { 0.0f, 0.0f };
    float     handSpeedMs[2] = { 0.0f, 0.0f };
    // Physical hits (combat_body_hits.inl): hitSeq counts every delivered hit; the last one was by
    // lastHitHand and landed on the target if lastHitOnTarget. A punch only finishes beat 2 if it
    // came from the free hand AFTER the grab - the grabbing fist reaching the forearm does not.
    uint32_t  hitSeq = 0;
    int       lastHitHand = -1;
    bool      lastHitOnTarget = false;
    float     dtReal = 0.011f;          // real (undilated) seconds since the last update
};

struct DisarmChoreoOutput {
    DisarmPhase phase = DisarmPhase::Idle;
    bool        controlTimeScale = false;
    float       timeScale = 1.0f;
    int         gunHand = -1;           // 0=left, 1=right once latched (or chosen at auto-finish)
    bool        handNearTarget[2] = { false, false };
    bool        haptic[2] = { false, false };
    bool        justStarted = false;
    bool        justLatched = false;
    bool        triggerFinish = false;  // take the gun into gunHand and knock the enemy out
    bool        autoFinished = false;   // the finish came from autoFinishSec, not the player
    bool        justEnded = false;      // finished or cancelled: restore time, clear cues
    DisarmVec   cuePos{};
    bool        cueActive = false;
};

struct DisarmChoreoState {
    DisarmPhase phase = DisarmPhase::Idle;
    uintptr_t   targetPawn = 0;
    int         gunHand = -1;
    DisarmVec   grabOrigin{};
    uint32_t    latchSeq = 0;
    float       smoothedScale = 1.0f;
    float       surgeLeft = 0.0f;
    float       elapsedSec = 0.0f;

    void reset() { *this = DisarmChoreoState{}; }

    static float dist(DisarmVec a, DisarmVec b)
    {
        const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    DisarmChoreoOutput finish(int hand, bool automatic)
    {
        DisarmChoreoOutput out{};
        out.triggerFinish = true;
        out.autoFinished = automatic;
        out.justEnded = true;
        out.controlTimeScale = true;
        out.timeScale = 1.0f;
        out.gunHand = hand;
        out.haptic[0] = out.haptic[1] = true;
        reset();
        return out;
    }

    DisarmChoreoOutput update(const DisarmChoreoInput& in, const DisarmChoreoConfig& cfg)
    {
        DisarmChoreoOutput out{};
        const float dt = (in.dtReal > 0.0f && in.dtReal < 0.25f) ? in.dtReal : 0.011f;

        if (phase == DisarmPhase::Idle) {
            if (!in.startRequest || !in.targetPawn || !in.targetAlive) return out;
            phase = DisarmPhase::GrabGun;
            targetPawn = in.targetPawn;
            gunHand = -1;
            smoothedScale = cfg.waitScale;
            surgeLeft = 0.0f;
            elapsedSec = 0.0f;
            out.justStarted = true;
        }

        // Ends without a finish only if the enemy is gone (dead counts as done) or the player
        // walked away.
        const bool sameTarget = in.targetPawn == targetPawn && in.targetAlive;
        const bool inRange = dist(in.playerPos, in.headPos) <= cfg.maxRangeCm;
        if (!sameTarget || !inRange) {
            out.justEnded = true;
            out.controlTimeScale = true;
            out.timeScale = 1.0f;
            reset();
            return out;
        }
        elapsedSec += dt;
        if (cfg.autoFinishSec > 0.0f && elapsedSec > cfg.autoFinishSec)
            return finish(gunHand >= 0 ? gunHand : 1, true);

        out.controlTimeScale = true;
        float targetScale = cfg.waitScale;

        if (phase == DisarmPhase::GrabGun) {
            out.cueActive = true;
            out.cuePos = in.weaponPos;
            int bestHand = -1;
            float bestDist = 1e9f;
            for (int h = 0; h < 2; ++h) {
                if (!in.handValid[h]) continue;
                const float d = dist(in.handPos[h], in.weaponPos);
                if (d <= cfg.grabRadiusCm) {
                    out.handNearTarget[h] = true;
                    if (in.handGrip[h] >= cfg.gripOn && d < bestDist) { bestDist = d; bestHand = h; }
                }
            }
            if (bestHand >= 0) {
                phase = DisarmPhase::StrikeOrRip;
                gunHand = bestHand;
                grabOrigin = in.handPos[bestHand];
                latchSeq = in.hitSeq;        // hits up to now never count for beat 2
                surgeLeft = cfg.surgeSec;
                out.justLatched = true;
                out.haptic[bestHand] = true;
                out.cuePos = in.headPos;
            }
        } else if (phase == DisarmPhase::StrikeOrRip) {
            out.cueActive = true;
            out.cuePos = in.headPos;
            out.gunHand = gunHand;
            const int freeHand = 1 - gunHand;
            if (in.handValid[freeHand] && dist(in.handPos[freeHand], in.headPos) <= cfg.grabRadiusCm)
                out.handNearTarget[freeHand] = true;

            // Let go of the gun: back to beat 1 (not a cancel).
            if (!in.handValid[gunHand] || in.handGrip[gunHand] < cfg.gripOff) {
                phase = DisarmPhase::GrabGun;
                gunHand = -1;
                out.cuePos = in.weaponPos;
            } else {
                const float ripDist = dist(in.handPos[gunHand], grabOrigin);
                const bool ripped = ripDist >= cfg.ripDistCm && in.handSpeedMs[gunHand] >= cfg.ripSpeedMs;
                const bool punched = in.lastHitOnTarget && in.hitSeq != latchSeq && in.lastHitHand == freeHand;
                if (punched || ripped) return finish(gunHand, false);
                // Brisk hand motion lets time flow a little faster.
                const float fast = in.handSpeedMs[freeHand] > in.handSpeedMs[gunHand]
                    ? in.handSpeedMs[freeHand] : in.handSpeedMs[gunHand];
                if (fast > 0.6f) {
                    float b = (fast - 0.6f) / 2.0f;
                    if (b > 1.0f) b = 1.0f;
                    targetScale = cfg.waitScale + b * (cfg.moveScale - cfg.waitScale);
                }
            }
        }

        if (surgeLeft > 0.0f) {
            surgeLeft -= dt;
            if (targetScale < cfg.surgeScale) targetScale = cfg.surgeScale;
        }

        const float tau = targetScale > smoothedScale ? cfg.tauUpSec : cfg.tauDownSec;
        const float alpha = tau > 1e-4f ? (1.0f - std::exp(-dt / tau)) : 1.0f;
        smoothedScale += (targetScale - smoothedScale) * alpha;
        if (smoothedScale < cfg.waitScale) smoothedScale = cfg.waitScale;
        if (smoothedScale > 1.0f) smoothedScale = 1.0f;

        out.phase = phase;
        out.gunHand = gunHand;
        out.timeScale = smoothedScale;
        return out;
    }
};

} // namespace mevr
