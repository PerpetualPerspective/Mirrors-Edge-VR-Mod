// Pure math, ray-quad intersection, extensible VR dock layout, and pointer state machine
// for pointing at Mirror's Edge's flat theatre screen menus with VR controllers.
// No OpenXR, D3D, or Win32 dependencies - unit-tested directly by tools/test-theatre-pointer.cpp.
#pragma once
#include <cmath>
#include <cstdint>

namespace mevr {

struct TheatreVec3 { float x = 0, y = 0, z = 0; };
struct TheatreQuat { float x = 0, y = 0, z = 0, w = 1; };

struct TheatreQuad {
    TheatreVec3 pos;
    TheatreQuat orient;
    float width  = 2.0f;
    float height = 1.125f;
};

struct TheatreRay {
    bool        valid = false;
    TheatreVec3 origin;
    TheatreVec3 dir;    // unit forward vector in the quad's reference space
};

inline TheatreVec3 theatreSub(TheatreVec3 a, TheatreVec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline TheatreVec3 theatreAdd(TheatreVec3 a, TheatreVec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline TheatreVec3 theatreScale(TheatreVec3 a, float s)      { return { a.x * s, a.y * s, a.z * s }; }
inline float theatreDot(TheatreVec3 a, TheatreVec3 b)        { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Rotate vector v by unit quaternion q (OpenXR right-handed convention).
inline TheatreVec3 theatreRotate(TheatreQuat q, TheatreVec3 v) {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx)
    };
}

// Forward direction of an OpenXR pose (local -Z).
inline TheatreVec3 theatreForward(TheatreQuat q) {
    return theatreRotate(q, { 0.0f, 0.0f, -1.0f });
}

// Intersect ray (origin + t * dir, t > 0) with an OpenXR CompositionLayerQuad.
// In OpenXR quad local space: +X is right, +Y is up, +Z is the front normal facing the viewer.
// Returns true iff the ray hits the front face within [0, 1] x [0, 1].
// u: 0 (left) -> 1 (right), v: 0 (top) -> 1 (bottom).
inline bool theatreRayQuadHit(const TheatreRay& ray, const TheatreQuad& quad,
                              float* outU, float* outV, TheatreVec3* outHit, float* outDist) {
    if (!ray.valid || quad.width <= 1e-4f || quad.height <= 1e-4f) return false;
    const TheatreVec3 right  = theatreRotate(quad.orient, { 1.0f, 0.0f, 0.0f });
    const TheatreVec3 up     = theatreRotate(quad.orient, { 0.0f, 1.0f, 0.0f });
    const TheatreVec3 normal = theatreRotate(quad.orient, { 0.0f, 0.0f, 1.0f });

    const float denom = theatreDot(ray.dir, normal);
    // Only hit when pointing toward the front face of the quad (ray.dir opposes +normal).
    if (denom >= -1e-4f) return false;

    const TheatreVec3 diff = theatreSub(quad.pos, ray.origin);
    const float t = theatreDot(diff, normal) / denom;
    if (t <= 0.02f || t > 12.0f) return false;

    const TheatreVec3 hit = theatreAdd(ray.origin, theatreScale(ray.dir, t));
    const TheatreVec3 rel = theatreSub(hit, quad.pos);
    const float lx = theatreDot(rel, right);
    const float ly = theatreDot(rel, up);

    const float u = 0.5f + lx / quad.width;
    const float v = 0.5f - ly / quad.height;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return false;

    if (outU)    *outU    = u;
    if (outV)    *outV    = v;
    if (outHit)  *outHit  = hit;
    if (outDist) *outDist = t;
    return true;
}

// Compute the VR-native dock bar quad sitting just below the bottom edge of the theatre screen
// in the exact same plane and orientation (so it never obscures game menu buttons).
inline TheatreQuad theatreDockQuad(const TheatreQuad& screen,
                                   float gapM = 0.045f, float dockHeightM = 0.145f, float maxWidthM = 1.35f) {
    TheatreQuad dock{};
    dock.orient = screen.orient;
    dock.width  = (screen.width < maxWidthM) ? screen.width : maxWidthM;
    dock.height = dockHeightM;
    const TheatreVec3 up = theatreRotate(screen.orient, { 0.0f, 1.0f, 0.0f });
    const float drop = screen.height * 0.5f + gapM + dockHeightM * 0.5f;
    dock.pos = theatreAdd(screen.pos, theatreScale(up, -drop));
    return dock;
}

// Offset a point slightly in front of a quad (+normal) so an alpha-blended cursor floats cleanly.
inline TheatreVec3 theatreFloatInFront(const TheatreQuad& quad, TheatreVec3 hit, float offsetM = 0.012f) {
    const TheatreVec3 normal = theatreRotate(quad.orient, { 0.0f, 0.0f, 1.0f });
    return theatreAdd(hit, theatreScale(normal, offsetM));
}

// ---- extensible theatre dock buttons ----
// Designed so custom menu buttons/options can be registered later without changing hit-testing
// or rendering layout.
enum class TheatreButtonStyle : int { Normal = 0, Back = 1, Primary = 2 };

struct TheatreButtonRect {
    int x = 0, y = 0, w = 0, h = 0;
};

// Evenly lay out `count` buttons inside a dock texture of size (texW x texH) with clean margins.
inline TheatreButtonRect theatreButtonRect(int index, int count, int texW, int texH,
                                           int padX = 16, int padY = 14, int gapX = 16) {
    if (count <= 0 || index < 0 || index >= count) return {};
    const int availW = texW - padX * 2 - gapX * (count - 1);
    const int bw = availW / count;
    const int bh = texH - padY * 2;
    return { padX + index * (bw + gapX), padY, bw, bh };
}

// Return the index of the dock button under normalized UV (u, v), or -1 if between buttons.
inline int theatreDockHitButton(float u, float v, int count, int texW, int texH,
                                int padX = 16, int padY = 14, int gapX = 16) {
    if (count <= 0 || u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return -1;
    const int px = (int)(u * (float)texW);
    const int py = (int)(v * (float)texH);
    for (int i = 0; i < count; ++i) {
        const TheatreButtonRect r = theatreButtonRect(i, count, texW, texH, padX, padY, gapX);
        if (px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h) return i;
    }
    return -1;
}

// ---- pointer target & interaction state machine ----
enum class TheatreTarget : int { None = 0, Screen = 1, Dock = 2 };

struct TheatrePointerOutput {
    int           hand         = -1;   // 0 left, 1 right, -1 none
    TheatreTarget target       = TheatreTarget::None;
    float         u            = 0.0f; // normalized [0, 1] on the hit quad
    float         v            = 0.0f;
    TheatreVec3   hitPos;              // 3D hit position in quad space
    int           dockButton   = -1;   // hovered button index when target == Dock
    bool          triggerDown  = false;
    bool          screenPress  = false; // rising edge on Screen
    bool          screenRelease = false; // falling edge (or left Screen while held)
    int           dockClick    = -1;    // button index clicked (rising edge on Dock)
    bool          hoverChanged = false; // entered a new dock button (for subtle haptic tick)
};

class TheatrePointerController {
public:
    static constexpr float kTrigPress   = 0.65f;
    static constexpr float kTrigRelease = 0.45f;

    void reset() {
        m_hand = 1;
        m_trigDown[0] = m_trigDown[1] = false;
        m_screenHeld = false;
        m_lastDockButton = -1;
    }

    TheatrePointerOutput update(const TheatreRay rays[2], const float trig[2],
                                const TheatreQuad& screen, const TheatreQuad& dock,
                                int dockButtonCount, int dockTexW, int dockTexH) {
        TheatrePointerOutput out{};

        // Hysteresis trigger states for both hands.
        bool rising[2] = { false, false };
        for (int h = 0; h < 2; ++h) {
            const bool prev = m_trigDown[h];
            if (!prev && trig[h] >= kTrigPress) m_trigDown[h] = true;
            else if (prev && trig[h] <= kTrigRelease) m_trigDown[h] = false;
            rising[h] = m_trigDown[h] && !prev;
        }

        // Raycast both hands against screen and dock.
        struct Hit {
            TheatreTarget target = TheatreTarget::None;
            float u = 0, v = 0, dist = 1e9f;
            TheatreVec3 pos;
        } hits[2];
        for (int h = 0; h < 2; ++h) {
            float u = 0, v = 0, d = 0;
            TheatreVec3 p{};
            if (theatreRayQuadHit(rays[h], dock, &u, &v, &p, &d)) {
                hits[h] = { TheatreTarget::Dock, u, v, d, p };
            } else if (theatreRayQuadHit(rays[h], screen, &u, &v, &p, &d)) {
                hits[h] = { TheatreTarget::Screen, u, v, d, p };
            }
        }

        // Pick active hand:
        // 1. If a hand just pulled trigger and hits something, it immediately takes control.
        // 2. Otherwise keep the current active hand if it hits something.
        // 3. Otherwise switch to the other hand if it hits something.
        int active = -1;
        if (rising[1] && hits[1].target != TheatreTarget::None)      active = 1;
        else if (rising[0] && hits[0].target != TheatreTarget::None) active = 0;
        else if (hits[m_hand].target != TheatreTarget::None)         active = m_hand;
        else if (hits[1 - m_hand].target != TheatreTarget::None)     active = 1 - m_hand;

        if (active >= 0) {
            m_hand = active;
            out.hand        = active;
            out.target      = hits[active].target;
            out.u           = hits[active].u;
            out.v           = hits[active].v;
            out.hitPos      = hits[active].pos;
            out.triggerDown = m_trigDown[active];
            if (out.target == TheatreTarget::Dock) {
                out.dockButton = theatreDockHitButton(out.u, out.v, dockButtonCount, dockTexW, dockTexH);
                if (out.dockButton >= 0 && rising[active]) out.dockClick = out.dockButton;
            }
        }

        // Hover-change haptic trigger for dock buttons.
        if (out.dockButton != m_lastDockButton) {
            if (out.dockButton >= 0) out.hoverChanged = true;
            m_lastDockButton = out.dockButton;
        }

        // Screen mouse press / drag / release tracking.
        const bool onScreenDown = (active >= 0 && out.target == TheatreTarget::Screen && m_trigDown[active]);
        if (!m_screenHeld && active >= 0 && out.target == TheatreTarget::Screen && rising[active]) {
            m_screenHeld = true;
            out.screenPress = true;
        } else if (m_screenHeld && !onScreenDown) {
            m_screenHeld = false;
            out.screenRelease = true;
        }

        return out;
    }

    int activeHand() const { return m_hand; }
    bool screenHeld() const { return m_screenHeld; }

private:
    int  m_hand = 1;
    bool m_trigDown[2] = { false, false };
    bool m_screenHeld = false;
    int  m_lastDockButton = -1;
};

} // namespace mevr
