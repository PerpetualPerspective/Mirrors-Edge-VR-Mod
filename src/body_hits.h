#pragma once
// Physical hits (2026-12-01): a closed fist, or a thrown weapon, that actually reaches an enemy's
// body is the hit. Pure logic, no game memory - tools/test-body-hits.cpp runs it directly.
//
// "can we make the punching based on hands into fist and those hands hitting the enemy being the
//  actual hit register... in order to prevent cheese make it a certain speed"
// "when weapons are thrown at enemies it does damage (but not super slow speeds)"
//
// Contact: the body is the enemy's skeleton - one sphere per bone of its third-person mesh, from
// the pose the game is drawing this frame. The fist (or the thrown gun) is swept from where it was
// last frame to where it is now, so a fast punch cannot tunnel through between two frames.
//
// Anti-cheese, in this order:
//   - speed is the controller's own speed in the room (OpenXR base-space velocity), not its speed
//     in the world, so running or sliding into an enemy with a fist held out is not a punch;
//   - the fist must be moving INTO the body (not grazing past or pulling out of it);
//   - the speed is judged at the moment of contact. A slow touch spends the stroke: speeding up
//     while already inside the body does nothing;
//   - one hit per stroke. The fist must come clear of that enemy (or open) before it can hit again.
#include <cmath>
#include <cstdint>

namespace mevr {

struct HitVec { float x, y, z; };

inline HitVec HitSub(HitVec a, HitVec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline float  HitDot(HitVec a, HitVec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float  HitLen(HitVec a) { return std::sqrt(HitDot(a, a)); }

// Squared distance from point p to segment a-b; *t is the parameter of the closest point.
inline float HitSegmentPointDist2(HitVec a, HitVec b, HitVec p, float* t)
{
    const HitVec ab = HitSub(b, a), ap = HitSub(p, a);
    const float len2 = HitDot(ab, ab);
    float s = len2 > 1e-8f ? HitDot(ap, ab) / len2 : 0.0f;
    s = s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;
    if (t) *t = s;
    const HitVec c = { a.x + ab.x * s - p.x, a.y + ab.y * s - p.y, a.z + ab.z * s - p.z };
    return HitDot(c, c);
}

struct BodyContact {
    bool   touching = false;
    int    bone = -1;        // index into the bone list
    float  along = 1.0f;     // 0..1 along the sweep where it first reached the bone
    float  distance = 0.0f;  // closest approach to that bone
    bool   startedInside = false;   // every bone it touches, it began inside: no fresh entry
    HitVec point{};          // the striking point at contact
    HitVec bonePos{};
};

// Sweep a-b against bone spheres of the given radius. The contact is the bone the sweep ENTERS
// earliest (smallest parameter along the sweep), so a punch reports the first thing it strikes,
// not the deepest bone it would end up nearest.
//
// "Started inside" is per bone (2026-12-04). It used to flag the whole sweep as soon as the sweep
// began inside ANY bone, and the fist caller drops such sweeps - so a right hook that first grazed
// the enemy's outstretched gun arm (fast, but side-on: the gate rightly stays armed for the head or
// torso a frame later) was still inside that arm's 20 cm sphere on the next frame, and its square
// entry into the chest or head was thrown away as "started inside" (08:58 run: every right punch
// logged as a miss, with frames entering the torso at 3.8-9.5 m/s). Now a bone the sweep starts
// inside is not a contact; a fresh entry into any other bone is. Only when there is no fresh entry
// is the contact a started-inside one (the earliest such bone, at t = 0).
inline BodyContact HitSweepBones(HitVec a, HitVec b, const HitVec* bones, int count, float radius)
{
    BodyContact fresh, inside;
    const float r2 = radius * radius;
    const HitVec ab = HitSub(b, a);
    const float A = HitDot(ab, ab);
    for (int i = 0; i < count; ++i) {
        float tClosest = 0.0f;
        const float d2 = HitSegmentPointDist2(a, b, bones[i], &tClosest);
        if (d2 > r2) continue;
        // Entry: the smallest t with |a + t*ab - bone| = radius (0 if the sweep starts inside).
        const HitVec ap = HitSub(a, bones[i]);
        const float C = HitDot(ap, ap) - r2;
        const bool startsIn = C <= 0.0f;
        float t = 0.0f;
        if (!startsIn && A > 1e-8f) {
            const float B = 2.0f * HitDot(ap, ab);
            const float disc = B * B - 4.0f * A * C;
            t = disc > 0.0f ? (-B - std::sqrt(disc)) / (2.0f * A) : tClosest;
            t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        }
        BodyContact& best = startsIn ? inside : fresh;
        if (!best.touching || t < best.along - 1e-4f ||
            (std::fabs(t - best.along) <= 1e-4f && d2 < best.distance * best.distance)) {
            best.touching = true; best.bone = i; best.along = t; best.distance = std::sqrt(d2);
            best.startedInside = startsIn;
            best.point = { a.x + ab.x * t, a.y + ab.y * t, a.z + ab.z * t };
            best.bonePos = bones[i];
        }
    }
    return fresh.touching ? fresh : inside;
}

// Speed (m/s) at which `velocity` (m/s) carries the striking point toward `bonePos`. Negative when
// moving away. Only the part of the motion that drives INTO the body counts.
inline float HitClosingSpeed(HitVec velocity, HitVec from, HitVec bonePos)
{
    HitVec d = HitSub(bonePos, from);
    const float len = HitLen(d);
    if (len < 1e-4f) return HitLen(velocity);   // already at the bone: any motion drives into it
    d = { d.x / len, d.y / len, d.z / len };
    return HitDot(velocity, d);
}

// Effective punch speed into the body over the last `windowMs`:
// - A sample moving away from the bone (closing <= 0) never counts.
// - A sample moving genuinely into the bone (within ~70 deg of the inward normal, i.e.
//   closing >= 0.35 * speed) contributes its full room speed, so hooks and uppercuts that catch
//   the side of a head or rib bone register alongside straight jabs.
// - A near-perpendicular graze (closing < 0.35 * speed) only contributes its small inward
//   component, so brushing past an enemy still fails.
// - A single sample is not enough because the drawn fist lags the controller by a frame or two
//   (measured 2026-12-01: hands at 7-10 m/s recorded as 0 or negative at contact).
inline float HitPeakClosingSpeed(const HitVec* velocities, const double* times, int count, double now,
                                 double windowMs, HitVec from, HitVec bonePos)
{
    float best = -1e9f;
    for (int i = 0; i < count; ++i) {
        if (times[i] <= 0.0 || now - times[i] > windowMs || times[i] - now > windowMs) continue;
        const float c = HitClosingSpeed(velocities[i], from, bonePos);
        const float spd = HitLen(velocities[i]);
        const float eff = (c > 0.0f && spd > 1e-4f && c >= 0.35f * spd) ? spd : c;
        if (eff > best) best = eff;
    }
    return best;
}
constexpr double kPunchSpeedWindowMs = 150.0;

enum class FistHit { None, NotFist, Wait, TooSlow, Hit };

// One per hand.
struct FistHitGate {
    bool      armed = true;
    bool      fist = false;
    uintptr_t spentOn = 0;      // the enemy the last stroke touched; must come clear of it

    void reset() { *this = FistHitGate{}; }
    // Would this grip value be a fist now? (No state change.)
    bool isFist(float grip) const { return grip >= (fist ? 0.35f : 0.65f); }

    // grip: the trigger-finger-free grip value 0..1. touching/target: this frame's sweep result.
    // roomSpeed: peak room-space fist speed (m/s) in the punch window.
    // clearOfSpent: the fist is well outside the body of `spentOn` (or that enemy is gone).
    // Anti-cheese: a genuinely slow touch (roomSpeed < minSpeed) spends the stroke so resting a
    // fist on someone and twitching does nothing. A real fast punch (roomSpeed >= minSpeed) that
    // grazes an outer limb at a shallow angle (closingSpeed < minSpeed) does NOT spend the stroke,
    // so it still registers when the knuckles reach the head or torso a frame later.
    FistHit update(float grip, bool touching, uintptr_t target, float closingSpeed,
                   float minSpeed, bool clearOfSpent, float roomSpeed = 0.0f)
    {
        fist = grip >= (fist ? 0.35f : 0.65f);
        if (!fist) { armed = true; spentOn = 0; return FistHit::NotFist; }
        if (!armed) {
            if (spentOn == 0 || clearOfSpent) { armed = true; spentOn = 0; }
            else return FistHit::Wait;
        }
        if (!touching || !target) return FistHit::None;
        if (closingSpeed >= minSpeed) {
            armed = false; spentOn = target;
            return FistHit::Hit;
        }
        if (roomSpeed >= minSpeed) return FistHit::None;   // fast punch grazing an outer edge: keep armed
        armed = false; spentOn = target;                   // slow touch: stroke is spent
        return FistHit::TooSlow;
    }
};

// One per thrown weapon in flight. It strikes at most once; a contact below the speed (a lob, or
// a gun rolling into someone's feet) ends it without damage.
struct ThrownHitGate {
    bool done = false;
    FistHit update(bool touching, float closingSpeed, float minSpeed)
    {
        if (done) return FistHit::Wait;
        if (!touching) return FistHit::None;
        done = true;
        return closingSpeed >= minSpeed ? FistHit::Hit : FistHit::TooSlow;
    }
};

// Bone sphere radius, wrist-to-knuckles forward offset, and the margin a spent fist must clear,
// in centimetres. `pose.worldPosition` is the limb IK wrist effector; offsetting forward along
// the hand axis puts the strike point at the knuckles where the player sees impact.
constexpr float kFistKnuckleOffsetCm = 9.0f;
constexpr float kBodyBoneRadiusCm    = 20.0f;   // covers bone centerline to torso/head surface + fist radius
constexpr float kBodyClearMarginCm   = 4.0f;   // re-arm once 4 cm outside the 20 cm sphere (24 cm)
// A thrown gun is 30-80 cm long, so edge/barrel clips count; and it bounces off the enemy's collision
// cylinder, which keeps its centre ~40-50 cm from the spine joints (2026-12-03: throws that visibly struck
// an enemy never came within 30 cm of a joint, so most did nothing).
constexpr float kThrownBoneRadiusCm  = 48.0f;

} // namespace mevr
