#pragma once
#include <cmath>
#include <cstdint>

// Platform-independent placement and input logic for the flat virtual screen, also exercised by
// tools/test-flat-screen.cpp. Coordinates follow OpenXR: metres, +Y up, the head looks down -Z
// with an identity orientation, and a quad's visible face points along its local +Z.
namespace mevr {

struct FlatVec3 { float x = 0, y = 0, z = 0; };
struct FlatQuat { float x = 0, y = 0, z = 0, w = 1; };

inline float flatWrapAngle(float a) {
    const float pi = 3.14159265358979f, twoPi = 6.28318530717959f;
    if (!std::isfinite(a)) return 0.f;
    a = std::fmod(a + pi, twoPi);
    if (a < 0) a += twoPi;
    return a - pi;
}

// Rotate a head-local direction into the parent space: v' = q v q*.
inline FlatVec3 flatRotate(const FlatQuat& q, const FlatVec3& v) {
    const float tx = 2.f * (q.y * v.z - q.z * v.y);
    const float ty = 2.f * (q.z * v.x - q.x * v.z);
    const float tz = 2.f * (q.x * v.y - q.y * v.x);
    return { v.x + q.w * tx + (q.y * tz - q.z * ty),
             v.y + q.w * ty + (q.z * tx - q.x * tz),
             v.z + q.w * tz + (q.x * ty - q.y * tx) };
}

// Yaw (about +Y) of the head's horizontal gaze. Zero looks down -Z; positive turns towards -X,
// which is the right-handed sense about +Y. False when the head points almost straight up or
// down, where the horizontal gaze has no meaningful direction.
inline bool flatHeadYaw(const FlatQuat& head, float* yaw) {
    const FlatVec3 f = flatRotate(head, { 0.f, 0.f, -1.f });
    const float h = std::sqrt(f.x * f.x + f.z * f.z);
    if (!(h > 0.05f)) return false;
    *yaw = std::atan2(-f.x, -f.z);
    return true;
}

inline FlatQuat flatMultiply(const FlatQuat& a, const FlatQuat& b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
             a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}

// The screen faces back along the gaze (yaw only) and its top is tipped away from the viewer
// by tiltBackRad. A rotation about local +X by a negative angle moves +Y towards -Z.
inline FlatQuat flatScreenOrientation(float yaw, float tiltBackRad) {
    const FlatQuat qy{ 0.f, std::sin(yaw * .5f), 0.f, std::cos(yaw * .5f) };
    const FlatQuat qx{ std::sin(-tiltBackRad * .5f), 0.f, 0.f, std::cos(-tiltBackRad * .5f) };
    return flatMultiply(qy, qx);
}

// Tilt that makes the screen face the eye when its centre sits `heightOffset` metres from eye
// level: the face is perpendicular to the line of sight to the centre, so neither edge is
// foreshortened. A screen below the eyes tips its top away.
inline float flatFacingTilt(float heightOffset, float distance) {
    if (!(distance > 0.f) || !std::isfinite(heightOffset)) return 0.f;
    return std::atan2(-heightOffset, distance);
}

// Where the screen sits: `distance` metres along the horizontal gaze from the eye point, with its
// centre `heightOffset` metres above (negative: below) eye level.
struct FlatPlacement {
    FlatVec3 centre;
    FlatQuat orientation;
    FlatVec3 eye;       // the head position the placement was taken from
    float yaw = 0;
    bool valid = false;
};

inline FlatPlacement flatPlace(const FlatVec3& eye, float yaw, float distance, float heightOffset) {
    FlatPlacement p;
    p.eye = eye;
    p.yaw = flatWrapAngle(yaw);
    p.centre = { eye.x - std::sin(p.yaw) * distance, eye.y + heightOffset,
                 eye.z - std::cos(p.yaw) * distance };
    p.orientation = flatScreenOrientation(p.yaw, flatFacingTilt(heightOffset, distance));
    p.valid = std::isfinite(p.centre.x) && std::isfinite(p.centre.y) && std::isfinite(p.centre.z);
    return p;
}

// Fit an image of the given aspect (width / height) inside a 16:9 box `boxWidth` metres wide:
// a wider image keeps the box width, a narrower one keeps the box height.
inline void flatFitSize(float boxWidth, float imageAspect, float* width, float* height) {
    const float boxHeight = boxWidth * 9.f / 16.f;
    if (!(imageAspect > 0.05f) || !std::isfinite(imageAspect)) imageAspect = 16.f / 9.f;
    if (imageAspect >= 16.f / 9.f) { *width = boxWidth; *height = boxWidth / imageAspect; }
    else { *height = boxHeight; *width = boxHeight * imageAspect; }
}

// Horizontal angle the box subtends from the eye, in degrees, for menu help text and logs.
inline float flatWidthDegrees(float width, float distance) {
    if (!(distance > 0.f)) return 0.f;
    return 2.f * std::atan(width * .5f / distance) * 57.2957795f;
}

// The placement is taken again only when the anchor is missing or the tracking origin jumped.
// The threshold is the one UpdateSixDof already uses for the same question: a head cannot
// translate 25 cm between adjacent frames, so a larger step is a re-acquired origin.
const float kFlatOriginJumpMetres = .25f;
inline bool flatNeedsPlacement(const FlatPlacement& p, bool haveLast, const FlatVec3& last,
                               const FlatVec3& now) {
    if (!p.valid) return true;
    if (!haveLast) return false;
    const float dx = now.x - last.x, dy = now.y - last.y, dz = now.z - last.z;
    return dx * dx + dy * dy + dz * dz > kFlatOriginJumpMetres * kFlatOriginJumpMetres;
}


// ---- menu input: Touch controllers become a plain menu pad while a menu is on the screen ----

struct FlatMenuControls {
    float moveX = 0, moveY = 0, lookX = 0, lookY = 0;
    float leftTrigger = 0, rightTrigger = 0, leftGrip = 0, rightGrip = 0;
    bool a = false, b = false, x = false, y = false, menu = false, leftClick = false, rightClick = false;
    bool leftHoldStart = false;   // 0.8 s hold pulse on left stick click (START when SteamVR owns Menu)
    bool leftClickHeld = false;   // raw physical left stick click, so FlatMenuGate waits for release
};
enum : uint16_t {
    kFlatPadUp = 0x0001, kFlatPadDown = 0x0002, kFlatPadLeft = 0x0004, kFlatPadRight = 0x0008,
    kFlatPadStart = 0x0010, kFlatPadBack = 0x0020, kFlatPadLThumb = 0x0040, kFlatPadRThumb = 0x0080,
    kFlatPadLShoulder = 0x0100, kFlatPadRShoulder = 0x0200,
    kFlatPadA = 0x1000, kFlatPadB = 0x2000, kFlatPadX = 0x4000, kFlatPadY = 0x8000
};
struct FlatMenuPad { float stickX = 0, stickY = 0; uint16_t buttons = 0; };

// Either stick navigates (the larger deflection wins, so the two cannot cancel), A or either
// trigger confirms, the grips page the chapter shelf, and the remaining buttons keep their
// gameplay meaning (B back/consume, menu or left-stick-hold Start, left-stick-tap Back).
inline FlatMenuPad flatComposeMenuPad(const FlatMenuControls& c) {
    FlatMenuPad p;
    const float move = c.moveX * c.moveX + c.moveY * c.moveY;
    const float look = c.lookX * c.lookX + c.lookY * c.lookY;
    p.stickX = look > move ? c.lookX : c.moveX;
    p.stickY = look > move ? c.lookY : c.moveY;
    if (!std::isfinite(p.stickX) || !std::isfinite(p.stickY)) p.stickX = p.stickY = 0;
    p.stickX = p.stickX > 1 ? 1 : p.stickX < -1 ? -1 : p.stickX;
    p.stickY = p.stickY > 1 ? 1 : p.stickY < -1 ? -1 : p.stickY;
    if (c.a || c.leftTrigger > .5f || c.rightTrigger > .5f) p.buttons |= kFlatPadA;
    if (c.b) p.buttons |= kFlatPadB;
    if (c.x) p.buttons |= kFlatPadX;
    if (c.y) p.buttons |= kFlatPadY;
    if (c.menu || c.leftHoldStart) p.buttons |= kFlatPadStart;
    if (c.leftClick) p.buttons |= kFlatPadBack;
    if (c.rightClick) p.buttons |= kFlatPadRThumb;
    if (c.leftGrip > .5f) p.buttons |= kFlatPadLShoulder;
    if (c.rightGrip > .5f) p.buttons |= kFlatPadRShoulder;
    return p;
}

inline bool flatControlsNeutral(const FlatMenuControls& c) {
    return !c.a && !c.b && !c.x && !c.y && !c.menu && !c.leftClick && !c.leftHoldStart &&
        !c.leftClickHeld && !c.rightClick &&
        c.leftTrigger < .2f && c.rightTrigger < .2f && c.leftGrip < .3f && c.rightGrip < .3f &&
        std::fabs(c.moveX) < .3f && std::fabs(c.moveY) < .3f &&
        std::fabs(c.lookX) < .3f && std::fabs(c.lookY) < .3f;
}

// A control held across a switch between gameplay and the menu screen must not act on the other
// side: a jump grip must not page the shelf, a fire trigger must not confirm, and a menu
// confirm must not fire on the first gameplay frame. After each switch everything stays neutral
// until the player has let go of every control once.
struct FlatMenuGate {
    bool menu = false, waitNeutral = false;
    // Returns true while the menu mapping owns the pad. *pad is neutral while waiting.
    bool sample(bool menuWanted, const FlatMenuControls& c, FlatMenuPad* pad) {
        if (menuWanted != menu) { menu = menuWanted; waitNeutral = true; }
        if (waitNeutral && flatControlsNeutral(c)) waitNeutral = false;
        *pad = FlatMenuPad{};
        if (menu && !waitNeutral) *pad = flatComposeMenuPad(c);
        return menu;
    }
    // Gameplay input is blocked while the gate waits after leaving the menu.
    bool gameplayBlocked() const { return !menu && waitNeutral; }
};

} // namespace mevr
