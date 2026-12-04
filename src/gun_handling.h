// Gun handling (docs/GUN_HANDLING.md): pure math for the tracked-gun system shared by every
// firearm Faith can pick up. Header-only so tools/test-gun-handling.cpp can drive it.
//
// Frame convention inside this header ("gun frame"): +X barrel forward, +Y right, +Z up,
// origin at the primary (trigger) hand's grip. World quantities are in centimetres, angles in
// degrees, time in seconds. The integration converts to and from UE3 units.
//
// Pipeline, per frame:
//   one-hand orientation (tracked controller + grip trim)
//     -> two-hand lever (support hand latched on the fore-end steers the barrel)
//     -> weight filter (heavier guns trail the hand, bounded lag, boost on big swings)
//     -> droop (heavy guns sag when held in one hand)
//     -> recoil offset (spring-damped kick in the gun frame; shots follow the kicked barrel)
// Pump/bolt cycling and grip hysteresis are small state machines fed with raw tracked poses.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace mevr {
namespace gun {

// ------------------------------------------------------------------ small vector/quaternion kit
struct V3 { float x = 0, y = 0, z = 0; };
struct Q  { float x = 0, y = 0, z = 0, w = 1; };   // same layout as XrQuaternionf

inline V3 Add(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 Sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 Mul(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float Len(V3 a) { return sqrtf(Dot(a, a)); }
inline V3 Norm(V3 a) { const float l = Len(a); return l > 1e-6f ? Mul(a, 1.0f / l) : V3{ 1, 0, 0 }; }
inline float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float Smooth01(float t) { t = Clamp(t, 0, 1); return t * t * (3 - 2 * t); }

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg = kPi / 180.0f;

inline Q QMul(Q a, Q b)
{
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
             a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
inline Q QConj(Q q) { return { -q.x, -q.y, -q.z, q.w }; }
inline Q QNorm(Q q)
{
    const float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(l > 1e-6f)) return Q{};
    return { q.x / l, q.y / l, q.z / l, q.w / l };
}
inline V3 QRot(Q q, V3 v)
{
    const V3 u{ q.x, q.y, q.z };
    const V3 t = Mul(Cross(u, v), 2.0f);
    return Add(Add(v, Mul(t, q.w)), Cross(u, t));
}
inline Q QAxisAngle(V3 axis, float rad)
{
    const V3 a = Norm(axis);
    const float s = sinf(rad * 0.5f);
    return { a.x * s, a.y * s, a.z * s, cosf(rad * 0.5f) };
}
inline float QDot(Q a, Q b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
// Angle between two orientations, degrees, in [0, 180].
inline float QAngleDeg(Q a, Q b)
{
    const float d = fabsf(QDot(QNorm(a), QNorm(b)));
    return 2.0f * acosf(Clamp(d, 0.0f, 1.0f)) / kDeg;
}
inline Q QSlerp(Q a, Q b, float t)
{
    float d = QDot(a, b);
    if (d < 0) { b = { -b.x, -b.y, -b.z, -b.w }; d = -d; }
    if (d > 0.9995f) {
        return QNorm({ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t });
    }
    const float th = acosf(Clamp(d, -1, 1));
    const float s = sinf(th);
    const float wa = sinf((1 - t) * th) / s, wb = sinf(t * th) / s;
    return { a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb };
}
// Shortest rotation taking unit direction a onto unit direction b.
inline Q QFromTo(V3 a, V3 b)
{
    a = Norm(a); b = Norm(b);
    const float d = Dot(a, b);
    if (d > 0.999999f) return Q{};
    if (d < -0.999999f) {
        V3 axis = Cross({ 1, 0, 0 }, a);
        if (Len(axis) < 1e-3f) axis = Cross({ 0, 1, 0 }, a);
        return QAxisAngle(axis, kPi);
    }
    const V3 c = Cross(a, b);
    return QNorm({ c.x, c.y, c.z, 1.0f + d });
}

// ------------------------------------------------------------------ weapon classes
enum class GunClass : int {
    None = 0,      // not a firearm we track (bag, grenades, riot shield, nothing equipped)
    Pistol,        // Colt 1911, Glock 18c, Beretta 93R
    Taser,
    Smg,           // Steyr TMP (one-handed)
    CompactSmg,    // MP5K (two-handed, no stock)
    Rifle,         // G36C, SCAR-L
    MachineGun,    // FN Minimi
    PumpShotgun,   // Remington 870, Neostead
    Sniper,        // Barrett M95 (bolt-action, scoped)
    UnknownLong,   // any other TdWeapon_ class: treated as a rifle
    Count
};

inline bool Contains(const char* s, const char* sub) { return s && sub && strstr(s, sub) != nullptr; }

// Classify from the weapon object's class name (e.g. "TdWeapon_Shotgun_Remington870").
inline GunClass Classify(const char* cls)
{
    if (!cls || !*cls) return GunClass::None;
    if (Contains(cls, "Bag") || Contains(cls, "Grenade") || Contains(cls, "RiotShield")) return GunClass::None;
    if (Contains(cls, "Taser")) return GunClass::Taser;
    if (Contains(cls, "Pistol")) return GunClass::Pistol;
    if (Contains(cls, "MP5K")) return GunClass::CompactSmg;
    if (Contains(cls, "SMG")) return GunClass::Smg;
    if (Contains(cls, "Shotgun")) return GunClass::PumpShotgun;
    if (Contains(cls, "Sniper")) return GunClass::Sniper;
    if (Contains(cls, "Machinegun") || Contains(cls, "MachineGun")) return GunClass::MachineGun;
    if (Contains(cls, "AssaultRifle") || Contains(cls, "Rifle")) return GunClass::Rifle;
    if (strncmp(cls, "TdWeapon_", 9) == 0) {
        // Abstract bases and anything not a firearm stay untracked.
        if (!strcmp(cls, "TdWeapon_Light") || !strcmp(cls, "TdWeapon_Heavy")) return GunClass::None;
        return GunClass::UnknownLong;
    }
    return GunClass::None;
}

enum class Cycle : int { None = 0, Pump = 1, Bolt = 2 };

// H3VR-style recoil profile: an impulse per shot into four spring-damped channels.
struct RecoilProfile {
    float riseDeg;      // muzzle rise per shot at full (one-hand) multiplier
    float riseMaxDeg;   // accumulated rise cap
    float yawDeg;       // random side kick, +/-
    float rollDeg;      // random twist, +/-
    float pushCm;       // straight-back push per shot
    float pushMaxCm;
    float springHz;     // return-spring natural frequency
    float damping;      // damping ratio (<1 = slight overshoot back into the grip)
};

struct GunProfile {
    const char* name;
    bool  twoHanded;        // a long gun (one hand still works, it just wobbles/droops)
    bool  stock;            // has a stock that can be braced on the shoulder/cheek
    bool  scope;
    Cycle cycle;
    float followHz;         // weight filter follow frequency at 100 %
    float lagBoundDeg;      // max lag behind the hand at 100 % (0 = unbounded)
    float droopDeg;         // one-handed sag at full droop
    float supportRadiusCm;  // support-hand latch radius around the support point
    float supportFrac;      // support point: this fraction of the grip->muzzle distance forward
    float stockBackCm;      // butt of the stock behind the grip
    RecoilProfile recoil;
    float hapticAmp;        // shot pulse at full multiplier
    float hapticSec;
};

// Our own tuning. Recoil ordering follows the game's DefaultWeapons.ini RecoilAmount values
// (shotguns 3, pistols 2, Barrett/Minimi 1, TMP 0.6, Beretta 0.5); magnitudes are VR-feel picks.
inline const GunProfile& Profile(GunClass c)
{
    static const GunProfile kTable[(int)GunClass::Count] = {
        // name          2H     stock  scope  cycle        Hz    bound droop sup  frac  stock
        { "none",        false, false, false, Cycle::None,  0.0f, 0.0f,  0.0f, 0.0f, 0.0f, 0.0f,
          { 0, 0, 0, 0, 0, 0, 10.0f, 0.6f }, 0.0f, 0.0f },
        // Recoil retuned after the first headset test (2026-11-28): a 4 deg pistol flip about the
        // grip moved the muzzle ~1.4 cm for ~30 ms and read as no recoil at all.
        { "pistol",      false, false, false, Cycle::None, 14.0f, 0.0f,  0.0f, 20.0f, 0.0f, 0.0f,
          { 10.0f, 24.0f, 2.5f, 4.0f, 2.5f, 5.0f, 7.0f, 0.5f }, 0.45f, 0.035f },
        { "taser",       false, false, false, Cycle::None, 14.0f, 0.0f,  0.0f, 20.0f, 0.0f, 0.0f,
          { 4.0f, 10.0f, 1.0f, 1.5f, 1.2f, 3.0f, 8.0f, 0.55f }, 0.30f, 0.030f },
        { "smg",         false, false, false, Cycle::None,  8.0f, 8.0f,  3.0f, 16.0f, 0.45f, 0.0f,
          { 3.0f, 14.0f, 1.6f, 1.5f, 1.2f, 4.0f, 10.0f, 0.55f }, 0.30f, 0.025f },
        { "compact smg", true, false, false, Cycle::None,  6.0f, 11.0f, 6.0f, 20.0f, 0.50f, 0.0f,
          { 2.6f, 13.0f, 1.4f, 1.2f, 1.2f, 4.0f, 9.0f, 0.55f }, 0.30f, 0.025f },
        { "rifle",       true,  true,  false, Cycle::None,  4.5f, 14.0f, 9.0f, 24.0f, 0.45f, 30.0f,
          { 2.5f, 12.0f, 1.2f, 1.0f, 1.5f, 4.0f, 8.0f, 0.6f }, 0.35f, 0.030f },
        { "machine gun", true,  true,  false, Cycle::None,  2.4f, 22.0f, 24.0f, 24.0f, 0.40f, 34.0f,
          { 3.0f, 16.0f, 2.0f, 1.2f, 2.0f, 5.0f, 6.5f, 0.55f }, 0.50f, 0.035f },
        { "pump shotgun", true, true,  false, Cycle::Pump,  3.4f, 17.0f, 11.0f, 24.0f, 0.50f, 30.0f,
          { 16.0f, 28.0f, 3.0f, 5.0f, 5.0f, 8.0f, 5.5f, 0.5f }, 0.85f, 0.060f },
        { "sniper",      true,  true,  true,  Cycle::Bolt,  2.6f, 20.0f, 22.0f, 24.0f, 0.55f, 22.0f,
          { 13.0f, 24.0f, 2.0f, 4.0f, 6.0f, 9.0f, 5.0f, 0.5f }, 0.90f, 0.070f },
        { "long gun",    true,  true,  false, Cycle::None,  4.5f, 14.0f, 9.0f, 24.0f, 0.45f, 30.0f,
          { 2.5f, 12.0f, 1.2f, 1.0f, 1.5f, 4.0f, 8.0f, 0.6f }, 0.35f, 0.030f },
    };
    const int i = (int)c;
    return kTable[(i >= 0 && i < (int)GunClass::Count) ? i : 0];
}

// Recoil/haptic multiplier from how the gun is held.
//   one hand 1.0; support hand on a long gun 0.45 (0.6 on one-handed classes);
//   stock braced on shoulder/cheek x0.55 on top (stocked guns only).
inline float HoldMultiplier(const GunProfile& p, bool supported, bool braced)
{
    float m = 1.0f;
    if (supported) m *= p.twoHanded ? 0.45f : 0.6f;
    if (braced && p.stock) m *= 0.55f;
    return m;
}

// ------------------------------------------------------------------ grip hysteresis
struct GripEdge {
    bool held = false, rising = false, falling = false;
    void reset() { held = rising = falling = false; }
    void update(float value, bool tracked)
    {
        const bool was = held;
        if (!tracked) held = false;
        else if (!held && value >= 0.60f) held = true;
        else if (held && value < 0.35f) held = false;
        rising = held && !was;
        falling = !held && was;
    }
};

// ------------------------------------------------------------------ weight filter
// The presented gun rotation chases the target through an exponential smoother with a hard
// lag bound. Past 60 % of the bound the follow rate rises smoothly, up to double, so heavy
// guns feel heavy in small motions but never trail far behind in big swings.
class WeightFilter {
public:
    void reset() { m_valid = false; }
    bool valid() const { return m_valid; }
    Q value() const { return m_q; }
    // scale = user weight percentage / 100. 0 turns weight off.
    Q update(Q target, float dt, float hz, float boundDeg, float scale)
    {
        target = QNorm(target);
        if (!m_valid || !(scale > 0.0f) || !(hz > 0.0f) || !(dt > 0.0f) || dt > 0.1f) {
            m_q = target; m_valid = true; return m_q;
        }
        float f = hz / scale;
        const float bound = boundDeg > 0.0f ? boundDeg * scale : 0.0f;
        const float ang = QAngleDeg(m_q, target);
        if (ang > 70.0f) { m_q = target; return m_q; }
        if (bound > 0.0f) {
            const float r = ang / bound;
            if (r > 0.6f) f *= 1.0f + Smooth01((r - 0.6f) / 0.4f);
        }
        const float alpha = 1.0f - expf(-2.0f * kPi * f * dt);
        m_q = QNorm(QSlerp(m_q, target, alpha));
        if (bound > 0.0f) {
            const float after = QAngleDeg(m_q, target);
            if (after > bound) m_q = QNorm(QSlerp(target, m_q, bound / after));
        }
        return m_q;
    }
private:
    Q m_q{};
    bool m_valid = false;
};

// ------------------------------------------------------------------ droop
// Heavy guns sag (muzzle down) when held in one hand, and lift back when the support hand
// takes the weight. Sag builds over ~1.2 s, recovery takes ~0.15 s.
class Droop {
public:
    void reset() { m_deg = 0; }
    float deg() const { return m_deg; }
    float update(float dt, float maxDeg, bool supported)
    {
        if (!(dt > 0.0f)) return m_deg;
        if (dt > 0.1f) dt = 0.1f;
        const float target = supported ? 0.0f : maxDeg;
        const float tau = target > m_deg ? 1.2f : 0.15f;
        m_deg += (target - m_deg) * (1.0f - expf(-dt / tau));
        if (fabsf(m_deg) < 1e-3f) m_deg = 0;
        return m_deg;
    }
    // Rotation in the gun frame: muzzle pitched down by deg about +Y (right).
    Q offset() const { return QAxisAngle({ 0, 1, 0 }, m_deg * kDeg); }
private:
    float m_deg = 0;
};

// ------------------------------------------------------------------ support latch + lever
// A free hand that squeezes grip within the profile's radius of the support point latches.
// While latched, the barrel is steered so the latched gun-local direction (primary -> support
// at latch time) points at the support hand. Influence ramps in over 0.08 s and eases out over
// 0.2 s on release; it never snaps.
class SupportLatch {
public:
    void reset() { m_latched = false; m_w = 0; m_badSpan = 0; m_localDir = { 1, 0, 0 }; m_wasInside = false; }
    bool latched() const { return m_latched; }
    float weight() const { return Smooth01(m_w); }
    V3 localDir() const { return m_localDir; }

    // supportDistCm: support hand to the gun's support point. spanCm: primary to support hand.
    // supportLocal: support hand position in the gun frame (for the latch direction).
    // canSteer: false for guns without a fore-end (pistol cup) - support only, no lever.
    // Latches on a fresh squeeze inside the radius, or when an already-squeezed hand moves in.
    void update(float dt, const GripEdge& grip, bool handFree, float radiusCm,
                float supportDistCm, float spanCm, V3 supportLocal, bool canSteer = true)
    {
        if (!(dt > 0.0f)) dt = 0.0f;
        if (dt > 0.1f) dt = 0.1f;
        const bool inside = radiusCm > 0.0f && supportDistCm <= radiusCm;
        const bool entered = inside && !m_wasInside;
        m_wasInside = inside;
        if (!m_latched) {
            if ((grip.rising || (grip.held && entered)) && handFree && inside &&
                spanCm >= kMinSpanCm && spanCm <= kMaxSpanCm) {
                m_latched = true;
                m_badSpan = 0;
                const V3 d = Norm(supportLocal);
                // Keep the latched direction in front of the grip; a hand right at the grip
                // (pistol cup) steers nothing but still counts as support.
                m_localDir = (Len(supportLocal) > 4.0f && d.x > 0.2f) ? d : V3{ 1, 0, 0 };
                m_steers = canSteer && Len(supportLocal) > 4.0f && d.x > 0.2f;
            }
        } else {
            if (!grip.held || !handFree) m_latched = false;
            else if (spanCm < kMinSpanCm * 0.5f || spanCm > kMaxSpanCm) {
                m_badSpan += dt;
                if (m_badSpan > 0.15f) m_latched = false;
            } else m_badSpan = 0;
        }
        const bool steer = m_latched && m_steers;
        if (steer) m_w = (m_w + dt / 0.08f) > 1.0f ? 1.0f : m_w + dt / 0.08f;
        else m_w = (m_w - dt / 0.20f) < 0.0f ? 0.0f : m_w - dt / 0.20f;
    }
    static constexpr float kMinSpanCm = 6.0f;
    static constexpr float kMaxSpanCm = 110.0f;
private:
    bool m_latched = false, m_steers = false, m_wasInside = false;
    float m_w = 0, m_badSpan = 0;
    V3 m_localDir{ 1, 0, 0 };
};

// Two-hand orientation: rotate the one-hand orientation so the latched gun-local direction
// points from the primary grip toward the support hand, blended by w (0 = one hand).
inline Q LeverAim(Q oneHand, V3 primary, V3 support, V3 latchedLocalDir, float w)
{
    if (!(w > 0.0f)) return oneHand;
    const V3 current = QRot(oneHand, latchedLocalDir);
    const V3 want = Norm(Sub(support, primary));
    const Q two = QNorm(QMul(QFromTo(current, want), oneHand));
    return QNorm(QSlerp(oneHand, two, Clamp(w, 0, 1)));
}

// ------------------------------------------------------------------ scope precision filter
// With the eye at the scope, aim passes through an adaptive low-pass: about 5 Hz at rest,
// rising 1.2 Hz per degree of error past a 0.25 deg dead-band, capped at 25 Hz. Slow tremor
// is smoothed; deliberate swings follow almost at once.
class AdaptiveAim {
public:
    void reset() { m_valid = false; }
    Q update(Q target, float dt)
    {
        if (!m_valid || !(dt > 0.0f) || dt > 0.1f) { m_q = target; m_valid = true; return m_q; }
        const float err = QAngleDeg(m_q, target);
        float f = 5.0f + (err > 0.25f ? (err - 0.25f) * 1.2f : 0.0f);
        if (f > 25.0f) f = 25.0f;
        m_q = QNorm(QSlerp(m_q, target, 1.0f - expf(-2.0f * kPi * f * dt)));
        return m_q;
    }
private:
    Q m_q{};
    bool m_valid = false;
};

// ------------------------------------------------------------------ pump / bolt cycling
// After each shot the gun must be cycled before it fires again (when cycling is required).
// The handle (pump fore-end or bolt) follows the gripping hand's displacement along the barrel,
// measured relative to the gun: back to the rear stop, then home to chamber.
struct CycleConfig {
    float grabRadiusCm;   // fresh grip within this distance of the handle starts the stroke
    float rearCm;         // travel that counts as the rear stop
    float homeCm;         // back within this distance of home chambers the round
    float maxTravelCm;    // visual travel limit
};
inline CycleConfig CycleConfigFor(Cycle c)
{
    // Bolt: the radius is measured from the PALM (2026-12-01). It used to be 18 cm from the wrist,
    // so grabs fired 10-18 cm away and the hand jumped onto the knob.
    // 6 cm, not 8: with the bolt closed the knob is only 8.3 cm from the palm on the pistol grip,
    // so a wider radius would turn re-gripping the gun into a bolt grab.
    // Stroke from the game's own bolt cycle (AS_C1P_TwoHanded_M95 standfire, frames 26-38): a
    // STRAIGHT pull of 15.0 cm, no handle rotation. Rear stop at 12 so a full pull is a real pull;
    // home within 1 cm of closed.
    if (c == Cycle::Bolt) return { 6.0f, 12.0f, 1.0f, 15.0f };   // Barrett M95 bullpup bolt (closed knob Z=24.4)
    return { 18.0f, 7.0f, 2.0f, 10.0f };                          // pump shotguns (Remington870 / Neostead)
}

// ------------------------------------------------------------------ mesh-measured weapon geometry
// Coordinates in Wep_Root (RightWeapon bone 49) local cm (1 UU = 1 cm in Mirror's Edge):
//   +Z = barrel forward, -Y = up (toward sights/scope), -X = right (ejection port / bolt handle).
// Measured directly from the game's WP_*.upk SkeletalMesh vertices, bones and sockets.
struct WeaponGeom {
    bool  hasForeEnd      = false;        // false for pistols/taser -> pistol cup at primary hand
    V3    supportRoot     = { 0, 0, 0 };  // fore-end / handguard / vertical foregrip / pump point
    bool  hasAuthoredHand = false;        // exact LeftHand pose from AS_C1P_TwoHanded_*.upk (WeaponPose)
    V3    authoredLeftPos = { 0, 0, 0 };  // LeftHand wrist in Wep_Root (RightWeapon 49) local cm
    Q     authoredLeftQ   = { 0, 0, 0, 1 };
    bool  hasBolt         = false;        // true for Barrett M95
    // The game's own right hand on the bolt knob (standfire frame 30), in Wep_Root cm with the
    // bolt CLOSED: the hand rides the bolt, so subtract travel along +Z to place it.
    bool  hasAuthoredBoltHand = false;
    V3    authoredBoltHandPos = { 0, 0, 0 };
    Q     authoredBoltHandQ   = { 0, 0, 0, 1 };
    V3    boltRoot        = { 0, 0, 0 };  // bolt knob position in Wep_Root cm
    bool  hasScope        = false;        // true for Barrett M95
    V3    scopeOcular     = { 0, 0, 0 };  // eyepiece lens center in Wep_Root cm
    V3    scopeObjective  = { 0, 0, 0 };  // front lens center in Wep_Root cm
    float scopeRadiusCm   = 2.3f;         // ocular lens radius in cm
    float stockButtZ      = 0.0f;         // stock butt Z in Wep_Root cm (0 on all long guns)
};

inline WeaponGeom GeometryFor(const char* cls)
{
    WeaponGeom g{};
    if (Contains(cls, "Barret") || Contains(cls, "Sniper") || Contains(cls, "M95")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f,  2.0f, 52.0f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 3.443f, 4.120f, 47.483f };
        g.authoredLeftQ   = { -0.4450f, 0.0240f, -0.8944f, 0.0388f };
        g.hasBolt         = true;
        // The knob ball on SK_M95's Wep_Slide vertices (outermost -X cm of the handle) WITH THE
        // BOLT CLOSED. The mesh's bind pose has the bolt fully back (Wep_Slide Z 7.45); every
        // AS_C1P_TwoHanded_M95 pose the game draws, and so the pose lock, has it at Z 25.63. The
        // earlier (-5.5, -2.0, 7.4) and (-6.0, 0.9, 6.3) were both on the open bolt, 18 cm behind.
        // tools/sim/bolt_preview.py draws it.
        g.boltRoot        = { -6.07f, 2.44f, 24.37f };
        // Measured from the game's bolt cycle (standfire frame 30, 10.2 cm back, + travel) with
        // the same rel-to-RightWeapon convention as authoredLeftQ above (which that method
        // reproduces to 4 decimals). Over the stroke the game's hand stays within ~1 cm of this.
        g.hasAuthoredBoltHand = true;
        g.authoredBoltHandPos = { -7.90f, 5.16f, 17.63f };
        g.authoredBoltHandQ   = { -0.4570f, 0.4485f, 0.5679f, 0.5172f };
        g.hasScope        = true;
        g.scopeOcular     = { 0.0f, -9.85f, 26.6f };
        g.scopeObjective  = { 0.0f, -9.85f, 55.0f };
        g.scopeRadiusCm   = 2.3f;
        return g;
    }
    if (Contains(cls, "FNSCARL") || Contains(cls, "SCAR")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f, -1.0f, 55.0f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 4.382f, 1.944f, 45.792f };
        g.authoredLeftQ   = { -0.3713f, 0.0801f, -0.9203f, 0.0941f };
        return g;
    }
    if (Contains(cls, "G36")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f, -1.0f, 57.0f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 4.219f, 3.060f, 47.672f };
        g.authoredLeftQ   = { -0.3713f, 0.0801f, -0.9203f, 0.0941f };
        return g;
    }
    if (Contains(cls, "Remington870") || Contains(cls, "870")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f, -4.5f, 63.1f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 3.653f, -1.610f, 55.603f };
        g.authoredLeftQ   = { -0.3761f, 0.0527f, -0.9247f, 0.0264f };
        return g;
    }
    if (Contains(cls, "Neostead")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f,  1.5f, 60.5f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 4.420f, 6.585f, 55.605f };
        g.authoredLeftQ   = { -0.3762f, 0.0527f, -0.9247f, 0.0264f };
        return g;
    }
    if (Contains(cls, "Minimi") || Contains(cls, "Machinegun") || Contains(cls, "MachineGun")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f,  1.5f, 60.0f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 6.559f, 8.238f, 54.042f };
        g.authoredLeftQ   = { -0.3713f, 0.0801f, -0.9203f, 0.0941f };
        return g;
    }
    if (Contains(cls, "MP5K")) {
        g.hasForeEnd      = true;
        g.supportRoot     = { 0.0f,  2.5f, 49.0f };
        g.hasAuthoredHand = true;
        g.authoredLeftPos = { 4.937f, 3.104f, 42.304f };
        g.authoredLeftQ   = { -0.4326f, 0.6180f, -0.5181f, -0.4031f };
        return g;
    }
    if (Contains(cls, "SteyrTMP") || Contains(cls, "TMP")) {
        g.hasForeEnd  = true;
        g.supportRoot = { 0.0f,  5.0f, 22.5f };      // front vertical foregrip
        return g;
    }
    const GunClass c = Classify(cls);
    if (c == GunClass::Pistol || c == GunClass::Taser || c == GunClass::None) {
        g.hasForeEnd = false;
        return g;
    }
    g.hasForeEnd  = true;
    g.supportRoot = { 0.0f, 0.0f, 55.0f };           // fallback for unknown long gun
    return g;
}

// Scope eye-relief visibility score (0..1) and eye parallax offset relative to the scope tube.
// eyePos, ocularPos in cm (or same units as maxReliefCm). scopeFwd/Right/Up are unit vectors.
struct ScopeEyeResult {
    float visibility = 0.0f;   // 0 = not looking through scope, 1 = centered at ideal eye relief
    float reliefCm   = 0.0f;   // distance behind the ocular lens along -scopeFwd
    float parallaxX  = 0.0f;   // eye offset along scopeRight, normalized by eye-box radius
    float parallaxY  = 0.0f;   // eye offset along scopeUp, normalized by eye-box radius
};

inline ScopeEyeResult EvaluateScopeEye(V3 eyePos, V3 ocularPos, V3 scopeFwd, V3 scopeRight, V3 scopeUp)
{
    ScopeEyeResult r{};
    const V3 toEye = Sub(eyePos, ocularPos);
    r.reliefCm = Dot(toEye, Mul(scopeFwd, -1.0f));
    if (r.reliefCm < 2.0f || r.reliefCm > 42.0f) return r;
    const float offX = Dot(toEye, scopeRight);
    const float offY = Dot(toEye, scopeUp);
    // Eye-box radius widens slightly with distance (cone angle ~14 deg + 2.5 cm base).
    const float boxR = 2.5f + 0.22f * r.reliefCm;
    r.parallaxX = offX / boxR;
    r.parallaxY = offY / boxR;
    const float offNorm = sqrtf(r.parallaxX * r.parallaxX + r.parallaxY * r.parallaxY);
    if (offNorm >= 1.25f) return r;
    // Relief fade: full from 5..28 cm, smooth fade outside.
    float wRelief = 1.0f;
    if (r.reliefCm < 5.0f) wRelief = Smooth01((r.reliefCm - 2.0f) / 3.0f);
    else if (r.reliefCm > 28.0f) wRelief = Smooth01((42.0f - r.reliefCm) / 14.0f);
    const float wAlign = 1.0f - Smooth01((offNorm - 0.55f) / 0.70f);
    r.visibility = Clamp(wRelief * wAlign, 0.0f, 1.0f);
    return r;
}

// ---- telescope mapping (the scope picture stays level with the world) ----
//
// The objective camera looks along F with basis R (right) / U (up) and a square half-FOV whose
// tangent is camTanHalf. On the eye's screen, eR / eU are how far (in screen uv) the eye's view
// moves per unit TANGENT along R / U around the optical axis. A lens pixel at screen offset a
// from the axis is therefore the eye direction inv([eR eU]) * a (tangents), which the optics
// narrow by `mag` before it reaches the camera. Folding that into one 2x2 matrix:
//   tex = 0.5 + M * a,   M = 0.5 / (mag * camTanHalf) * diag(1, -1) * inv([eR eU])
// Head roll rotates eR/eU on screen and M follows, so the picture keeps the world's horizon.
inline bool ScopeTexMap(float eRx, float eRy, float eUx, float eUy, float mag, float camTanHalf,
                        float out[4])
{
    const float det = eRx * eUy - eUx * eRy;
    if (!(std::fabs(det) > 1e-9f) || !(mag > 0.0f) || !(camTanHalf > 0.0f)) return false;
    const float k = 0.5f / (mag * camTanHalf);
    out[0] =  k *  eUy / det;  out[1] = k * -eUx / det;   // tex u from screen offset
    out[2] = -k * -eRy / det;  out[3] = -k * eRx / det;   // tex v (downward) from screen offset
    return std::isfinite(out[0] + out[1] + out[2] + out[3]);
}

// How wide the objective camera must be: the true field the lens can show at this
// magnification. lensTan = the lens radius as seen from the eye (tangent), axisOffTan = how far
// the lens centre sits off the optical axis (tangent). 8% margin so the rim never shows texture
// edge; clamped to a sane optical range.
inline float ScopeCameraTanHalf(float lensTan, float axisOffTan, float mag)
{
    if (!(mag > 0.0f) || !std::isfinite(lensTan + axisOffTan)) return std::tan(2.0f * kDeg);
    const float t = (std::fabs(lensTan) + std::fabs(axisOffTan)) * 1.08f / mag;
    return Clamp(t, std::tan(0.2f * kDeg), std::tan(20.0f * kDeg));
}

// Magnification ring: grab the scope just ahead of the eyepiece and twist. Each 30 degree detent
// is one step; clockwise as the shooter sees it (looking down the scope) zooms in.
constexpr int   kScopeZoomCount = 3;
constexpr float kScopeZoomLevels[kScopeZoomCount] = { 4.0f, 8.0f, 12.0f };
inline int ScopeZoomIndexFor(float mag)
{
    int best = 0;
    for (int i = 1; i < kScopeZoomCount; ++i)
        if (std::fabs(kScopeZoomLevels[i] - mag) < std::fabs(kScopeZoomLevels[best] - mag)) best = i;
    return best;
}

struct ScopeZoomRing {
    static constexpr float kDetentDeg = 30.0f;
    bool  held = false;
    float lastDeg = 0.0f;
    float accDeg = 0.0f;

    void release() { held = false; accDeg = 0.0f; }
    // angleDeg: the hand's roll about the scope axis, counter-clockwise positive as seen from
    // behind the scope. Returns +1 (zoom in), -1 (zoom out) or 0; at most one step per call.
    int update(bool grabbing, float angleDeg)
    {
        if (!grabbing || !std::isfinite(angleDeg)) { release(); return 0; }
        if (!held) { held = true; lastDeg = angleDeg; accDeg = 0.0f; return 0; }
        float d = angleDeg - lastDeg;
        while (d > 180.0f) d -= 360.0f;
        while (d < -180.0f) d += 360.0f;
        lastDeg = angleDeg;
        accDeg += d;
        if (accDeg <= -kDetentDeg) { accDeg += kDetentDeg; return +1; }   // clockwise
        if (accDeg >= kDetentDeg)  { accDeg -= kDetentDeg; return -1; }
        return 0;
    }
};

class CycleAction {
public:
    void reset(bool chambered = true) { m_chambered = chambered; m_gripped = false; m_rear = false; m_travel = 0; m_cycles = 0; }
    void release() { m_gripped = false; m_rear = false; m_travel = 0; }
    bool chambered() const { return m_chambered; }
    bool gripped() const { return m_gripped; }
    bool reachedRear() const { return m_rear; }
    float travel() const { return m_travel; }     // visual handle offset, cm (rearward)
    long cycles() const { return m_cycles; }

    void onShot() { m_chambered = false; m_rear = false; }

    // gripStart: a fresh grip (or a pump hand that is already latched on the fore-end) near
    // the handle. holding: the hand keeps gripping. axialCm: the hand's position along the
    // barrel in the gun frame (rearward positive). releaseChambers: when true (bolt action),
    // releasing grip after reaching the rear stop snaps the bolt forward and chambers the round.
    // stayOpen (bolt, 2026-12-01): letting go leaves the handle where it is, as a real bolt does;
    // a fresh grab carries on from there, and the round chambers only when it is pushed home.
    // Returns true on the frame a round chambers.
    bool update(bool gripStart, bool holding, float handleDistCm, float axialCm, const CycleConfig& c,
                bool releaseChambers = false, bool stayOpen = false)
    {
        bool chamberedNow = false;
        if (!m_gripped) {
            if (!stayOpen) m_travel = 0;
            if (gripStart && holding && handleDistCm <= c.grabRadiusCm) {
                m_gripped = true;
                m_ref = axialCm - (stayOpen ? m_travel : 0.0f);   // no jump when re-taking an open bolt
                if (!stayOpen) m_rear = false;
            }
        }
        if (m_gripped) {
            if (!holding && stayOpen) { m_gripped = false; return false; }
            if (!holding) {
                const bool snapChamber = releaseChambers && m_rear && !m_chambered;
                m_gripped = false;
                m_travel = 0;
                m_rear = false;
                if (snapChamber) { m_chambered = true; ++m_cycles; return true; }
                return false;
            }
            // A round is already chambered: the action stays locked shut. The hand may keep
            // holding, but the handle follows it only after the next shot, measured from where
            // the hand is then.
            if (m_chambered) { m_ref = axialCm; m_travel = 0; m_rear = false; return false; }
            m_travel = Clamp(axialCm - m_ref, 0.0f, c.maxTravelCm);
            if (m_travel >= c.rearCm) m_rear = true;
            if (m_rear && m_travel <= c.homeCm) {
                m_rear = false;
                if (!m_chambered) { m_chambered = true; chamberedNow = true; ++m_cycles; }
            }
        }
        return chamberedNow;
    }
private:
    bool m_chambered = true, m_gripped = false, m_rear = false;
    float m_ref = 0, m_travel = 0;
    long m_cycles = 0;
};

// ------------------------------------------------------------------ recoil
// Four spring-damped channels (rise, side kick, twist, push-back). Each shot is a velocity
// impulse sized so a single shot from rest peaks at the profile's per-shot value; automatic
// fire stacks shots before they settle, up to the caps. The offset moves the presented gun,
// and shots follow the kicked barrel, so follow-ups must be controlled.
class Recoil {
public:
    void reset() { std::memset(m_x, 0, sizeof(m_x)); std::memset(m_v, 0, sizeof(m_v)); m_climb = 0; }
    // Total muzzle rise: the fast kick spring plus the slow climb that builds under sustained fire.
    float riseDeg() const { return m_x[0] + m_climb; }
    float kickDeg() const { return m_x[0]; }
    float climbDeg() const { return m_climb; }
    float yawDeg() const { return m_x[1]; }
    float rollDeg() const { return m_x[2]; }
    float pushCm() const { return m_x[3]; }

    void seed(uint32_t s) { m_rng = s ? s : 0x9E3779B9u; }

    void shot(const RecoilProfile& rp, float holdMul, float userScale)
    {
        m_profile = rp;
        const float k = holdMul * userScale;
        if (!(k > 0.0f)) return;
        const float omega = 2.0f * kPi * rp.springHz;
        const float gain = omega / PeakFactor(rp.damping);
        // Split the rise: most is the fast kick, the rest accumulates as climb that recovers
        // over ~0.3 s, so a single shot peaks near riseDeg while bursts climb.
        m_v[0] += rp.riseDeg * k * (1.0f - kClimbFrac) * gain;
        m_climb += rp.riseDeg * k * kClimbFrac;
        if (rp.riseMaxDeg > 0.0f && m_climb > rp.riseMaxDeg) m_climb = rp.riseMaxDeg;
        m_v[1] += rp.yawDeg * k * Rand() * gain;
        m_v[2] += rp.rollDeg * k * Rand() * gain;
        m_v[3] += rp.pushCm * k * gain;
        m_haveProfile = true;
    }

    void update(float dt)
    {
        if (!m_haveProfile || !(dt > 0.0f)) return;
        if (dt > 0.1f) { reset(); return; }
        const float omega = 2.0f * kPi * m_profile.springHz;
        const float zeta = m_profile.damping;
        m_climb *= expf(-dt / kClimbTau);
        if (m_climb < 1e-3f) m_climb = 0;
        int steps = (int)ceilf(dt / 0.002f);
        if (steps < 1) steps = 1;
        if (steps > 64) steps = 64;
        const float h = dt / (float)steps;
        for (int s = 0; s < steps; ++s) {
            for (int i = 0; i < 4; ++i) {
                const float a = -omega * omega * m_x[i] - 2.0f * zeta * omega * m_v[i];
                m_v[i] += a * h;
                m_x[i] += m_v[i] * h;
            }
            // Caps: rise (kick + climb) and push hold at their maximum under automatic fire.
            const float riseCap = m_profile.riseMaxDeg > 0.0f ? (m_profile.riseMaxDeg - m_climb) : 0.0f;
            const float caps[4] = { riseCap > 0.01f ? riseCap : 0.01f, m_profile.riseMaxDeg,
                                    m_profile.riseMaxDeg, m_profile.pushMaxCm };
            for (int i = 0; i < 4; ++i) {
                if (caps[i] > 0.0f && fabsf(m_x[i]) > caps[i]) {
                    m_x[i] = m_x[i] > 0 ? caps[i] : -caps[i];
                    if (m_v[i] * m_x[i] > 0) m_v[i] = 0;
                }
            }
        }
        bool rest = m_climb == 0.0f;
        for (int i = 0; i < 4; ++i) if (fabsf(m_x[i]) > 1e-3f || fabsf(m_v[i]) > 1e-2f) rest = false;
        if (rest) reset();
    }

    // Rotation in the gun frame (muzzle up = rotation about -Y; side kick about +Z; twist about +X).
    Q offset() const
    {
        const Q yaw = QAxisAngle({ 0, 0, 1 }, m_x[1] * kDeg);
        const Q rise = QAxisAngle({ 0, 1, 0 }, -riseDeg() * kDeg);
        const Q roll = QAxisAngle({ 1, 0, 0 }, m_x[2] * kDeg);
        return QNorm(QMul(QMul(yaw, rise), roll));
    }
    // Translation in the gun frame (straight back).
    V3 push() const { return { -m_x[3], 0, 0 }; }

    // Peak displacement of x'' + 2*zeta*w*x' + w^2*x = 0 from x=0, v=v0, as a fraction of v0/w.
    static float PeakFactor(float zeta)
    {
        zeta = Clamp(zeta, 0.05f, 0.999f);
        const float wd = sqrtf(1.0f - zeta * zeta);
        return expf(-zeta * atan2f(wd, zeta) / wd);
    }
private:
    float Rand() // uniform in [-1, 1]
    {
        m_rng ^= m_rng << 13; m_rng ^= m_rng >> 17; m_rng ^= m_rng << 5;
        return (float)(m_rng & 0xFFFFFF) / (float)0x7FFFFF - 1.0f;
    }
    RecoilProfile m_profile{ 0, 0, 0, 0, 0, 0, 10.0f, 0.6f };
    bool m_haveProfile = false;
    float m_x[4]{}, m_v[4]{};
    float m_climb = 0;
    static constexpr float kClimbFrac = 0.35f;
    static constexpr float kClimbTau = 0.30f;
    uint32_t m_rng = 0x9E3779B9u;
};

// Shot haptics sized to the kick; the latched support hand gets a weaker echo.
inline void ShotHaptic(const GunProfile& p, float holdMul, float userScale, bool support,
                       float* amp, float* sec)
{
    float a = p.hapticAmp * (0.6f + 0.4f * Clamp(holdMul, 0, 1)) * userScale;
    float s = p.hapticSec;
    if (support) { a *= 0.4f; s *= 0.8f; }
    if (amp) *amp = Clamp(a, 0.0f, 1.0f);
    if (sec) *sec = Clamp(s, 0.0f, 0.1f);
}

// Stock bracing: the butt of the stock (stockBackCm behind the grip along the barrel) is within
// 14 cm of the cheek (head) or 12 cm of the estimated shoulder.
inline bool StockBraced(const GunProfile& p, V3 grip, V3 barrelFwd, V3 head, V3 shoulder)
{
    if (!p.stock || !(p.stockBackCm > 0.0f)) return false;
    const V3 butt = Sub(grip, Mul(Norm(barrelFwd), p.stockBackCm));
    return Len(Sub(butt, head)) <= 14.0f || Len(Sub(butt, shoulder)) <= 12.0f;
}

// Compose the presented gun orientation (gun frame -> world) from the pipeline stages.
inline Q Presented(Q weighted, const Droop& droop, const Recoil& recoil)
{
    return QNorm(QMul(QMul(weighted, droop.offset()), recoil.offset()));
}

} // namespace gun
} // namespace mevr
