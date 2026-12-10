#pragma once
// Stereo cutscene view (CutsceneMode = stereo): the scene never turns or shakes the player's head.
//
// 2026-12-10, user: "the cutscenes should not have control and move my head at ALL". Composing
// the headset on top of the scene camera (the scripted head look) left every authored pan, bob
// and shake in the view. Now the eyes are built like DirectViewMatrix builds them in play:
//   - rotation is the headset alone, through a yaw frame frozen when the scene starts. In a
//     first-person scene that is the frame the player was already in, so nothing turns at the
//     start. Under a separate camera (ViewTarget not the pawn) it is aligned once so the shot is
//     in front of the head, and again at each camera cut - a cut is a jump anyway;
//   - position follows the scene camera through an alpha-beta tracker: it carries the player
//     with Faith without lag at a steady walk, and filters the authored bob and shake out.
// Pure maths, unit-tested in tools/test-cutscene-view.ps1.
#include <cmath>

namespace mevr {
namespace cineview {

struct Follower {
    bool  valid = false;
    float p[3] = { 0, 0, 0 };       // filtered position (UU)
    float v[3] = { 0, 0, 0 };       // smoothed raw velocity (UU per frame)
    float prevCam[3] = { 0, 0, 0 }; // previous raw camera position for true cut detection
};

// Tuning: small residuals (authored 2 Hz +-3 UU bob) use a gentle low alpha so bob is cut nearly
// in half; larger residuals (fast cutscene walks/drops/jumps) ramp alpha up smoothly so the camera
// never lags far behind or triggers fake cuts. Velocity tracks raw frame steps and damps quickly
// when the camera slows or stops, eliminating spring overshoot.
constexpr float kAlphaLo  = 0.05f;
constexpr float kAlphaHi  = 0.35f;
constexpr float kBobKnee  = 3.5f;   // UU: residuals below this stay in the bob-filtering band
constexpr float kRampSpan = 10.0f;  // UU: ramp from kAlphaLo to kAlphaHi over this span
constexpr float kVelAlpha = 0.025f; // gentle velocity smoothing during steady motion / bob
constexpr float kVelStop  = 0.40f;  // fast velocity damping when motion slows or reverses
// A single-frame raw camera jump bigger than this is a genuine camera cut: snap, do not glide.
constexpr float kCutUU = 120.0f;

// Feeds one frame's camera position. Returns true when this frame was a real cut (or the first).
inline bool follow(Follower& f, const float cam[3])
{
    if (!std::isfinite(cam[0]) || !std::isfinite(cam[1]) || !std::isfinite(cam[2])) return false;
    if (!f.valid) {
        for (int i = 0; i < 3; ++i) { f.p[i] = f.prevCam[i] = cam[i]; f.v[i] = 0.0f; }
        f.valid = true;
        return true;
    }
    float ds[3];
    for (int i = 0; i < 3; ++i) ds[i] = cam[i] - f.prevCam[i];
    const float rawJump = std::sqrt(ds[0] * ds[0] + ds[1] * ds[1] + ds[2] * ds[2]);
    if (!(rawJump <= kCutUU)) {
        for (int i = 0; i < 3; ++i) { f.p[i] = f.prevCam[i] = cam[i]; f.v[i] = 0.0f; }
        return true;
    }
    for (int i = 0; i < 3; ++i) f.prevCam[i] = cam[i];

    const float vLen = std::sqrt(f.v[0] * f.v[0] + f.v[1] * f.v[1] + f.v[2] * f.v[2]);
    const float dotDV = ds[0] * f.v[0] + ds[1] * f.v[1] + ds[2] * f.v[2];
    const float va = (rawJump < 0.25f * vLen || dotDV < 0.0f) ? kVelStop : kVelAlpha;
    for (int i = 0; i < 3; ++i) f.v[i] = (1.0f - va) * f.v[i] + va * ds[i];

    float pred[3], r[3];
    for (int i = 0; i < 3; ++i) { pred[i] = f.p[i] + f.v[i]; r[i] = cam[i] - pred[i]; }
    const float rLen = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    float t = (rLen - kBobKnee) / kRampSpan;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    const float alpha = kAlphaLo + (kAlphaHi - kAlphaLo) * t;
    for (int i = 0; i < 3; ++i) f.p[i] = pred[i] + alpha * r[i];
    return false;
}

inline float wrapPi(float a)
{
    while (a > 3.14159265f) a -= 6.28318531f;
    while (a < -3.14159265f) a += 6.28318531f;
    return a;
}

// The yaw frame that puts the camera's heading in front of the head. `headYaw0` is the head's
// UE heading under frame 0, `headYaw1` under frame 1 rad: their difference gives the sign the
// frame enters with, so this does not depend on the basis convention.
inline bool alignYaw(float cameraYaw, float headYaw0, float headYaw1, float* frameYaw)
{
    const float s = wrapPi(headYaw1 - headYaw0);
    if (!std::isfinite(s) || std::fabs(std::fabs(s) - 1.0f) > 0.05f) return false;
    *frameYaw = wrapPi((cameraYaw - headYaw0) / (s > 0.0f ? 1.0f : -1.0f));
    return std::isfinite(*frameYaw);
}

} // namespace cineview
} // namespace mevr
