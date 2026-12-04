#pragma once

// Physical interactions: pure logic, no game or OpenXR types.
//
// These replace button presses with things the player physically does:
//   * door barge  - sprint into a door the game would barge (or shove it with an open hand);
//   * beam balance - head tilt, a "tightrope pole" with both arms out, and/or leaning;
//   * landing roll - squat while falling and the game rolls you out of the landing;
//   * reach to use - reach an open hand towards a button or valve you are standing at.
//
// Everything that needs the game (move state, the game's own barge test, the beam's balance
// factor) is decided in physical_interactions.inl and arrives here as plain numbers, so every
// gate can be unit tested (tools/test-physical-interactions.cpp).
//
// Conventions: room axes are OpenXR (X right, Y up, -Z forward), metres, seconds. A positive
// balance value always means "towards the player's right".

#include <cmath>
#include <algorithm>
#include <cstring>

namespace mevr {
namespace phys {

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Signed dead-zone ramp: 0 inside |x| <= dead, rising linearly to +/-1 at |x| >= full.
inline float rampSigned(float x, float dead, float full)
{
    const float mag = std::fabs(x);
    if (!(mag > dead) || !(full > dead)) return 0.0f;
    const float t = clampf((mag - dead) / (full - dead), 0.0f, 1.0f);
    return x < 0.0f ? -t : t;
}

// ================================================================ beam balance

enum class BalanceInput { Head = 0, Arms = 1, Lean = 2, All = 3 };

inline const char* balanceInputName(BalanceInput m)
{
    switch (m) {
        case BalanceInput::Head: return "head";
        case BalanceInput::Arms: return "arms";
        case BalanceInput::Lean: return "lean";
        default:                 return "all";
    }
}

inline bool parseBalanceInput(const char* s, BalanceInput* out)
{
    if (!s || !out) return false;
    struct { const char* n; BalanceInput m; } table[] = {
        { "head", BalanceInput::Head }, { "arms", BalanceInput::Arms },
        { "lean", BalanceInput::Lean }, { "all",  BalanceInput::All  },
    };
    for (const auto& e : table) {
        size_t i = 0;
        for (; e.n[i] && s[i]; ++i) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if (c != e.n[i]) break;
        }
        if (!e.n[i] && !s[i]) { *out = e.m; return true; }
    }
    return false;
}

struct BalanceConfig {
    // Head roll, degrees. A resting head sits within a few degrees of level.
    float headDeadDeg = 4.0f;
    float headFullDeg = 18.0f;
    // Arm "tightrope pole": the roll of the line from the left hand to the right hand.
    float armsDeadDeg = 6.0f;
    float armsFullDeg = 25.0f;
    // The pole only exists with the arms held OUT. Hands resting at the sides are about
    // 0.35-0.5 m apart; arms spread to the sides are 1.0 m or more. Below this span the arm
    // term is exactly zero, which is what keeps hands at rest from drifting the player.
    float armsMinSpanM = 0.75f;
    // Lean: sideways head displacement from where it was when the beam began.
    float leanDeadM = 0.035f;
    float leanFullM = 0.15f;
    // The lean reference follows the head with this time constant, so standing slightly off
    // centre does not push forever. Long against the game's 0.8 s counter window.
    float leanRecentreSec = 4.0f;
};

struct Vec3f { float x = 0.0f, y = 0.0f, z = 0.0f; };

struct BalanceSample {
    float headRollDeg = 0.0f;          // + = head tilted towards the right shoulder
    bool  handsTracked = false;
    Vec3f relL, relR;                   // grip - head, room axes, metres
    bool  headPosValid = false;
    Vec3f headPos;                      // room axes, metres
    float rightX = 1.0f, rightZ = 0.0f; // the head's horizontal right axis (unit)
};

struct BalanceTerms {
    float head = 0.0f, arms = 0.0f, lean = 0.0f;  // each -1..1 before the gain
    float armsDeg = 0.0f;              // measured pole roll, + = right hand lower
    float spanM = 0.0f;                // measured lateral hand span
    float leanM = 0.0f;                // measured lateral head offset
    float out = 0.0f;                  // final, -1..1, + = right
};

// Arm pole roll in degrees (+ = the line tips down to the right), and the lateral span.
// Returns false when the hands are not held out wide enough to count as a pole.
inline bool armPoleRoll(const Vec3f& relL, const Vec3f& relR, float rightX, float rightZ,
                        float minSpan, float* outDeg, float* outSpan)
{
    const float dx = relR.x - relL.x, dy = relR.y - relL.y, dz = relR.z - relL.z;
    const float span = dx * rightX + dz * rightZ;   // signed: + when right hand is on the right
    if (outSpan) *outSpan = span;
    if (!(span >= minSpan)) { if (outDeg) *outDeg = 0.0f; return false; }
    // Right hand LOWER than the left (dy < 0) is a pole tipped to the right: positive.
    if (outDeg) *outDeg = std::atan2(-dy, span) * 57.2957795f;
    return true;
}

class BalanceMapper {
public:
    void reset() { m_haveRef = false; m_refLat = 0.0f; m_entryRightX = 1.0f; m_entryRightZ = 0.0f; }

    // dt in seconds (0 is allowed). Returns the strafe request, -1..1, + = right.
    float update(float dt, const BalanceSample& s, const BalanceConfig& c, BalanceInput mode,
                 float gain, BalanceTerms* terms = nullptr)
    {
        BalanceTerms t;
        const bool useHead = mode == BalanceInput::Head || mode == BalanceInput::All;
        const bool useArms = mode == BalanceInput::Arms || mode == BalanceInput::All;
        const bool useLean = mode == BalanceInput::Lean || mode == BalanceInput::All;

        if (useHead) t.head = rampSigned(s.headRollDeg, c.headDeadDeg, c.headFullDeg);

        if (s.handsTracked) {
            float deg = 0.0f, span = 0.0f;
            const bool pole = armPoleRoll(s.relL, s.relR, s.rightX, s.rightZ, c.armsMinSpanM,
                                          &deg, &span);
            t.armsDeg = deg;
            t.spanM = span;
            if (useArms && pole) t.arms = rampSigned(deg, c.armsDeadDeg, c.armsFullDeg);
        }

        if (s.headPosValid) {
            // The lateral axis is frozen at the first sample of the beam, so turning the head to
            // look around does not turn a forward/back sway into a sideways one.
            if (!m_haveRef) {
                m_entryRightX = s.rightX; m_entryRightZ = s.rightZ;
                m_refLat = s.headPos.x * m_entryRightX + s.headPos.z * m_entryRightZ;
                m_haveRef = true;
            }
            const float lat = s.headPos.x * m_entryRightX + s.headPos.z * m_entryRightZ;
            t.leanM = lat - m_refLat;
            if (useLean) t.lean = rampSigned(t.leanM, c.leanDeadM, c.leanFullM);
            if (dt > 0.0f && c.leanRecentreSec > 0.0f) {
                const float k = clampf(dt / c.leanRecentreSec, 0.0f, 1.0f);
                m_refLat += (lat - m_refLat) * k;
            }
        }

        const float g = clampf(gain, 0.25f, 4.0f);
        t.out = clampf((t.head + t.arms + t.lean) * g, -1.0f, 1.0f);
        if (terms) *terms = t;
        return t.out;
    }

private:
    bool  m_haveRef = false;
    float m_refLat = 0.0f;
    float m_entryRightX = 1.0f, m_entryRightZ = 0.0f;
};

// Haptic cue for the side the player is falling towards. The game's balance factor is
// negative when Faith is tipping to her left (the left fall-off animation plays below zero).
struct BalanceCueConfig {
    float startMag = 0.20f;   // |factor| below this is silent: steady walking is quiet
    float fullMag  = 0.80f;   // strongest cue at or above this
    float minAmp   = 0.15f;
    float maxAmp   = 0.70f;
};

struct BalanceCue { float amp[2] = { 0.0f, 0.0f }; };   // [0] left hand, [1] right hand

inline BalanceCue balanceCue(float balanceFactor, bool dangerMode, const BalanceCueConfig& c)
{
    BalanceCue cue;
    const float mag = std::fabs(balanceFactor);
    if (!(mag == mag)) return cue;                       // NaN
    float t = 0.0f;
    if (c.fullMag > c.startMag) t = clampf((mag - c.startMag) / (c.fullMag - c.startMag), 0.0f, 1.0f);
    if (dangerMode && t < 0.5f) t = 0.5f;                 // the game says this is the last moment
    if (t <= 0.0f) return cue;
    const float a = c.minAmp + (c.maxAmp - c.minAmp) * t;
    cue.amp[balanceFactor < 0.0f ? 0 : 1] = a;
    return cue;
}

// ================================================================ hand push (shove / reach)
//
// One hand moving forward, away from the head, with an open hand. Two uses with different
// thresholds: a SHOVE at a door (fast) and a REACH towards a button or valve (slower, further).
// A closed fist is the punch gesture and is not a push.

struct PushConfig {
    float minFwdSpeed = 1.2f;   // m/s along the head's horizontal forward, head-relative
    float minReachM   = 0.35f;  // hand at least this far in front of the head
    float retractM    = 0.20f;  // re-arm once the hand comes back closer than this
    float maxGrip     = 0.5f;   // grip at or above this is a fist, not a push
    int   samples     = 2;      // consecutive qualifying samples
};

inline PushConfig shoveConfig() { return PushConfig{}; }
inline PushConfig reachConfig()
{
    PushConfig c;
    c.minFwdSpeed = 0.6f;
    c.minReachM = 0.45f;
    c.retractM = 0.28f;
    c.samples = 3;
    return c;
}

struct HandSample {
    bool  tracked = false;
    float fwdM = 0.0f;       // dot(grip - head, head forward), metres
    float fwdSpeed = 0.0f;   // dot(head-relative velocity, head forward), m/s
    float grip = 0.0f;       // 0..1
};

class PushDetector {
public:
    void reset() { for (int h = 0; h < 2; ++h) { m_armed[h] = true; m_count[h] = 0; } }
    // Returns a bitmask: 1 = left fired this sample, 2 = right fired.
    int update(const HandSample hands[2], const PushConfig& c)
    {
        int fired = 0;
        for (int h = 0; h < 2; ++h) {
            const HandSample& s = hands[h];
            if (!s.tracked) { m_count[h] = 0; continue; }
            if (!m_armed[h]) {
                if (s.fwdM < c.retractM) m_armed[h] = true;
                m_count[h] = 0;
                continue;
            }
            const bool open = s.grip < c.maxGrip;
            const bool ok = open && s.fwdM >= c.minReachM && s.fwdSpeed >= c.minFwdSpeed;
            m_count[h] = ok ? m_count[h] + 1 : 0;
            if (m_count[h] >= c.samples) {
                fired |= (1 << h);
                m_armed[h] = false;
                m_count[h] = 0;
            }
        }
        return fired;
    }
    bool armed(int h) const { return m_armed[h]; }
private:
    bool m_armed[2] = { true, true };
    int  m_count[2] = { 0, 0 };
};

// ================================================================ door barge
//
// The game's own barge test (TdMove_Barge.CanDoMove, asked on the game thread) is the
// authority on WHETHER a barge is possible: it traces from the pawn along its facing over a
// speed-dependent distance and needs an interactable actor at the end. This decides WHEN to
// ask for it on the player's behalf, and holds the attack input for a short pulse.

namespace move {
constexpr int Walking = 1, Barge = 19, Balance = 29, Interact = 39, Melee = 17, AirBarge = 85;
constexpr int Falling = 2, Jump = 11, Landing = 20, SkillRoll = 91, Crouch = 15;
}

struct BargeConfig {
    float sprintSpeedUU = 250.0f;  // the game's own threshold between a kick and a shoulder barge
    float forwardDot    = 0.70f;   // velocity must point along the facing (the game uses 0.707)
    float pulseSec      = 0.10f;   // how long the attack input is held
    float cooldownSec   = 1.00f;   // after a request, whatever the outcome
    float freshSec      = 0.10f;   // a game answer older than this is ignored
    int   armedYesCount = 2;       // consecutive "yes" answers needed while holding a gun
    float shoveWindowSec = 0.25f;  // a shove counts for this long, waiting for a "yes"
};

struct BargeInputs {
    bool  enabled = true;
    bool  gameplay = true;        // not in a menu, not on a gamepad, hands tracked
    int   moveState = -1;
    float speed2D = 0.0f;         // UU/s
    float forwardDot = 0.0f;      // dot(facing, velocity direction)
    bool  gameYes = false;        // the game's barge test passed...
    float gameYesAge = 1e9f;      // ...this many seconds ago
    int   gameYesRun = 0;         // consecutive passing answers
    bool  holdingWeapon = false;
    bool  shove = false;          // a shove gesture fired this sample
};

// Should the game thread spend a trace on asking? Only when it could matter.
inline bool bargeWorthAsking(int moveState, float speed2D, float forwardDot, bool shoveRecent,
                             const BargeConfig& c)
{
    if (moveState != move::Walking) return false;
    if (shoveRecent) return true;
    return speed2D >= c.sprintSpeedUU * 0.8f && forwardDot >= c.forwardDot;
}

enum class BargeWhy { None = 0, Sprint = 1, Shove = 2 };

class BargeTrigger {
public:
    void reset() { m_pulseUntil = -1.0; m_cooldownUntil = -1.0; m_shoveUntil = -1.0; m_why = BargeWhy::None; m_count = 0; }

    // Returns true while the attack input should be held.
    bool update(double now, const BargeInputs& in, const BargeConfig& c)
    {
        if (in.shove) m_shoveUntil = now + c.shoveWindowSec;
        if (!in.enabled || !in.gameplay) { m_pulseUntil = -1.0; return false; }
        // Already pressing: stop the moment the game has taken it (a barge or a melee began),
        // so the button is not still held when the move ends and starts a second one.
        if (now < m_pulseUntil) {
            if (in.moveState != move::Walking) { m_pulseUntil = -1.0; return false; }
            return true;
        }
        if (now < m_cooldownUntil) return false;
        if (in.moveState != move::Walking) return false;
        const bool fresh = in.gameYes && in.gameYesAge <= c.freshSec;
        if (!fresh) return false;
        if (in.holdingWeapon && in.gameYesRun < c.armedYesCount) return false;
        const bool sprint = in.speed2D >= c.sprintSpeedUU && in.forwardDot >= c.forwardDot;
        const bool shove = now < m_shoveUntil;
        if (!sprint && !shove) return false;
        m_why = sprint ? BargeWhy::Sprint : BargeWhy::Shove;
        m_pulseUntil = now + c.pulseSec;
        m_cooldownUntil = now + c.cooldownSec;
        m_shoveUntil = -1.0;
        ++m_count;
        return true;
    }
    bool shoveRecent(double now) const { return now < m_shoveUntil; }
    BargeWhy lastWhy() const { return m_why; }
    long count() const { return m_count; }
private:
    double m_pulseUntil = -1.0, m_cooldownUntil = -1.0, m_shoveUntil = -1.0;
    BargeWhy m_why = BargeWhy::None;
    long m_count = 0;
};

// ================================================================ landing roll
//
// The game rolls out of a landing from a big enough drop if crouch was pressed within 0.2 s
// before touching down - a timing window a player cannot feel in a headset. Here a squat at
// any point during the fall ARMS the roll, and the glue keeps the game's roll request fresh
// until the pawn lands. The game still decides whether the drop was high enough.

struct LandingRollConfig {
    float dropM = 0.15f;         // head this far below the standing baseline...
    float standRatio = 0.5f;     // ...after having been above dropM * standRatio while airborne
    float maxArmedSec = 2.5f;    // a squat cannot carry over into an unrelated later landing
    float minAirborneSec = 0.08f;
};

class LandingRoll {
public:
    void reset() { m_airSince = -1.0; m_sawStanding = false; m_armedAt = -1.0; m_armed = false; m_landedArmed = false; }

    // airborne: the pawn is in falling physics. headDropM: baseline - head height (+ = lower).
    // Returns true while the roll should be kept armed.
    bool update(double now, bool enabled, bool airborne, float headDropM, const LandingRollConfig& c)
    {
        m_landedArmed = false;
        if (!enabled) { reset(); return false; }
        if (!airborne) {
            if (m_armed) m_landedArmed = true;
            m_airSince = -1.0; m_sawStanding = false; m_armed = false; m_armedAt = -1.0;
            return false;
        }
        if (m_airSince < 0.0) m_airSince = now;
        if (headDropM < c.dropM * c.standRatio) m_sawStanding = true;
        if (!m_armed && m_sawStanding && headDropM >= c.dropM &&
            now - m_airSince >= c.minAirborneSec) {
            m_armed = true;
            m_armedAt = now;
            ++m_count;
        }
        if (m_armed && now - m_armedAt > c.maxArmedSec) m_armed = false;
        return m_armed;
    }
    bool armed() const { return m_armed; }
    bool landedArmed() const { return m_landedArmed; }   // true for the one sample of touchdown
    long count() const { return m_count; }
private:
    double m_airSince = -1.0, m_armedAt = -1.0;
    bool m_sawStanding = false, m_armed = false, m_landedArmed = false;
    long m_count = 0;
};

// ================================================================ reach to use
//
// Use (A) is pressed for a short pulse when the player reaches an open hand forward while
// standing or walking slowly. The game then decides whether anything is in reach: Use with
// nothing usable in front of the player does nothing at all, so the gate here is about intent
// (a deliberate, slow, open-handed reach), not about what is nearby. Running past a valve must
// not grab it, and a reach while swinging the arms to run is not a reach.

struct ReachUseConfig {
    float maxSpeedUU = 150.0f;   // pawn ground speed
    float pulseSec = 0.12f;
    float cooldownSec = 1.2f;
};

struct ReachUseInputs {
    bool  enabled = true;
    bool  gameplay = true;
    int   moveState = -1;
    float speed2D = 0.0f;
    bool  armSwinging = false;
    bool  reach = false;          // the reach gesture fired this sample
};

class ReachUse {
public:
    void reset() { m_pulseUntil = -1.0; m_cooldownUntil = -1.0; }
    // Always a short tap, never a hold. The game binds Use as "UsePress | OnRelease UseRelease"
    // and only UseRelease calls Use(), so holding A delays the press until the hand comes back -
    // by then a punch or a step has moved the pawn out of Walking(1) and TdMove_Interact refuses.
    // Valves need no held input either: one Use starts TdMove_Interact, which loops the revs.
    bool update(double now, const ReachUseInputs& in, const ReachUseConfig& c)
    {
        if (!in.enabled || !in.gameplay) { m_pulseUntil = -1.0; return false; }
        if (now < m_pulseUntil) return true;
        if (!in.reach || now < m_cooldownUntil) return false;
        if (in.moveState != move::Walking || in.armSwinging) return false;
        if (in.speed2D > c.maxSpeedUU) return false;
        m_pulseUntil = now + c.pulseSec;
        m_cooldownUntil = now + c.cooldownSec;
        ++m_count;
        return true;
    }
    long count() const { return m_count; }
private:
    double m_pulseUntil = -1.0, m_cooldownUntil = -1.0;
    long m_count = 0;
};

// ================================================================ hands on buttons and valves
//
// Every button and valve in Mirror's Edge is a TdTrigger (TriggerType 0 button, 1 valve, 2 high
// button) with a SeqEvent_TdUsed. Use starts TdMove_Interact, which walks the pawn to a stand
// point in front of the trigger and plays an authored animation. Here the player's own hand does
// that instead:
//   * a BUTTON fires when a hand pushes into the button. The trigger's Location IS the button:
//     on the subway elevator it sits at the button box's height, 16 UU off the box's pivot, and
//     the trigger cylinders are scaled to a few UU. The press goes through the game (Use), so it
//     keeps every check the game makes (enabled, facing, nothing in the way); the canned walk-up
//     and press animation are then cut short with the game's own completion outputs.
//   * a VALVE is grabbed (grip closed on the wheel) and turned. The game's valve state machine
//     still counts the revolutions and fires the level's outputs, but its animation clock follows
//     the player's hand: each animation segment turns the wheel exactly 90 degrees, so the
//     segment's time is set from how far the hand has turned (the tables below), and the wheel
//     and Faith's animation move only as far, and as fast, as the player turns.
//
// World units here: Unreal units (1 UU = 1 cm), UE axes (X forward, Y right, Z up).

// Measured by tools/sim/interact_targets.py from Faith's own interact animations, in the pawn
// frame at the stand point (+X towards the trigger, +Y right, +Z up from the floor). The game's
// press reaches the button with the index fingertip here; the valve is a circle fitted to both
// palms through 'interactvalveloop' (0.2-0.4 UU rms). They are only used to log how far a
// trigger sits from where the game's own animation would put the hand - the zones themselves
// are centred on the trigger, which IS the button / wheel centre (subway elevator: the button
// box's height; boat-deck valve: 1 UU from the fitted wheel centre).
constexpr float kPhysButtonFwd = 43.6f;
constexpr float kPhysButtonRight = 1.3f;
constexpr float kPhysButtonUp = 134.1f;
constexpr float kPhysButtonHighFwd = 43.6f;
constexpr float kPhysButtonHighRight = 3.5f;
constexpr float kPhysButtonHighUp = 141.8f;
constexpr float kPhysValveFwd = 38.9f;
constexpr float kPhysValveRight = 0.6f;
constexpr float kPhysValveUp = 127.6f;
constexpr float kPhysValveRadius = 23.5f;

struct HV3 { float x = 0.0f, y = 0.0f, z = 0.0f; };
inline HV3 hsub(HV3 a, HV3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline float hdot(HV3 a, HV3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// A trigger's frame. `out` is the trigger's Y axis, flattened: from the button or wheel towards
// where the player stands (TdMove_Interact.NormalFromTrigger2D). `right` is the player's right
// while facing it, `up` is world up.
struct TriggerFrame { HV3 centre, out, right, up; };

inline TriggerFrame triggerFrame(HV3 location, int yawUnreal)
{
    const float yaw = (float)yawUnreal * (6.2831853f / 65536.0f);
    TriggerFrame f;
    f.centre = location;
    f.out = { -std::sin(yaw), std::cos(yaw), 0.0f };       // the rotator's Y axis
    // Facing -out, right is (-f.y, f.x) of the facing direction (UE's Y-right convention).
    f.right = { f.out.y, -f.out.x, 0.0f };
    f.up = { 0.0f, 0.0f, 1.0f };
    return f;
}

// ---- buttons ----
struct ButtonZone {
    float front = 5.0f;      // UU in front of the trigger point that already counts as touching
    float behind = 9.0f;     // how far into the panel a push still counts
    float half = 9.0f;       // half-width and half-height of the button face
    float rearm = 6.0f;      // the hand re-arms only once it is this much further out
};

inline bool inButtonZone(HV3 p, const TriggerFrame& f, const ButtonZone& z, float grow = 0.0f)
{
    const HV3 d = hsub(p, f.centre);
    const float a = hdot(d, f.out), l = hdot(d, f.right), v = hdot(d, f.up);
    return a <= z.front + grow && a >= -(z.behind + grow) && std::fabs(l) <= z.half + grow &&
           std::fabs(v) <= z.half + grow;
}

// One press per push: a hand fires when it enters a button zone, and only after it has been
// clear of every zone (grown by `rearm`) since its last press - so a hand resting on a button,
// or pressed against it while the player walks, does not repeat.
class ButtonPresser {
public:
    void reset() { m_armed[0] = m_armed[1] = false; m_cooldownUntil = -1.0; }
    // inside: a probe point of this hand is in a zone; near: within a zone grown by rearm.
    bool update(int hand, double now, bool tracked, bool inside, bool nearAny)
    {
        if (hand < 0 || hand > 1) return false;
        if (!tracked) { m_armed[hand] = false; return false; }
        if (!nearAny) { m_armed[hand] = true; return false; }
        if (!inside || !m_armed[hand]) return false;
        m_armed[hand] = false;                 // this entry is used up, pressed or not
        if (now < m_cooldownUntil) return false;   // the other hand just pressed: one slap, one press
        m_cooldownUntil = now + 0.5;
        ++m_count;
        return true;
    }
    long count() const { return m_count; }
private:
    bool m_armed[2] = { false, false };
    double m_cooldownUntil = -1.0;
    long m_count = 0;
};

// ---- valves ----
// Where a hand is on the wheel: `angleDeg` is measured in the wheel plane from straight up
// towards the player's right, so it INCREASES clockwise as the player sees the wheel.
struct WheelHand { bool valid = false; float angleDeg = 0.0f, radial = 0.0f, axial = 0.0f; };

inline WheelHand wheelHand(HV3 p, const TriggerFrame& f)
{
    WheelHand w;
    const HV3 d = hsub(p, f.centre);
    w.axial = hdot(d, f.out);
    const float x = hdot(d, f.right), y = hdot(d, f.up);
    w.radial = std::sqrt(x * x + y * y);
    w.valid = std::isfinite(w.radial) && std::isfinite(w.axial);
    w.angleDeg = w.valid ? std::atan2(x, y) * 57.29578f : 0.0f;
    return w;
}

struct ValveGrabZone {
    float maxAxial = 14.0f;                     // in front of / behind the wheel plane
    float maxRadial = kPhysValveRadius + 12.0f; // the rim plus a hand's width
};

inline bool onWheel(const WheelHand& w, const ValveGrabZone& z)
{
    return w.valid && std::fabs(w.axial) <= z.maxAxial && w.radial <= z.maxRadial;
}

inline float wrapDeg(float d)
{
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}

// The turn this tick, clockwise-positive as the player sees the wheel, from the hands holding it.
// A hand too close to the hub has no usable angle, so it does not count; two hands average.
class WheelTurn {
public:
    void reset() { m_have[0] = m_have[1] = false; }
    float update(const bool holding[2], const WheelHand hands[2], bool bodyMoved)
    {
        float sum = 0.0f;
        int n = 0;
        for (int h = 0; h < 2; ++h) {
            const bool ok = holding[h] && hands[h].valid && hands[h].radial >= kMinRadial;
            if (ok && m_have[h] && !bodyMoved) {
                const float d = wrapDeg(hands[h].angleDeg - m_last[h]);
                if (std::fabs(d) <= kMaxStepDeg) { sum += d; ++n; }   // a tracking jump is not a turn
            }
            m_have[h] = ok;
            if (ok) m_last[h] = hands[h].angleDeg;
        }
        return n ? sum / (float)n : 0.0f;
    }
    static constexpr float kMinRadial = 6.0f;
    static constexpr float kMaxStepDeg = 45.0f;
private:
    bool m_have[2] = { false, false };
    float m_last[2] = { 0.0f, 0.0f };
};

// The valve's own animation, per segment: the wheel's turn in degrees at each key (30 keys/s),
// read from AS_Valve by tools/sim/interact_targets.py (which fails if these drift). The reach in
// 'interactvalvestart' and the regrip at the start of 'interactvalveloop' are flattened to 0:
// the wheel does not move there, so the player does not have to turn through them.
enum class ValveSeg { None = 0, Start, Loop, End };

constexpr int kValveStartKeys = 81, kValveLoopKeys = 40, kValveEndKeys = 51;
constexpr float kValveStartTable[kValveStartKeys] = {
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 0.4f, 1.4f, 2.7f, 4.3f, 6.2f, 8.4f, 10.8f, 13.5f, 16.5f, 19.7f, 23.1f, 27.0f, 31.5f,
    36.5f, 41.8f, 47.3f, 52.7f, 58.0f, 62.9f, 67.3f, 71.0f, 74.3f, 77.3f, 80.0f, 82.5f, 84.7f, 86.5f,
    88.0f, 89.1f, 89.8f, 90.0f };
constexpr float kValveLoopTable[kValveLoopKeys] = {
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.7f, 2.5f, 5.5f, 9.4f, 14.1f, 19.4f, 25.4f, 31.7f, 38.3f, 45.0f,
    51.7f, 58.3f, 64.6f, 70.6f, 75.9f, 80.6f, 84.5f, 87.4f, 90.0f };
constexpr float kValveEndTable[kValveEndKeys] = {
    0.0f, 0.7f, 2.5f, 5.4f, 9.0f, 13.2f, 18.3f, 24.5f, 31.2f, 37.8f, 43.8f, 50.3f, 54.1f, 57.3f,
    60.4f, 63.5f, 66.5f, 69.4f, 72.0f, 74.5f, 76.9f, 78.5f, 79.8f, 81.9f, 84.0f, 85.8f, 87.0f,
    88.1f, 89.1f, 89.7f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f,
    90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f, 90.0f };

inline ValveSeg valveSegFromName(const char* name)
{
    if (!name) return ValveSeg::None;
    if (!std::strcmp(name, "interactvalvestart")) return ValveSeg::Start;
    if (!std::strcmp(name, "interactvalveloop")) return ValveSeg::Loop;
    if (!std::strcmp(name, "interactvalveend")) return ValveSeg::End;
    return ValveSeg::None;
}

inline const float* valveTable(ValveSeg s, int* keys)
{
    switch (s) {
    case ValveSeg::Start: *keys = kValveStartKeys; return kValveStartTable;
    case ValveSeg::Loop:  *keys = kValveLoopKeys;  return kValveLoopTable;
    case ValveSeg::End:   *keys = kValveEndKeys;   return kValveEndTable;
    default:              *keys = 0;               return nullptr;
    }
}

// The segment time at which the wheel has turned `deg` (0..90). Keys are spread evenly over the
// sequence length, as UE3 samples them. The earliest such time: a flat stretch is skipped.
inline float valveTimeForDeg(ValveSeg s, float deg, float length)
{
    int keys = 0;
    const float* t = valveTable(s, &keys);
    if (!t || keys < 2 || !(length > 0.0f)) return 0.0f;
    const float dt = length / (float)keys;
    deg = clampf(deg, 0.0f, 90.0f);
    // The last key still at 0 starts the turning window: below it the wheel has not moved.
    int k0 = 0;
    while (k0 + 1 < keys && t[k0 + 1] <= 0.0f) ++k0;
    if (deg <= 0.0f) return (float)k0 * dt;
    for (int k = k0 + 1; k < keys; ++k) {
        if (t[k] >= deg) {
            const float span = t[k] - t[k - 1];
            const float u = span > 1e-4f ? (deg - t[k - 1]) / span : 1.0f;
            return ((float)(k - 1) + u) * dt;
        }
    }
    return (float)(keys - 1) * dt;
}

inline float valveDegAtTime(ValveSeg s, float time, float length)
{
    int keys = 0;
    const float* t = valveTable(s, &keys);
    if (!t || keys < 2 || !(length > 0.0f)) return 0.0f;
    const float f = clampf(time / (length / (float)keys), 0.0f, (float)(keys - 1));
    const int k = (int)f;
    if (k >= keys - 1) return t[keys - 1];
    return t[k] + (t[k + 1] - t[k]) * (f - (float)k);
}

// Where the segment's clock should be for `progress` degrees turned in it. The closing loop plays
// backwards (the game starts it at the end, rate -1), so its wheel angle runs 90 -> 0.
inline float valveTargetTime(ValveSeg s, bool reversePlayback, float progress, float length)
{
    progress = clampf(progress, 0.0f, 90.0f);
    return reversePlayback ? valveTimeForDeg(s, 90.0f - progress, length)
                           : valveTimeForDeg(s, progress, length);
}

// Rate that brings a sequence clock to `target`, only ever in the direction it plays (`dir` +1
// forwards, -1 backwards): it never runs a turn back, and it stops when it gets there.
inline float servoRate(float current, float target, float dir, float tau = 0.04f, float maxRate = 6.0f)
{
    const float ahead = (target - current) * (dir < 0.0f ? -1.0f : 1.0f);
    if (!(ahead > 0.0f)) return 0.0f;
    const float r = (std::min)(maxRate, ahead / tau);
    return dir < 0.0f ? -r : r;
}

// How far the player has turned the wheel in the current segment. The game's direction decides
// which way counts: opening turns clockwise (as the player sees it), closing anticlockwise -
// measured from Faith's own hands in AS_C1P_Unarmed, which ride the rim with the wheel.
class ValveProgress {
public:
    void reset() { m_p = 0.0f; m_carry = 0.0f; m_wrongWay = 0.0f; }
    // A new segment started: whatever was turned past the last one carries into it.
    void nextSegment() { m_p = m_carry; m_carry = 0.0f; m_wrongWay = 0.0f; }
    // dClockwise: this tick's turn. Returns the progress, 0..90+.
    float add(float dClockwise, bool closing)
    {
        const float d = closing ? -dClockwise : dClockwise;
        m_p = (std::max)(0.0f, m_p + d);       // turning back undoes progress, never past the start
        if (m_p <= 0.0f && d < 0.0f) m_wrongWay += -d; else if (d > 0.0f) m_wrongWay = 0.0f;
        return m_p;
    }
    // The segment completes at 90 degrees; the excess (bounded) carries into the next one.
    bool complete()
    {
        if (m_p < 90.0f) return false;
        m_carry = (std::min)(m_p - 90.0f, 45.0f);
        return true;
    }
    float progress() const { return m_p; }
    float wrongWay() const { return m_wrongWay; }   // degrees turned the wrong way at the start
private:
    float m_p = 0.0f, m_carry = 0.0f, m_wrongWay = 0.0f;
};

} // namespace phys
} // namespace mevr
