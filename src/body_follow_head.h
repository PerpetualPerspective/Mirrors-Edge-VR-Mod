#pragma once
// BodyFollowHead: keep Faith's full first-person body under the VR head (BodyVisibility = full).
//
// Why (2026-12-10, user: "the body seems ahead of the head"): the body-anchored view puts the eye
// at the capsule centre plus the player's real head offset, while the game animates the body
// around its own CameraJoint, which sits ~8 UU ahead of the capsule standing and further in the
// run lean or when looking down. Seen from the VR eye the torso is always in front of the head.
//
// The fix is applied to the composed pose (component-space SpaceBases), after the game and the
// hand IK have run:
//   - the upper body (SpineX branch: chest, neck, head, shoulders) moves by `upper`, the
//     horizontal gap from the authored CameraJoint to the VR eye, so the animated camera bone -
//     the point the animator built the body around - sits under the player's eye;
//   - the hips and legs (Hips branch) move by `legs`, a fraction of it, so a lean bends Faith at
//     the waist instead of sliding her feet;
//   - an arm whose hand the VR owns keeps the hand exactly where the IK put it and re-solves
//     the elbow from the moved shoulder (two-bone, keeping the composed bend direction). Past
//     full reach the arm slides at the shoulder, the same thing ShoulderDetach already does;
//   - an arm the game owns (ledge hang, vault) simply moves with the body;
//   - Root, EyeJoint and CameraJoint are left alone: the game reads CameraJoint for its camera.
//
// Pure maths on BoneMatrix arrays so it is unit-tested without the game
// (tools/test-body-follow-head.ps1).
#include "body_visibility.h"
#include <initializer_list>
#include <cmath>

namespace mevr {
namespace bodyfollow {

struct V3 { float x, y, z; };
inline V3 v3(float x, float y, float z) { return { x, y, z }; }
inline V3 add(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 mul(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline float len(V3 a) { return std::sqrt(dot(a, a)); }
inline bool finite(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

inline V3 origin(const BoneMatrix& b) { return { b.m[3][0], b.m[3][1], b.m[3][2] }; }
inline void setOrigin(BoneMatrix& b, V3 p) { b.m[3][0] = p.x; b.m[3][1] = p.y; b.m[3][2] = p.z; }
inline void translate(BoneMatrix& b, V3 d) { b.m[3][0] += d.x; b.m[3][1] += d.y; b.m[3][2] += d.z; }

// 3x3 rotation, column convention: v' = R v.
struct Rot { float r[3][3]; };
inline Rot identityRot() { return { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } }; }
inline V3 apply(const Rot& R, V3 v)
{
    return { R.r[0][0] * v.x + R.r[0][1] * v.y + R.r[0][2] * v.z,
             R.r[1][0] * v.x + R.r[1][1] * v.y + R.r[1][2] * v.z,
             R.r[2][0] * v.x + R.r[2][1] * v.y + R.r[2][2] * v.z };
}

// Smallest rotation taking unit vector u onto unit vector v (Rodrigues).
inline Rot rotationBetween(V3 u, V3 v)
{
    const float c = dot(u, v);
    V3 axis = cross(u, v);
    float s = len(axis);
    if (s < 1e-6f) {
        if (c > 0.0f) return identityRot();
        // Opposite: half turn about any axis perpendicular to u.
        axis = std::fabs(u.x) < 0.9f ? cross(u, v3(1, 0, 0)) : cross(u, v3(0, 1, 0));
        s = len(axis);
        axis = mul(axis, 1.0f / s);
        Rot R{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                const float ai = i == 0 ? axis.x : i == 1 ? axis.y : axis.z;
                const float aj = j == 0 ? axis.x : j == 1 ? axis.y : axis.z;
                R.r[i][j] = 2.0f * ai * aj - (i == j ? 1.0f : 0.0f);
            }
        return R;
    }
    axis = mul(axis, 1.0f / s);
    const float t = 1.0f - c;
    const float x = axis.x, y = axis.y, z = axis.z;
    Rot R{};
    R.r[0][0] = c + x * x * t;     R.r[0][1] = x * y * t - z * s; R.r[0][2] = x * z * t + y * s;
    R.r[1][0] = y * x * t + z * s; R.r[1][1] = c + y * y * t;     R.r[1][2] = y * z * t - x * s;
    R.r[2][0] = z * x * t - y * s; R.r[2][1] = z * y * t + x * s; R.r[2][2] = c + z * z * t;
    return R;
}

// Rigid move of one bone: rotate its axes by R about `pivot`, then carry the pivot to `newPivot`.
// Axis rows keep their length, so any bone scale survives.
inline void rigidMove(BoneMatrix& b, const Rot& R, V3 pivot, V3 newPivot)
{
    for (int r = 0; r < 3; ++r) {
        const V3 a = apply(R, v3(b.m[r][0], b.m[r][1], b.m[r][2]));
        b.m[r][0] = a.x; b.m[r][1] = a.y; b.m[r][2] = a.z;
    }
    setOrigin(b, add(newPivot, apply(R, sub(origin(b), pivot))));
}

// middle1: the middle finger's first knuckle bone (LeftHandMiddle1 22 / RightHandMiddle1 51),
// whose offset from the wrist is the hand's own long axis whatever the mirrored bone axes say.
struct ArmBones { int arm, foreArm, hand, handLast, wristRoll, foreArmRoll, extra, shoulder, middle1; };
inline ArmBones leftArm()  { return { skel::LeftArm, skel::LeftForeArm, skel::LeftHand, skel::LeftHandLast, 40, skel::LeftForeArmRoll, -1, skel::LeftShoulder, 22 }; }
// 70 LeftHand_GameIK is parented to RightHand, so it travels with the right hand block.
inline ArmBones rightArm() { return { skel::RightArm, skel::RightForeArm, skel::RightHand, skel::RightHandLast, 69, skel::RightForeArmRoll, 70, skel::RightShoulder, 51 }; }
constexpr int SpineX = 14;
constexpr int Neck   = 42;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

inline bool unit(V3* v) { const float l = len(*v); if (!(l > 1e-5f) || !finite(*v)) return false; *v = mul(*v, 1.0f / l); return true; }
inline Rot rotAroundAxis(V3 axis, float angle)
{
    if (!unit(&axis) || !std::isfinite(angle) || std::fabs(angle) < 1e-6f) return identityRot();
    const float c = std::cos(angle), s = std::sin(angle), t = 1.0f - c;
    const float x = axis.x, y = axis.y, z = axis.z;
    Rot R{};
    R.r[0][0] = c + x * x * t;     R.r[0][1] = x * y * t - z * s; R.r[0][2] = x * z * t + y * s;
    R.r[1][0] = y * x * t + z * s; R.r[1][1] = c + y * y * t;     R.r[1][2] = y * z * t - x * s;
    R.r[2][0] = z * x * t - y * s; R.r[2][1] = z * y * t + x * s; R.r[2][2] = c + z * z * t;
    return R;
}
inline V3 perpTo(V3 v, V3 n) { return sub(v, mul(n, dot(v, n))); }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
inline float wrapPi(float a)
{
    if (!std::isfinite(a)) return 0.0f;
    a = std::fmod(a + kPi, 2.0f * kPi);
    if (a < 0.0f) a += 2.0f * kPi;
    return a - kPi;
}
inline float expLerpAlpha(float rate, float dt)
{
    if (!(rate > 0.0f) || !(dt > 0.0f)) return 0.0f;
    return 1.0f - std::exp(-rate * dt);
}

// ---- natural elbow (2026-12-10, "realistic hand positioning") ----
//
// TdSkelControlLimb ignores JointTargetLocation (measured earlier: a written world pole changed
// nothing), so the game's solver picks the bend and the elbow can only be chosen here, in the
// post-composition re-solve. Two cues, blended:
//   - the hand: a real wrist bends little, so the forearm wants to lie along the hand's own long
//     axis. The elbow that does that sits at H - handAxis * forearm; its direction off the
//     shoulder-to-hand line is the pole. Rolling or angling the controller moves the elbow.
//   - rest: elbows hang down and a little out from the chest. This keeps a sharply bent wrist
//     from swinging the elbow up over the arm.
// `down` is world down in component space. handWeight 0..1 is the hand cue's share.
// `torsoRot` (optional): component-space rotation about Neck applied to the upper body.
inline bool naturalPole(const BoneMatrix* b, const ArmBones& a, V3 shift, V3 down, float handWeight, V3* out,
                        const Rot* torsoRot = nullptr)
{
    const V3 pivot = origin(b[Neck]);
    const V3 A0 = origin(b[a.arm]);
    const V3 A1 = torsoRot ? add(add(pivot, shift), apply(*torsoRot, sub(A0, pivot))) : add(A0, shift);
    const V3 E = origin(b[a.foreArm]), H = origin(b[a.hand]);
    const float L2 = len(sub(H, E));
    V3 dn = sub(H, A1);
    if (!unit(&dn) || !(L2 > 1.0f) || !unit(&down)) return false;

    V3 rest{ 0, 0, 0 };
    {
        V3 shDelta = sub(origin(b[a.shoulder]), origin(b[SpineX]));
        if (torsoRot) shDelta = apply(*torsoRot, shDelta);
        V3 outward = perpTo(shDelta, down);
        const bool haveOut = unit(&outward);
        rest = perpTo(add(down, haveOut ? mul(outward, 0.6f) : v3(0, 0, 0)), dn);
    }
    const bool haveRest = unit(&rest);

    V3 fromHand{ 0, 0, 0 };
    V3 handAxis = sub(origin(b[a.middle1]), H);
    bool haveHand = unit(&handAxis);
    if (haveHand) {
        fromHand = perpTo(sub(sub(H, mul(handAxis, L2)), A1), dn);
        haveHand = unit(&fromHand);
        // A hand cue pointing up past the horizontal is a wrist cocked back, not an elbow
        // raised; let the rest cue have it.
        if (haveHand && haveRest && dot(fromHand, rest) < -0.2f) haveHand = false;
    }
    if (!haveHand && !haveRest) return false;
    V3 pole = !haveHand ? rest : !haveRest ? fromHand
            : add(mul(fromHand, handWeight), mul(rest, 1.0f - handWeight));
    if (!unit(&pole)) pole = haveRest ? rest : fromHand;
    *out = pole;
    return true;
}

enum class ArmResult : int { Moved = 0, Solved = 1, Slid = 2, Failed = 3 };

// Re-solve one arm for a hand held in place. `shift` is what its shoulder moved by. On Failed
// nothing in the arm has been written.
// `poleHint` (optional): the side the elbow should bend toward; null keeps the composed bend.
inline ArmResult resolveArm(BoneMatrix* b, const ArmBones& a, V3 shift, const V3* poleHint = nullptr)
{
    const V3 A = origin(b[a.arm]), E = origin(b[a.foreArm]), H = origin(b[a.hand]);
    const float L1 = len(sub(E, A)), L2 = len(sub(H, E));
    if (!finite(A) || !finite(E) || !finite(H) || !(L1 > 1.0f) || !(L2 > 1.0f)) return ArmResult::Failed;

    const V3 A1 = add(A, shift);
    const V3 d = sub(H, A1);
    const float D = len(d);
    if (!(D > 1e-3f)) return ArmResult::Failed;
    const V3 dn = mul(d, 1.0f / D);

    // Bend direction: where the composed elbow sat off the composed shoulder-to-hand line.
    V3 pole{ 0, 0, 0 };
    {
        const V3 ah = sub(H, A);
        const float ahl = len(ah);
        if (ahl > 1e-3f) {
            const V3 ahn = mul(ah, 1.0f / ahl);
            const V3 ae = sub(E, A);
            pole = sub(ae, mul(ahn, dot(ae, ahn)));
        }
        // Re-project onto the new line; a straight composed arm falls back to the upper arm's
        // own second axis, which is stable for that bone.
        pole = sub(pole, mul(dn, dot(pole, dn)));
        if (poleHint) {
            V3 hint = perpTo(*poleHint, dn);
            if (len(hint) > 0.05f && unit(&hint)) pole = hint;
        }
        if (len(pole) < 0.25f) {
            const V3 y = v3(b[a.arm].m[1][0], b[a.arm].m[1][1], b[a.arm].m[1][2]);
            pole = sub(y, mul(dn, dot(y, dn)));
        }
        const float pl = len(pole);
        if (!(pl > 1e-4f)) return ArmResult::Failed;
        pole = mul(pole, 1.0f / pl);
    }

    V3 A2 = A1, E2{};
    ArmResult result = ArmResult::Solved;
    const float reach = L1 + L2;
    if (D >= reach * 0.9995f) {
        // Out of reach: lay the arm straight and slide it along the line to the held hand.
        A2 = sub(H, mul(dn, reach * 0.9995f));
        E2 = add(A2, mul(dn, L1));
        result = D > reach ? ArmResult::Slid : ArmResult::Solved;
    } else {
        const float minReach = std::fabs(L1 - L2) + 0.01f;
        const float Dc = D < minReach ? minReach : D;
        const float along = (L1 * L1 - L2 * L2 + Dc * Dc) / (2.0f * Dc);
        const float h2 = L1 * L1 - along * along;
        const float h = h2 > 0.0f ? std::sqrt(h2) : 0.0f;
        E2 = add(add(A1, mul(dn, along)), mul(pole, h));
    }
    if (!finite(A2) || !finite(E2)) return ArmResult::Failed;

    const Rot R1 = rotationBetween(mul(sub(E, A), 1.0f / L1), mul(sub(E2, A2), 1.0f / len(sub(E2, A2))));
    const float l2n = len(sub(H, E2));
    if (!(l2n > 1e-4f)) return ArmResult::Failed;
    const Rot R2 = rotationBetween(mul(sub(H, E), 1.0f / L2), mul(sub(H, E2), 1.0f / l2n));

    rigidMove(b[a.arm], R1, A, A2);
    rigidMove(b[a.foreArm], R2, E, E2);
    rigidMove(b[a.wristRoll], R2, E, E2);
    rigidMove(b[a.foreArmRoll], R2, E, E2);
    return result;
}

struct Stats {
    int moved = 0;                              // bones written
    ArmResult arm[2] = { ArmResult::Moved, ArmResult::Moved };
};

// upper: shift for the SpineX branch; legs: shift for the Hips branch; keepHand[h]: the VR owns
// hand h (0 left, 1 right) and it must not move. Returns false, with nothing written, on a bad
// pose or input.
// poleHint (optional, 2 entries): elbow bend side per kept hand (naturalPole); null keeps the
// bend the game composed.
// torsoRot (optional): component-space rotation about Neck applied to both trunk and hips/legs so
// the body can hold an independent torso facing while the head turns freely.
inline bool apply(BoneMatrix* bones, int count, const float upper[3], const float legs[3],
                  const bool keepHand[2], Stats* stats = nullptr, const V3* poleHint = nullptr,
                  const Rot* torsoRot = nullptr)
{
    if (!bones || count != skel::BoneCount || !upper || !legs || !keepHand) return false;
    const V3 up = v3(upper[0], upper[1], upper[2]);
    const V3 lg = v3(legs[0], legs[1], legs[2]);
    if (!finite(up) || !finite(lg)) return false;
    if (torsoRot) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                if (!std::isfinite(torsoRot->r[r][c])) return false;
    }

    BoneMatrix work[skel::BoneCount];
    for (int i = 0; i < count; ++i) work[i] = bones[i];
    Stats st;

    const V3 pivot = origin(work[Neck]);
    if (torsoRot && !finite(pivot)) return false;
    const V3 newPivotU = add(pivot, up);
    const V3 newPivotL = add(pivot, lg);

    // Hips and legs (1, 4..13): follow `legs` (horizontally under the body, feet stay on the floor).
    for (int i : { skel::Hips, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 }) {
        if (torsoRot) rigidMove(work[i], *torsoRot, pivot, newPivotL);
        else translate(work[i], lg);
        ++st.moved;
    }
    // Torso & SpineX trunk: Spine, Spine1, SpineX, SpineXLeft, LeftShoulder, Neck, Head, SpineXRight, RightShoulder.
    for (int i : { 2, 3, 14, 15, skel::LeftShoulder, Neck, 43, 44, skel::RightShoulder }) {
        if (torsoRot) rigidMove(work[i], *torsoRot, pivot, newPivotU);
        else translate(work[i], up);
        ++st.moved;
    }

    const ArmBones arms[2] = { leftArm(), rightArm() };
    for (int h = 0; h < 2; ++h) {
        const ArmBones& a = arms[h];
        ArmResult r = ArmResult::Moved;
        if (keepHand[h]) {
            V3 armShift = up;
            if (torsoRot) {
                const V3 A = origin(work[a.arm]);
                const V3 A1 = add(newPivotU, apply(*torsoRot, sub(A, pivot)));
                armShift = sub(A1, A);
            }
            r = resolveArm(work, a, armShift, poleHint ? &poleHint[h] : nullptr);
            if (r == ArmResult::Failed) return false;
            st.moved += 4;
        } else {
            for (int i : { a.arm, a.foreArm, a.wristRoll, a.foreArmRoll }) {
                if (torsoRot) rigidMove(work[i], *torsoRot, pivot, newPivotU);
                else translate(work[i], up);
                ++st.moved;
            }
            for (int i = a.hand; i <= a.handLast; ++i) {
                if (torsoRot) rigidMove(work[i], *torsoRot, pivot, newPivotU);
                else translate(work[i], up);
                ++st.moved;
            }
            if (a.extra >= 0) {
                if (torsoRot) rigidMove(work[a.extra], *torsoRot, pivot, newPivotU);
                else translate(work[a.extra], up);
                ++st.moved;
            }
        }
        st.arm[h] = r;
    }

    for (int i = 0; i < count; ++i)
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                if (!std::isfinite(work[i].m[r][c])) return false;
    for (int i = 0; i < count; ++i) bones[i] = work[i];
    if (stats) *stats = st;
    return true;
}

// Stereo cutscene, full body: the game does not animate Faith's first-person legs in scenes
// (the flat camera never shows them), so they hang loose - "her feet were floppy". Fold both
// legs (4..13) onto the hips, the way the hands-only body hides bones.
inline bool collapseLegs(BoneMatrix* bones, int count)
{
    if (!bones || count != skel::BoneCount) return false;
    const V3 hips = origin(bones[skel::Hips]);
    if (!finite(hips)) return false;
    for (int i = 4; i <= 13; ++i) {
        BoneMatrix& b = bones[i];
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                b.m[r][c] = 0.0f;
        setOrigin(b, hips);
        b.m[3][3] = 1.0f;
    }
    return true;
}

// ---- legs held through a stereo cutscene (2026-12-10) ----
// The game does not animate the first-person legs in its scenes: shown as composed they flop,
// folded away there were "no legs". The last calm standing pose is kept instead (component
// space, so it turns with the pawn) and carried along with the animated hips.
struct LegHold {
    bool valid = false;
    BoneMatrix legs[10];
    V3 hips{ 0, 0, 0 };
};
inline bool captureLegs(LegHold& h, const BoneMatrix* bones, int count)
{
    if (!bones || count != skel::BoneCount) return false;
    const V3 hips = origin(bones[skel::Hips]);
    if (!finite(hips)) return false;
    for (int i = 4; i <= 13; ++i) if (!finite(origin(bones[i]))) return false;
    for (int i = 4; i <= 13; ++i) h.legs[i - 4] = bones[i];
    h.hips = hips;
    h.valid = true;
    return true;
}
// True when the game's own composed leg bones (4..13) have plausible finite thigh/shin lengths
// (i.e. an authored cutscene leg pose, not collapsed or uninitialised bones).
inline bool hasValidAuthoredLegs(const BoneMatrix* bones, int count)
{
    if (!bones || count != skel::BoneCount) return false;
    for (int i = 4; i <= 13; ++i)
        if (!finite(origin(bones[i]))) return false;
    const float lt = len(sub(origin(bones[5]),  origin(bones[4])));
    const float ls = len(sub(origin(bones[6]),  origin(bones[5])));
    const float rt = len(sub(origin(bones[10]), origin(bones[9])));
    const float rs = len(sub(origin(bones[11]), origin(bones[10])));
    return lt > 15.0f && lt < 80.0f && ls > 15.0f && ls < 80.0f &&
           rt > 15.0f && rt < 80.0f && rs > 15.0f && rs < 80.0f;
}

inline bool applyHeldLegs(const LegHold& h, BoneMatrix* bones, int count)
{
    if (!h.valid || !bones || count != skel::BoneCount) return false;
    const V3 d = sub(origin(bones[skel::Hips]), h.hips);
    if (!finite(d)) return false;
    for (int i = 4; i <= 13; ++i) {
        bones[i] = h.legs[i - 4];
        setOrigin(bones[i], add(origin(h.legs[i - 4]), d));
    }
    return true;
}

// World-space delta -> component-space delta for a row-vector LocalToWorld (world = comp * M):
// solves c * M3 = w for the upper 3x3, so mirroring and scale in the mesh transform are honoured.
inline bool worldDeltaToComponent(const float l2w[4][4], const float w[3], float out[3])
{
    const float a = l2w[0][0], b = l2w[0][1], c = l2w[0][2];
    const float d = l2w[1][0], e = l2w[1][1], f = l2w[1][2];
    const float g = l2w[2][0], h = l2w[2][1], i = l2w[2][2];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::fabs(det) < 1e-8f) return false;
    const float inv = 1.0f / det;
    // inverse of M3 (rows a b c / d e f / g h i)
    const float m00 = (e * i - f * h) * inv, m01 = (c * h - b * i) * inv, m02 = (b * f - c * e) * inv;
    const float m10 = (f * g - d * i) * inv, m11 = (a * i - c * g) * inv, m12 = (c * d - a * f) * inv;
    const float m20 = (d * h - e * g) * inv, m21 = (b * g - a * h) * inv, m22 = (a * e - b * d) * inv;
    // row vector times inverse
    out[0] = w[0] * m00 + w[1] * m10 + w[2] * m20;
    out[1] = w[0] * m01 + w[1] * m11 + w[2] * m21;
    out[2] = w[0] * m02 + w[1] * m12 + w[2] * m22;
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// The horizontal world shift for this frame: from the authored camera bone to the eye, capped
// at maxShift. Returns false (no shift) when the gap is beyond dropShift - a teleport, a level
// load or a state the anchor does not follow - rather than dragging the body there.
inline bool horizontalTarget(const float eye[3], const float cameraJoint[3], float maxShift,
                             float dropShift, float out[2])
{
    const float dx = eye[0] - cameraJoint[0], dy = eye[1] - cameraJoint[1];
    const float l = std::sqrt(dx * dx + dy * dy);
    if (!std::isfinite(l) || l > dropShift) return false;
    const float k = l > maxShift ? maxShift / l : 1.0f;
    out[0] = dx * k; out[1] = dy * k;
    return true;
}

// Rate limit, so a step in the target (a clamp releasing, a drop ending) eases in.
inline void stepToward(float cur[2], const float target[2], float maxStep)
{
    const float dx = target[0] - cur[0], dy = target[1] - cur[1];
    const float l = std::sqrt(dx * dx + dy * dy);
    if (!(l > maxStep)) { cur[0] = target[0]; cur[1] = target[1]; return; }
    cur[0] += dx * (maxStep / l); cur[1] += dy * (maxStep / l);
}

// Component-space point -> world-space point for a row-vector LocalToWorld (world = comp * M).
inline bool compPointToWorld(const float l2w[4][4], V3 c, float out[3])
{
    if (!out || !finite(c)) return false;
    out[0] = c.x * l2w[0][0] + c.y * l2w[1][0] + c.z * l2w[2][0] + l2w[3][0];
    out[1] = c.x * l2w[0][1] + c.y * l2w[1][1] + c.z * l2w[2][1] + l2w[3][1];
    out[2] = c.x * l2w[0][2] + c.y * l2w[1][2] + c.z * l2w[2][2] + l2w[3][2];
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

// Component-space 3x3 rotation (column convention: v' = R v) corresponding to a horizontal
// world-space yaw rotation by `deltaYaw` radians around world +Z:
//   (wx, wy, wz) -> (wx*cos - wy*sin, wx*sin + wy*cos, wz)
// Preserves mirroring and scale in LocalToWorld (world = comp * l2w).
inline bool worldYawToComponentRot(const float l2w[4][4], float deltaYaw, Rot* out)
{
    if (!out || !std::isfinite(deltaYaw)) return false;
    if (std::fabs(deltaYaw) < 1e-6f) { *out = identityRot(); return true; }
    const float c = std::cos(deltaYaw), s = std::sin(deltaYaw);
    Rot R{};
    for (int j = 0; j < 3; ++j) {
        const float wx = l2w[j][0], wy = l2w[j][1], wz = l2w[j][2];
        const float wRot[3] = { wx * c - wy * s, wx * s + wy * c, wz };
        float col[3];
        if (!worldDeltaToComponent(l2w, wRot, col)) return false;
        R.r[0][j] = col[0];
        R.r[1][j] = col[1];
        R.r[2][j] = col[2];
    }
    *out = R;
    return true;
}

// Horizontal world yaw of the composed torso, measured from LeftShoulder -> RightShoulder.
// In UE3 world (+X forward, +Y right, +Z up), forward = (right.y, -right.x).
inline bool torsoWorldYawFromPose(const BoneMatrix* bones, int count, const float l2w[4][4], float* outYaw)
{
    if (!bones || count != skel::BoneCount || !outYaw) return false;
    float lW[3], rW[3];
    if (!compPointToWorld(l2w, origin(bones[skel::LeftShoulder]), lW) ||
        !compPointToWorld(l2w, origin(bones[skel::RightShoulder]), rW))
        return false;
    const float rx = rW[0] - lW[0], ry = rW[1] - lW[1];
    if (rx * rx + ry * ry < 1e-2f) return false;
    const float yaw = std::atan2(-rx, ry);
    if (!std::isfinite(yaw)) return false;
    *outYaw = yaw;
    return true;
}

// Estimate horizontal facing cue from tracked VR hand world positions:
//   - pair cue: perpendicular to (rightHand - leftHand), strong when hands hang relaxed at sides
//     or shoulder-width apart (rejected if hands are close/crossed or >75 deg from head);
//   - reach cue: vector from head to hand midpoint, strong when hands reach/aim forward together.
inline bool handsWorldYawCue(const float headPos[3], float headYaw,
                             bool hasLeft, const float leftW[3],
                             bool hasRight, const float rightW[3],
                             float* outYaw, float* outWeight)
{
    if (!headPos || !outYaw || !outWeight || !std::isfinite(headYaw)) return false;
    if (!hasLeft && !hasRight) return false;
    constexpr float kMaxFromHead = 75.0f * kDegToRad;

    float sumX = 0.0f, sumY = 0.0f, sumW = 0.0f;

    if (hasLeft && hasRight && leftW && rightW) {
        const float rx = rightW[0] - leftW[0], ry = rightW[1] - leftW[1];
        const float span = std::sqrt(rx * rx + ry * ry);
        if (std::isfinite(span) && span >= 20.0f) {
            const float pairYaw = std::atan2(-rx, ry);
            if (std::fabs(wrapPi(pairYaw - headYaw)) <= kMaxFromHead) {
                const float w = clampf((span - 20.0f) / 14.0f, 0.0f, 1.0f);
                sumX += std::cos(pairYaw) * w;
                sumY += std::sin(pairYaw) * w;
                sumW += w;
            }
        }
    }

    float midX = 0.0f, midY = 0.0f;
    if (hasLeft && hasRight && leftW && rightW) {
        midX = 0.5f * (leftW[0] + rightW[0]);
        midY = 0.5f * (leftW[1] + rightW[1]);
    } else if (hasLeft && leftW) {
        midX = leftW[0]; midY = leftW[1];
    } else if (hasRight && rightW) {
        midX = rightW[0]; midY = rightW[1];
    }
    const float dx = midX - headPos[0], dy = midY - headPos[1];
    const float reach = std::sqrt(dx * dx + dy * dy);
    if (std::isfinite(reach) && reach >= 20.0f) {
        const float reachYaw = std::atan2(dy, dx);
        if (std::fabs(wrapPi(reachYaw - headYaw)) <= kMaxFromHead) {
            const float maxW = (hasLeft && hasRight) ? 0.85f : 0.45f;
            const float w = maxW * clampf((reach - 20.0f) / 15.0f, 0.0f, 1.0f);
            sumX += std::cos(reachYaw) * w;
            sumY += std::sin(reachYaw) * w;
            sumW += w;
        }
    }

    if (sumW <= 0.15f || (sumX * sumX + sumY * sumY) < 1e-6f) return false;
    const float yaw = std::atan2(sumY, sumX);
    if (!std::isfinite(yaw)) return false;
    *outYaw = yaw;
    *outWeight = clampf(sumW, 0.0f, 1.0f);
    return true;
}

// ---- Separate torso facing (inspired by F.E.A.R. VR) ----
//
// Lets the VR head turn freely on the neck (~45 deg each way) without dragging Faith's whole torso.
// The torso catches up when:
//   - you walk/run (horizontal ground speed aligns torso toward movement/head),
//   - your hands confirm the turn (relaxed-hand shoulder line or reaching hands agree with head),
//   - your head turns past the neck limit (bounded large-turn fallback keeps |head - torso| <= 45 deg),
//   - you snap/smooth-turn with the stick (artificial turn rotates the torso 1:1 immediately).
// During parkour locks, kicks, disarms and cutscenes (!allowIndependent), the counter-rotation
// smoothly decays to zero and torsoYaw tracks the mesh so exiting a move carries no stale turn.
struct TorsoHeadingConfig {
    float maxNeckYawRad   = 45.0f * kDegToRad;
    float handAgreeRad    = 28.0f * kDegToRad;
    float handDeadbandRad =  8.0f * kDegToRad;
    float handRate        = 5.5f;
    float walkSpeedMin    = 35.0f;
    float walkRate        = 6.5f;
    float releaseRate     = 10.0f;
    float maxDeltaRad     = 85.0f * kDegToRad;
};

struct TorsoHeadingInput {
    float headYaw = 0.0f;
    float meshYaw = 0.0f;
    float artificialYawDelta = 0.0f;
    float dt = 1.0f / 90.0f;
    bool  allowIndependent = true;
    bool  hasMoveVel = false;
    float moveSpeed = 0.0f;
    float moveYaw = 0.0f;
    bool  hasHandsCue = false;
    float handsYaw = 0.0f;
    float handsWeight = 0.0f;
};

struct TorsoHeading {
    bool  valid = false;
    float torsoYaw = 0.0f;
    float appliedDelta = 0.0f;

    void reset() { valid = false; torsoYaw = 0.0f; appliedDelta = 0.0f; }

    // Returns the world-space yaw counter-rotation (torsoYaw - meshYaw) to apply to the body.
    float update(const TorsoHeadingInput& in, const TorsoHeadingConfig& cfg = TorsoHeadingConfig{})
    {
        if (!std::isfinite(in.headYaw) || !std::isfinite(in.meshYaw)) {
            reset();
            return 0.0f;
        }
        const float dt = clampf(std::isfinite(in.dt) ? in.dt : (1.0f / 90.0f), 0.001f, 0.1f);
        if (!valid) {
            torsoYaw = wrapPi(in.meshYaw);
            appliedDelta = 0.0f;
            valid = true;
        }
        if (std::isfinite(in.artificialYawDelta) && in.artificialYawDelta != 0.0f) {
            torsoYaw = wrapPi(torsoYaw + in.artificialYawDelta);
        }

        if (!in.allowIndependent) {
            torsoYaw = wrapPi(in.meshYaw);
            const float a = expLerpAlpha(cfg.releaseRate, dt);
            appliedDelta *= (1.0f - a);
            if (std::fabs(appliedDelta) < 0.001f) appliedDelta = 0.0f;
            return appliedDelta;
        }

        // 1. Walking / running catch-up.
        if (in.hasMoveVel && std::isfinite(in.moveSpeed) && in.moveSpeed >= cfg.walkSpeedMin &&
            std::isfinite(in.moveYaw)) {
            const float velRelHead = wrapPi(in.moveYaw - in.headYaw);
            const float walkTarget = std::cos(velRelHead) > 0.25f
                ? wrapPi(in.headYaw + clampf(velRelHead, -cfg.maxNeckYawRad, cfg.maxNeckYawRad))
                : wrapPi(in.headYaw);
            const float speedFactor = 0.4f + 0.6f * clampf((in.moveSpeed - cfg.walkSpeedMin) / 145.0f, 0.0f, 1.0f);
            const float a = expLerpAlpha(cfg.walkRate * speedFactor, dt);
            torsoYaw = wrapPi(torsoYaw + wrapPi(walkTarget - torsoYaw) * a);
        }

        // 2. Relaxed-hand turn confirmation.
        if (in.hasHandsCue && std::isfinite(in.handsYaw) && std::isfinite(in.handsWeight) && in.handsWeight > 0.1f) {
            const float headVsHands = std::fabs(wrapPi(in.handsYaw - in.headYaw));
            const float handsErr = wrapPi(in.handsYaw - torsoYaw);
            const float headErr = wrapPi(in.headYaw - torsoYaw);
            if (headVsHands <= cfg.handAgreeRad &&
                std::fabs(handsErr) > cfg.handDeadbandRad &&
                (handsErr * headErr > 0.0f || std::fabs(headErr) <= cfg.handDeadbandRad)) {
                const float agree = 1.0f - headVsHands / cfg.handAgreeRad;
                const float a = expLerpAlpha(cfg.handRate * clampf(in.handsWeight, 0.0f, 1.0f) * (0.4f + 0.6f * agree), dt);
                torsoYaw = wrapPi(torsoYaw + handsErr * a);
            }
        }

        // 3. Bounded neck limit: drag the torso once head turns past maxNeckYawRad.
        {
            const float headErr = wrapPi(in.headYaw - torsoYaw);
            if (headErr > cfg.maxNeckYawRad)
                torsoYaw = wrapPi(in.headYaw - cfg.maxNeckYawRad);
            else if (headErr < -cfg.maxNeckYawRad)
                torsoYaw = wrapPi(in.headYaw + cfg.maxNeckYawRad);
        }

        appliedDelta = clampf(wrapPi(torsoYaw - in.meshYaw), -cfg.maxDeltaRad, cfg.maxDeltaRad);
        return appliedDelta;
    }
};

// Neck anchor world target combining 3D human eye-to-neck kinematics (eyes sit ~8 cm ahead and
// ~10 cm above the neck pivot, so pitching down swings eyes forward/down around a stationary neck)
// with user "Body forward" trim along torsoFwd.
// bodyForwardCm == -18 puts Neck 18 cm behind level eyes (~11.4 cm clear of Faith's chest front).
inline void neckAnchorTarget3D(const float headPos[3], const float headFwd3[3], const float headUp3[3],
                               const float headFwdUnit[2], float torsoYaw, float bodyForwardCm,
                               float out[3])
{
    constexpr float kEyeAheadOfNeckUU = 8.0f;
    constexpr float kEyeAboveNeckUU   = 10.0f;
    const float fwdProj = headFwd3[0] * headFwdUnit[0] + headFwd3[1] * headFwdUnit[1];
    const float upProj  = headUp3[0]  * headFwdUnit[0] + headUp3[1]  * headFwdUnit[1];
    const float pitchDepth = kEyeAheadOfNeckUU * (fwdProj > 0.0f ? fwdProj : 0.0f)
                           + kEyeAboveNeckUU   * (upProj  > 0.0f ? upProj  : 0.0f);
    const float anatDepth = pitchDepth > kEyeAheadOfNeckUU ? pitchDepth : kEyeAheadOfNeckUU;
    const float trimUU = bodyForwardCm + kEyeAheadOfNeckUU;
    const float tfx = std::cos(torsoYaw), tfy = std::sin(torsoYaw);
    out[0] = headPos[0] - headFwdUnit[0] * anatDepth + tfx * trimUU;
    out[1] = headPos[1] - headFwdUnit[1] * anatDepth + tfy * trimUU;
    out[2] = headPos[2];
}

// Level-head convenience wrapper (equivalent to neckAnchorTarget3D with level headFwd3/headUp3).
inline void neckAnchorTarget(const float headPos[3], const float headFwdUnit[2],
                             float torsoYaw, float bodyForwardCm, float out[3])
{
    const float f3[3] = { headFwdUnit[0], headFwdUnit[1], 0.0f };
    const float u3[3] = { 0.0f, 0.0f, 1.0f };
    neckAnchorTarget3D(headPos, f3, u3, headFwdUnit, torsoYaw, bodyForwardCm, out);
}

// Vertical collar-clearance drop (UU, <= 0) so looking down or a shorter eye height never dips
// the VR eyes inside Faith's open neck/collar top (which sits right at Neck.z).
inline float collarClearanceDropZ(float eyeZ, float neckWorldZ,
                                  float minClearanceUU = 15.0f, float maxDropUU = 15.0f)
{
    if (!std::isfinite(eyeZ) || !std::isfinite(neckWorldZ)) return 0.0f;
    const float need = (eyeZ - minClearanceUU) - neckWorldZ;
    if (need >= 0.0f) return 0.0f;
    return need < -maxDropUU ? -maxDropUU : need;
}

// Hide the full body (falling back to hands-only) when the neck drifts too far from its target
// (teleport, respawn, room-scale jump, or animation desync), with hysteresis to prevent flicker.
struct GapHideConfig {
    float hideHorizUU        = 75.0f;
    float showHorizUU        = 55.0f;
    float hideVertUU         = 100.0f;
    float showVertUU         = 75.0f;
    float expectedNeckDropUU = 16.0f;
};

struct GapHideState {
    bool hidden = false;
    void reset() { hidden = false; }

    bool update(const float neckTarget[3], const float neckWorld[3], const GapHideConfig& cfg = GapHideConfig{})
    {
        if (!neckTarget || !neckWorld) { hidden = true; return true; }
        const float dx = neckTarget[0] - neckWorld[0];
        const float dy = neckTarget[1] - neckWorld[1];
        const float horiz = std::sqrt(dx * dx + dy * dy);
        const float vert = std::fabs((neckTarget[2] - cfg.expectedNeckDropUU) - neckWorld[2]);
        if (!std::isfinite(horiz) || !std::isfinite(vert)) { hidden = true; return true; }
        if (!hidden) {
            if (horiz > cfg.hideHorizUU || vert > cfg.hideVertUU) hidden = true;
        } else {
            if (horiz < cfg.showHorizUU && vert < cfg.showVertUU) hidden = false;
        }
        return hidden;
    }
};

// Procedural walk stride on top of held cutscene legs: when Faith moves through a stereo cutscene
// (where UE3 leaves 1P legs unanimated), swing thighs, bend knees backward, and keep feet level
// in proportion to actual horizontal hip motion so legs walk naturally instead of sliding stiffly.
struct CutsceneWalkState {
    bool  valid = false;
    float prevHipsW[3] = { 0, 0, 0 };
    float phase = 0.0f;
    float smoothSpeed = 0.0f;
    void reset() { valid = false; phase = 0.0f; smoothSpeed = 0.0f; }
};

inline void animateCutsceneWalkLegs(BoneMatrix* bones, int count, const float l2w[4][4],
                                    CutsceneWalkState& ws, float dt)
{
    if (!bones || count != skel::BoneCount) return;
    float hipsW[3];
    if (!compPointToWorld(l2w, origin(bones[skel::Hips]), hipsW)) return;
    const float safeDt = clampf(std::isfinite(dt) ? dt : (1.0f / 90.0f), 0.001f, 0.1f);
    if (!ws.valid) {
        ws.prevHipsW[0] = hipsW[0]; ws.prevHipsW[1] = hipsW[1]; ws.prevHipsW[2] = hipsW[2];
        ws.valid = true;
        return;
    }
    const float dx = hipsW[0] - ws.prevHipsW[0], dy = hipsW[1] - ws.prevHipsW[1];
    ws.prevHipsW[0] = hipsW[0]; ws.prevHipsW[1] = hipsW[1]; ws.prevHipsW[2] = hipsW[2];
    const float step = std::sqrt(dx * dx + dy * dy);
    if (!std::isfinite(step) || step > 35.0f) {
        ws.smoothSpeed *= 0.5f;
        return;
    }
    const float instSpeed = step / safeDt;
    const float alpha = expLerpAlpha(8.0f, safeDt);
    ws.smoothSpeed += (instSpeed - ws.smoothSpeed) * alpha;
    if (ws.smoothSpeed < 12.0f) return;

    constexpr float kStrideLenUU = 115.0f;
    ws.phase = std::fmod(ws.phase + step * (2.0f * kPi / kStrideLenUU), 2.0f * kPi);
    const float amp = clampf((ws.smoothSpeed - 12.0f) / 180.0f, 0.0f, 1.0f);

    // Direction of travel in component space.
    float fwdW[3] = { dx, dy, 0.0f };
    if (step > 0.05f) { fwdW[0] /= step; fwdW[1] /= step; }
    else {
        float luW[3], ruW[3];
        if (!compPointToWorld(l2w, origin(bones[4]), luW) || !compPointToWorld(l2w, origin(bones[9]), ruW)) return;
        const float rx = ruW[0] - luW[0], ry = ruW[1] - luW[1];
        const float rl = std::sqrt(rx * rx + ry * ry);
        if (!(rl > 1e-3f)) return;
        fwdW[0] = ry / rl; fwdW[1] = -rx / rl;
    }
    float fwdC[3], downC[3];
    const float downW[3] = { 0.0f, 0.0f, -1.0f };
    if (!worldDeltaToComponent(l2w, fwdW, fwdC) || !worldDeltaToComponent(l2w, downW, downC)) return;
    V3 fwd = v3(fwdC[0], fwdC[1], fwdC[2]);
    V3 down = v3(downC[0], downC[1], downC[2]);
    if (!unit(&fwd) || !unit(&down)) return;
    // axis = cross(down, fwd) guarantees cross(axis, down) == +fwd in every component space:
    // +angle swings thigh forward, -angle bends knee backward.
    V3 axis = cross(down, fwd);
    if (!unit(&axis)) return;

    struct LegChain { int upLeg, leg, foot, toe, roll; };
    const LegChain chains[2] = { { 4, 5, 6, 7, 8 }, { 9, 10, 11, 12, 13 } };
    for (int side = 0; side < 2; ++side) {
        const LegChain& c = chains[side];
        const float ph = ws.phase + (side == 1 ? kPi : 0.0f);
        const float hipAng = amp * 0.42f * std::sin(ph);
        const float kneeLift = std::cos(ph - 0.55f);
        const float kneeAng = kneeLift > 0.0f ? -amp * 0.58f * kneeLift : 0.0f;
        const float ankleAng = -0.45f * (hipAng + kneeAng);

        const V3 hipP = origin(bones[c.upLeg]);
        const Rot rHip = rotAroundAxis(axis, hipAng);
        for (int b : { c.upLeg, c.roll, c.leg, c.foot, c.toe })
            rigidMove(bones[b], rHip, hipP, hipP);

        const V3 kneeP = origin(bones[c.leg]);
        const Rot rKnee = rotAroundAxis(axis, kneeAng);
        for (int b : { c.leg, c.foot, c.toe })
            rigidMove(bones[b], rKnee, kneeP, kneeP);

        const V3 ankleP = origin(bones[c.foot]);
        const Rot rAnkle = rotAroundAxis(axis, ankleAng);
        for (int b : { c.foot, c.toe })
            rigidMove(bones[b], rAnkle, ankleP, ankleP);
    }
}

} // namespace bodyfollow
} // namespace mevr
