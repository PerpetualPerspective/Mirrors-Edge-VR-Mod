#pragma once
#include <cmath>
#include <cstring>
#include <cstdint>

// Free grip: while a hand holds something, the player moves Faith, not the game's climbing
// state machine. Requirements: docs/FREE_GRIP_SPEC.md.
//
// Pure and header-only. Everything that touches the game goes through two callbacks the caller
// supplies:
//   clear(a, b)          - true when the segment a->b crosses no world geometry (FastTrace)
//   clearBox(a, b, ext)  - the same for a box of half-size ext swept from a to b
// so tools/test-free-grip.cpp drives every rule against a fake world with no game running.
//
// Units are Unreal units (1 UU = 1 cm in this game), Z up.
namespace mevr {
namespace grip {

struct V3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    V3() = default;
    V3(float ax, float ay, float az) : x(ax), y(ay), z(az) {}
};
inline V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float len(V3 a) { return std::sqrt(dot(a, a)); }
inline float lenXY(V3 a) { return std::sqrt(a.x * a.x + a.y * a.y); }
inline V3 flatNorm(V3 a)
{
    const float l = lenXY(a);
    return l > 1e-5f ? V3(a.x / l, a.y / l, 0.0f) : V3(0.0f, 0.0f, 0.0f);
}

struct Config {
    bool  enabled            = true;
    // Grabbing
    float closeAt            = 0.55f;   // grip axis above this closes the hand
    float openAt             = 0.35f;   // ...and below this opens it (hysteresis)
    float graceSec           = 0.40f;   // a hand closed just before touching still catches
    float reachUU            = 14.0f;   // the edge must be this close to the hand
    float probeUpUU          = 16.0f;   // a top surface is looked for this far above the hand
    float probeDownUU        = 10.0f;   // ...and this far below it
    float dropMinUU          = 14.0f;   // beyond an edge the surface falls at least this far
    float edgeOffsetUU       = 14.0f;   // how far out from the hand the drop is looked for
    float flatToleranceUU    = 6.0f;    // the top just inside the edge is level within this
    float pipeTouchUU        = 18.0f;
    float pipePalmUU         = 4.0f;    // a hand on a pipe is drawn this far off its surface
    float edgePalmOutUU      = 2.0f;    // a hand on a ledge is drawn this far outside the lip
    float edgePalmUpUU       = -5.5f;   // wrist sits below the top surface so the fingers rest flush on the ledge
    float pipeVolumeMarginUU = 30.0f;   // ...inside a ladder volume grown by this
    // Holding
    float maxStepUU          = 45.0f;   // the body moves at most this per tick (no teleports)
    // Letting go
    float flingWindowSec     = 0.08f;   // body velocity is measured over this
    float flingGain          = 1.6f;    // the throw is scaled up so normal throws feel strong
    float flingMaxUU         = 1400.0f; // ...but never beyond this
    float boostMinUU         = 520.0f;  // with the jump gesture: at least this much forward
    float boostUpMinUU       = 380.0f;  // ...and this much up
    float boostThrowMinUU    = 150.0f;  // a throw slower than this is drift: boost along the view
    float jumpArmSec         = 0.6f;    // jump pressed while holding boosts a release this soon after
    float jumpGestureArmSec  = 0.15f;   // the gesture just before the hands open counts too
    float jumpLateSec        = 0.25f;   // jump or the gesture just AFTER letting go still boosts
    float jumpGestureUpMps   = 1.3f;    // both hands moving up this fast is the jump gesture
    // Going over
    float chestBelowEyeUU    = 45.0f;   // chest height = eye height minus this
    float mantleMarginUU     = 5.0f;    // chest this far above the top -> stand on top
    // ...and the body's centre this far above it. 2026-11-28: on the chest alone the climb fired
    // with the body ~1 m below where it stands ("so much it feels jarring"), and beside a
    // hip-high crate after an 8 UU push. Now the player pushes until the hands are below the
    // hips, and the rest is a short glide (mantleEase), not a jump.
    float mantleBodyAboveUU  = 15.0f;
    float mantleRiseUU       = 8.0f;    // ...once the body has risen this much since the grab
    float mantleEaseUUps     = 350.0f;  // the glide onto the top, this fast...
    float mantleEaseMinSec   = 0.20f;   // ...but never shorter than this
    float mantleEaseMaxSec   = 0.45f;   // ...or longer than this
    float onTopInsetUU       = 10.0f;   // stand this far in from the edge, past the radius
    float mantleMinStepUU    = 25.0f;   // a top must be this far above the feet to climb onto it
    float groundGrabMinUU    = 20.0f;   // on the ground, an edge must be this far above the feet
    float standDepthUU       = 35.0f;   // floor needed in from the edge to stand (a foot + margin)
    float standWidthUU       = 12.0f;   // ...and this far either side of the standing spot
    float standProbeMaxUU    = 120.0f;  // how far in the floor is measured
};

// ---------------------------------------------------------------- move states
// TdPawn.EMovement values used here.
enum Move : int {
    MWalking = 1, MFalling = 2, MGrabbing = 3, MWallRunRight = 4, MWallRunLeft = 5,
    MWallClimbing = 6, MSpringBoard = 7, MVaultOver = 9, MGrabPullUp = 10, MJump = 11,
    MWallRunJump = 12, MGrabJump = 13, MIntoGrab = 14, MCrouch = 15, MSlide = 16,
    MLanding = 20, MClimb = 21, MIntoClimb = 22, MZipLine = 28, MBalance = 29,
    MLedgeWalk = 30, MGrabTransfer = 31, MWallClimb180TurnJump = 50, MSwing = 60,
    MFallingUncontrolled = 72, MSwingJump = 73, MCutscene = 93
};

// The game caught the player (a running jump at a ledge, or onto a pipe): a hand closing here
// takes the hold over.
inline bool gameCaught(int m)
{
    return m == MGrabbing || m == MIntoGrab || m == MClimb || m == MIntoClimb || m == MGrabTransfer;
}

// Wall runs and wall climbs stay the game's, and grabbing during them would break the routes.
inline bool wallRun(int m)
{
    return m == MWallRunRight || m == MWallRunLeft || m == MWallClimbing ||
           m == MWallClimb180TurnJump;
}

// Where a new grip may start. Walking, standing, crouching, any jump or fall, a landing, and
// the game's own catches. Not wall runs, slides, vaults, pull-ups, swings, ziplines, beams,
// ledge walks or cutscenes - those are the game's moves and stay so.
inline bool mayStart(int m)
{
    if (wallRun(m)) return false;
    switch (m) {
    case MWalking: case MFalling: case MJump: case MWallRunJump: case MGrabJump:
    case MCrouch: case MLanding: case MFallingUncontrolled:
        return true;
    default:
        return gameCaught(m);
    }
}

// ---------------------------------------------------------------- probing
// First blocking point along a->b, as a fraction, by bisection over clear(). The segment's start
// must be free. Returns 1 when nothing blocks.
template <class Clear>
float firstHit(Clear&& clear, V3 a, V3 b, int iters = 7)
{
    if (clear(a, b)) return 1.0f;
    float lo = 0.0f, hi = 1.0f;
    const V3 d = b - a;
    for (int i = 0; i < iters; ++i) {
        const float mid = 0.5f * (lo + hi);
        if (clear(a, a + d * mid)) lo = mid; else hi = mid;
    }
    return hi;
}

enum class Kind : int { None = 0, Edge = 1, Pipe = 2, Caught = 3 };

struct Probe {
    bool  ok = false;
    Kind  kind = Kind::None;
    V3    anchor;              // where the hand is pinned (what the body moves against)
    V3    shown;               // where the hand is drawn: on a pipe, resting on its surface
    V3    edge;                // the edge point (Edge only); z is the top surface
    V3    outward;             // horizontal, from the top surface toward the drop (Edge only)
    bool  hasTop = false;      // something to stand on once over it
    const char* why = "";
    int   traces = 0;          // how many clear() calls it took
};

// Is there a surface directly under x within [top - dropMin, top + 8]?
template <class Clear>
bool surfaceAt(Clear&& clear, float x, float y, float topZ, const Config& c)
{
    return !clear(V3(x, y, topZ + 8.0f), V3(x, y, topZ - c.dropMinUU));
}

// An edge a hand could curl over, near the hand: a top surface at or just above the hand, a
// drop of at least dropMinUU beyond it, and a face under the edge. Bars and horizontal pipes are
// edges with a drop on both sides. `head` is the eye position, used to require the space above
// the hand to be reachable and to pick the near side of a thin edge.
template <class Clear>
Probe probeEdge(Clear&& clearIn, V3 hand, V3 head, const Config& c)
{
    Probe p;
    int n = 0;
    auto clear = [&](V3 a, V3 b) { ++n; return clearIn(a, b); };
    const V3 up(0.0f, 0.0f, 1.0f);
    const V3 handAbove = hand + up * c.probeUpUU;
    if (!clear(head, handAbove)) { p.why = "no clear space above the hand"; p.traces = n; return p; }
    // The column the top is looked for in: over the hand, or - for a hand gripping the lip from
    // in front - a few UU further on, away from the head.
    const V3 fwd = flatNorm(hand - head);
    float topZ = 0.0f;
    bool found = false;
    V3 col = hand;
    const int columns = 1 + (int)(c.reachUU / 5.0f);
    for (int i = 0; i < columns && !found; ++i) {
        const V3 at = hand + fwd * (5.0f * (float)i);
        const V3 above = at + up * c.probeUpUU;
        if (i > 0 && !clear(handAbove, above)) break;          // a wall rises in between
        const float t = firstHit(clear, above, at - up * c.probeDownUU);
        if (t >= 1.0f) continue;
        if (t <= 0.02f) { p.why = "hand is inside geometry"; p.traces = n; return p; }
        topZ = above.z - t * (c.probeUpUU + c.probeDownUU);
        col = at;
        found = true;
    }
    if (!found) { p.why = "nothing under the hand"; p.traces = n; return p; }

    // The drop: eight directions around the hand at the top's height.
    static const float k = 0.70710678f;
    const V3 dirs[8] = { {1,0,0}, {k,k,0}, {0,1,0}, {-k,k,0}, {-1,0,0}, {-k,-k,0}, {0,-1,0}, {k,-k,0} };
    V3 sum(0, 0, 0);
    int drops = 0;
    bool dropAt[8] = {};
    const V3 handTop(col.x, col.y, topZ + 8.0f);
    for (int i = 0; i < 8; ++i) {
        const V3 out = handTop + dirs[i] * c.edgeOffsetUU;
        if (!clear(handTop, out)) continue;               // something rises there: not a drop
        if (surfaceAt(clear, out.x, out.y, topZ, c)) continue;
        dropAt[i] = true; ++drops; sum = sum + dirs[i];
    }
    if (drops == 0) { p.why = "level surface with no drop near the hand"; p.traces = n; return p; }

    V3 outward = flatNorm(sum);
    if (lenXY(sum) < 0.35f) {
        // Drops on opposite sides (a bar, a wall top): take the side facing the player.
        const V3 toHead = flatNorm(head - col);
        float best = -2.0f;
        for (int i = 0; i < 8; ++i)
            if (dropAt[i] && dot(dirs[i], toHead) > best) { best = dot(dirs[i], toHead); outward = dirs[i]; }
    }

    // Refine the edge along `outward`: inside has a surface, outside does not.
    float lo = 0.0f, hi = c.edgeOffsetUU;
    if (!surfaceAt(clear, col.x, col.y, topZ, c)) {
        // The hand itself is just past the edge (gripping the lip from in front): search inward.
        lo = -c.edgeOffsetUU; hi = 0.0f;
        if (!surfaceAt(clear, col.x + outward.x * lo, col.y + outward.y * lo, topZ, c)) {
            p.why = "no top surface beside the hand"; p.traces = n; return p;
        }
    }
    for (int i = 0; i < 6; ++i) {
        const float mid = 0.5f * (lo + hi);
        if (surfaceAt(clear, col.x + outward.x * mid, col.y + outward.y * mid, topZ, c)) lo = mid; else hi = mid;
    }
    const float e = lo;
    const V3 edge(col.x + outward.x * e, col.y + outward.y * e, topZ);

    // Level just inside the edge (not a steep roof slope).
    // 2 UU in, so a bar a few UU thick still counts.
    const V3 inner = edge - outward * 2.0f;
    const float tIn = firstHit(clear, V3(inner.x, inner.y, topZ + c.flatToleranceUU + 2.0f),
                               V3(inner.x, inner.y, topZ - c.flatToleranceUU - 2.0f), 5);
    if (tIn >= 1.0f) { p.why = "top falls away steeply inside the edge"; p.traces = n; return p; }
    // ...and not rising steeply just behind it (a roof slope, not a lip). Nothing there at all is
    // fine: that is a bar or a thin wall top.
    const V3 behind = edge - outward * 6.0f;
    if (!clear(V3(behind.x, behind.y, topZ + c.flatToleranceUU), V3(behind.x, behind.y, topZ + 30.0f))) {
        p.why = "top rises steeply behind the edge"; p.traces = n; return p;
    }

    // A face under the edge: a horizontal line from just outside, inward, 3 UU below the top
    // (shallow enough to meet a thin bar).
    const V3 faceOut = edge + outward * 4.0f - up * 3.0f;
    const V3 faceIn  = edge - outward * 6.0f - up * 3.0f;
    if (clear(faceOut, faceIn)) { p.why = "no face under the edge"; p.traces = n; return p; }

    const V3 d = edge - hand;
    if (len(d) > c.reachUU) { p.why = "edge is out of the hand's reach"; p.traces = n; return p; }

    p.ok = true;
    p.kind = Kind::Edge;
    p.edge = edge;
    p.outward = outward;
    p.hasTop = true;
    // Anchor stays where the hand closed (clamped to the top) so the body never jerks on grab,
    // while the visual hand magnets onto the physical ledge lip instead of floating in air.
    p.anchor = hand;
    if (p.anchor.z > topZ) p.anchor.z = topZ;
    p.shown = edge + outward * c.edgePalmOutUU + V3(0.0f, 0.0f, c.edgePalmUpUU);
    p.why = drops >= 6 ? "bar or rail" : "edge";
    p.traces = n;
    return p;
}

struct Box { V3 origin, extent; };

// The pipe surface nearest the hand, and its outward normal: where a palm on the pipe rests.
// 2026-11-28: "my hands go through it when grabbing" - the hand was drawn at the controller,
// whose grip point is usually inside the pipe. Outside the pipe: the nearest hit tracing out from
// the hand (normal back toward the hand). Inside it: traces start in solid and see nothing, so
// trace back in from outside; the nearest way out is the surface, normal along it.
// If `pipeOrigin` is non-null, only hits within `maxRadFromOrigin` horizontally of `pipeOrigin`
// are accepted so a wall behind/beside the pipe is never mistaken for the pipe surface.
template <class Clear>
bool pipeSurface(Clear&& clear, V3 hand, const Config& c, V3* surface, V3* normal, int* traces,
                 const V3* pipeOrigin = nullptr, float maxRadFromOrigin = 18.0f)
{
    const float R = c.pipeTouchUU;
    // Largest fraction s of a->b that is clear, to 1/256.
    auto firstHit = [&](V3 a, V3 b) {
        float lo = 0.0f, hi = 1.0f;
        for (int k = 0; k < 8; ++k) {
            const float m = 0.5f * (lo + hi);
            ++*traces;
            if (clear(a, a + (b - a) * m)) lo = m; else hi = m;
        }
        return lo;
    };
    float best = 1e9f;
    for (int pass = 0; pass < 2 && best > 1e8f; ++pass) {
        for (int i = 0; i < 16; ++i) {
            const float a = i * 0.39269908f;
            const V3 d(std::cos(a), std::sin(a), 0.0f), out = hand + d * R;
            ++*traces;
            if (pass == 0) {
                if (clear(hand, out)) continue;
                const float t = firstHit(hand, out) * R;
                const V3 s = hand + d * t;
                if (pipeOrigin && lenXY(s - *pipeOrigin) > maxRadFromOrigin) continue;
                if (t < best) { best = t; *surface = s; *normal = d * -1.0f; }
            } else {
                if (clear(out, hand)) continue;
                const float x = firstHit(out, hand) * R;
                const float inside = R - x;
                const V3 s = out - d * x;
                if (pipeOrigin && lenXY(s - *pipeOrigin) > maxRadFromOrigin) continue;
                if (inside < best) { best = inside; *surface = s; *normal = d; }
            }
        }
    }
    return best < 1e8f;
}

// Magnet point on the physical pipe/ladder surface facing the player when FastTrace passes
// through a non-colliding red pipe or between ladder rungs.
inline V3 pipeCylinderMagnet(V3 hand, V3 head, V3 origin, float palmUU)
{
    float nx = hand.x - origin.x;
    float ny = hand.y - origin.y;
    float nl = std::sqrt(nx * nx + ny * ny);
    if (nl < 1.0f) {
        nx = head.x - origin.x;
        ny = head.y - origin.y;
        nl = std::sqrt(nx * nx + ny * ny);
    }
    if (nl > 1e-4f) {
        nx /= nl; ny /= nl;
        const float r = 6.0f + palmUU;
        return V3(origin.x + nx * r, origin.y + ny * r, hand.z);
    }
    return hand;
}

// A vertical pipe or ladder: the hand must be close to the physical pipe/ladder itself (never
// grabbing blank air or a wall behind it), with clear line of sight from the head. The visual
// hand always magnets onto the pipe/ladder's physical surface.
template <class Clear>
Probe probePipe(Clear&& clearIn, V3 hand, V3 head, const Box* volumes, int count, const Config& c)
{
    Probe p;
    int n = 0;
    auto clear = [&](V3 a, V3 b) { ++n; return clearIn(a, b); };
    // Pick the closest ladder volume whose bounds (plus margin) contain the hand.
    int hitVol = -1;
    float bestVolDxy = 1e9f;
    for (int i = 0; i < count; ++i) {
        const Box& b = volumes[i];
        const float m = c.pipeVolumeMarginUU;
        const bool inBox = std::fabs(hand.x - b.origin.x) <= b.extent.x + m &&
                           std::fabs(hand.y - b.origin.y) <= b.extent.y + m &&
                           std::fabs(hand.z - b.origin.z) <= b.extent.z + m;
        if (!inBox) continue;
        const float dxy = lenXY(hand - b.origin);
        if (dxy < bestVolDxy) { bestVolDxy = dxy; hitVol = i; }
    }
    if (hitVol < 0) { p.why = "not at a pipe"; return p; }
    const Box& b = volumes[hitVol];
    // Hand must be within magnet reach of the actual pipe/ladder centerline (not in blank air
    // or against a wall 30-70 cm away inside the oversized ladder volume).
    const float maxGrabDxy = c.pipeTouchUU;
    if (bestVolDxy > maxGrabDxy) {
        p.why = "pipe out of reach";
        p.traces = n;
        return p;
    }
    // Line of sight to just short of the hand: a hand closed round the pipe is inside it, and the
    // line to the hand itself would always hit the very pipe being held.
    {
        const V3 toHand = hand - head;
        const float d = len(toHand);
        const V3 nearHand = d > c.pipeTouchUU ? hand - toHand * (c.pipeTouchUU / d) : head;
        if (!clear(head, nearHand)) { p.why = "hand is behind geometry"; p.traces = n; return p; }
    }
    // First look for real physical pipe/ladder geometry near the pipe centerline (ignoring any
    // wall behind or beside the pipe).
    V3 s, nrm;
    if (pipeSurface(clearIn, hand, c, &s, &nrm, &n, &b.origin, 18.0f)) {
        p.ok = true; p.kind = Kind::Pipe; p.anchor = hand; p.why = "pipe";
        p.shown = s + nrm * c.pipePalmUU;
        p.traces = n;
        return p;
    }
    // Non-colliding red pipes and open-rung ladders: FastTrace passes straight through the visual
    // pipe or between ladder rungs. Since the hand is within magnet reach of the centerline with
    // clear line of sight, accept the grab and magnet the hand onto the pipe/ladder surface.
    p.ok = true; p.kind = Kind::Pipe; p.anchor = hand; p.why = "pipe/ladder volume";
    p.shown = pipeCylinderMagnet(hand, head, b.origin, c.pipePalmUU);
    p.traces = n;
    return p;
}

// Everything a closing hand can catch, in order: an edge, a pipe, and - while the game has
// already caught the player on a ledge or pipe - the hand where it is, since the game says a hold
// is there. The edge probe gets twice the reach in that case: the game's pose puts the real hand
// further from the lip than a hand reaching for it would be.
template <class Clear>
Probe probeAny(Clear&& clear, V3 hand, V3 head, int move, const Box* volumes, int count, const Config& c)
{
    Config ce = c;
    if (gameCaught(move)) ce.reachUU = c.reachUU * 2.0f;
    Probe e = probeEdge(clear, hand, head, ce);
    if (e.ok) return e;
    Probe p = probePipe(clear, hand, head, volumes, count, c);
    p.traces += e.traces;
    if (p.ok) return p;
    if (gameCaught(move) == false && std::strcmp(p.why, "not at a pipe") != 0) return p;  // at a pipe: say why not
    if (gameCaught(move)) {
        Probe k;
        k.ok = true; k.kind = Kind::Caught; k.anchor = hand; k.shown = hand; k.traces = p.traces;
        k.why = "the game caught the player here";
        if (move == MClimb || move == MIntoClimb) {
            int nearVol = -1;
            float bestD = 1e9f;
            for (int i = 0; i < count; ++i) {
                const float d = lenXY(hand - volumes[i].origin);
                if (d < bestD && std::fabs(hand.z - volumes[i].origin.z) <= volumes[i].extent.z + c.pipeVolumeMarginUU) {
                    bestD = d; nearVol = i;
                }
            }
            V3 s, nrm;
            int sn = 0;
            if (pipeSurface(clear, hand, c, &s, &nrm, &sn, nearVol >= 0 ? &volumes[nearVol].origin : nullptr, 18.0f)) {
                k.shown = s + nrm * c.pipePalmUU;
                k.kind = Kind::Pipe;
            } else if (nearVol >= 0) {
                k.shown = pipeCylinderMagnet(hand, head, volumes[nearVol].origin, c.pipePalmUU);
                k.kind = Kind::Pipe;
            }
            k.traces += sn;
        }
        return k;
    }
    e.traces = p.traces;
    return e;
}

// ---------------------------------------------------------------- holding
struct HandIn {
    bool  tracked = false;
    float grip = 0.0f;       // 0..1
    V3    handRel;           // hand minus pawn location, world axes, sampled together
    V3    handWorld;
};

struct HandHold {
    bool  closed = false;     // the grip button, with hysteresis
    bool  holding = false;
    float graceLeft = 0.0f;   // seconds still allowed to catch after closing
    bool  needReopen = false; // after a mantle: open the hand before it can grab again
    Kind  kind = Kind::None;
    V3    anchor, shown;
    V3    edge, outward;
    bool  hasTop = false;
    V3    lastRel;            // kept so an untracked hand still holds
};

// Updates a hand's closed state. Returns +1 on close, -1 on open, 0 otherwise.
inline int updateClosed(HandHold& h, float grip, const Config& c)
{
    if (!h.closed && grip >= c.closeAt) { h.closed = true; return 1; }
    if (h.closed && grip <= c.openAt) { h.closed = false; return -1; }
    return 0;
}

// Where the pawn has to be for every holding hand to sit on its anchor: anchor minus the hand's
// offset from the pawn, averaged over the holding hands. False when nothing is held.
inline bool bodyTarget(const HandHold h[2], const HandIn in[2], V3* target)
{
    V3 sum(0, 0, 0);
    int k = 0;
    for (int i = 0; i < 2; ++i) {
        if (!h[i].holding) continue;
        const V3 rel = in[i].tracked ? in[i].handRel : h[i].lastRel;
        sum = sum + (h[i].anchor - rel);
        ++k;
    }
    if (!k) return false;
    *target = sum * (1.0f / (float)k);
    return true;
}

// One swept move of the pawn's box from `from` by `step`, stopping at geometry and sliding along
// it axis by axis. The step is first limited to maxStepUU.
template <class ClearBox>
V3 sweepMove(ClearBox&& clearBox, V3 from, V3 step, V3 extent, const Config& c)
{
    const float l = len(step);
    if (l > c.maxStepUU) step = step * (c.maxStepUU / l);
    if (l < 1e-4f) return from;
    if (clearBox(from, from + step, extent)) return from + step;
    V3 at = from;
    const V3 axes[3] = { V3(step.x, 0, 0), V3(0, step.y, 0), V3(0, 0, step.z) };
    for (const V3& a : axes) {
        if (len(a) < 1e-4f) continue;
        if (clearBox(at, at + a, extent)) { at = at + a; continue; }
        float lo = 0.0f, hi = 1.0f;
        for (int i = 0; i < 6; ++i) {
            const float mid = 0.5f * (lo + hi);
            if (clearBox(at, at + a * mid, extent)) lo = mid; else hi = mid;
        }
        at = at + a * lo;
    }
    return at;
}

// ---------------------------------------------------------------- letting go
// Body velocity over a short window, from the pawn positions the solver produced.
struct VelocityWindow {
    static const int N = 16;
    V3    pos[N];
    float t[N] = {};
    int   count = 0, head = 0;
    void reset() { count = 0; head = 0; }
    void push(V3 p, float now)
    {
        pos[head] = p; t[head] = now;
        head = (head + 1) % N;
        if (count < N) ++count;
    }
    V3 velocity(float window) const
    {
        if (count < 2) return V3(0, 0, 0);
        const int last = (head + N - 1) % N;
        int first = last;
        for (int i = 1; i < count; ++i) {
            const int j = (last + N - i) % N;
            first = j;
            if (t[last] - t[j] >= window) break;
        }
        const float dt = t[last] - t[first];
        if (dt < 1e-4f) return V3(0, 0, 0);
        return (pos[last] - pos[first]) * (1.0f / dt);
    }
};

// The launch when the last hand opens: the body's own motion scaled up, with a floor when the
// player does the jump gesture as they let go, along the way they look.
inline V3 launchVelocity(V3 bodyVel, bool jumpGesture, V3 viewForward, const Config& c)
{
    V3 v = bodyVel * c.flingGain;
    float l = len(v);
    if (l > c.flingMaxUU) { v = v * (c.flingMaxUU / l); l = c.flingMaxUU; }
    if (jumpGesture) {
        V3 h(v.x, v.y, 0.0f);
        const float hl = lenXY(h);
        if (hl < c.boostMinUU) {
            V3 dir = hl > c.boostThrowMinUU ? flatNorm(h) : flatNorm(viewForward);
            if (lenXY(dir) < 0.5f) dir = V3(1, 0, 0);
            v.x = dir.x * c.boostMinUU; v.y = dir.y * c.boostMinUU;
        }
        if (v.z < c.boostUpMinUU) v.z = c.boostUpMinUU;
    }
    return v;
}

// ---------------------------------------------------------------- the jump boost's timing
// The jump button (or gesture) and opening the hands are two actions a person does in either
// order and not on the same frame. So a press while holding arms the boost for the release that
// follows, and if the hands open first, a press or gesture shortly after still boosts once:
// late() then answers the velocity to ADD, so gravity's effect since the release is kept.
struct JumpIntent {
    float armedUntil = -1e9f;
    float releasedAt = -1e9f;
    bool  lateOpen   = false;
    V3    releaseThrow, releaseView;

    void reset() { *this = JumpIntent(); }
    // While holding: a press (window c.jumpArmSec) or the gesture (c.jumpGestureArmSec).
    void ask(float t, float window) { if (t + window > armedUntil) armedUntil = t + window; }
    // The last hand opened: the launch velocity, boosted if armed.
    V3 release(float t, V3 throwVel, V3 view, const Config& c, bool* boosted) {
        const bool b = t <= armedUntil;
        if (boosted) *boosted = b;
        armedUntil = -1e9f;
        releasedAt = t; releaseThrow = throwVel; releaseView = view;
        lateOpen = !b;
        return launchVelocity(throwVel, b, view, c);
    }
    // After letting go: true once, with the velocity to add, if asked inside c.jumpLateSec.
    bool late(float t, bool asked, const Config& c, V3* add) {
        if (!lateOpen) return false;
        if (t - releasedAt > c.jumpLateSec) { lateOpen = false; return false; }
        if (!asked) return false;
        lateOpen = false;
        if (add) *add = launchVelocity(releaseThrow, true, releaseView, c) -
                        launchVelocity(releaseThrow, false, releaseView, c);
        return true;
    }
    void cancelLate() { lateOpen = false; }
};

// ---------------------------------------------------------------- going over
struct Mantle {
    bool ok = false;
    int  hand = -1;
    V3   standAt;   // pawn location standing on top
};

// Once the chest clears a held top (and the body has risen since the grab, so a hip-height grab
// does not throw the player over before they push), stand on top, in from the edge.
// feetZ: the body's feet. A top at or below them (a vent's own floor lip, the roof you are
// lowering yourself off) is not something to climb onto - mantling there snaps the player back
// to where they stand (2026-11-28, "stuck in the vent").
inline Mantle mantleCheck(const HandHold h[2], float eyeZ, float bodyZ, float riseSinceGrab, float feetZ,
                          float radius, float halfHeight, const Config& c)
{
    Mantle m;
    if (riseSinceGrab < c.mantleRiseUU) return m;
    const float chest = eyeZ - c.chestBelowEyeUU;
    float best = 1e9f;
    for (int i = 0; i < 2; ++i) {
        if (!h[i].holding || !h[i].hasTop) continue;
        if (h[i].edge.z < feetZ + c.mantleMinStepUU) continue;
        if (chest < h[i].edge.z + c.mantleMarginUU) continue;
        if (bodyZ < h[i].edge.z + c.mantleBodyAboveUU) continue;
        if (h[i].edge.z < best) {
            best = h[i].edge.z;
            m.ok = true; m.hand = i;
            m.standAt = h[i].edge - h[i].outward * (radius + c.onTopInsetUU);
            m.standAt.z = h[i].edge.z + halfHeight + 2.0f;
        }
    }
    return m;
}

// The glide from where the push ended to the stand spot: up first, then in over the top, eased
// at both ends. The corner is at the stand height, so the body never cuts through the lip.
inline V3 mantleEaseCorner(V3 from, V3 to) { return V3(from.x, from.y, to.z > from.z ? to.z : from.z); }

inline float mantleEaseSeconds(V3 from, V3 to, const Config& c)
{
    const V3 k = mantleEaseCorner(from, to);
    const float d = len(k - from) + len(to - k);
    float t = d / (c.mantleEaseUUps > 1.0f ? c.mantleEaseUUps : 1.0f);
    if (t < c.mantleEaseMinSec) t = c.mantleEaseMinSec;
    if (t > c.mantleEaseMaxSec) t = c.mantleEaseMaxSec;
    return t;
}

inline V3 mantleEasePoint(V3 from, V3 to, float u)
{
    if (u <= 0.0f) return from;
    if (u >= 1.0f) return to;
    const float s = u * u * (3.0f - 2.0f * u);           // smoothstep
    const V3 k = mantleEaseCorner(from, to);
    const float a = len(k - from), b = len(to - k), d = a + b;
    if (d < 1e-3f) return to;
    const float along = s * d;
    if (along <= a) return a > 1e-3f ? from + (k - from) * (along / a) : k;
    return k + (to - k) * ((along - a) / (b > 1e-3f ? b : 1.0f));
}

// ---------------------------------------------------------------- where to stand on top
// Only somewhere a person could really stand (2026-11-28: a hanging ledge "should only be
// hangable"): floor continuously in from the lip for c.standDepthUU, a foot's width either side,
// nothing between the lip and the spot, and the pawn's whole cylinder fitting there - standing,
// or failing that crouched (a vent).
struct StandSpot {
    bool ok = false;
    bool crouch = false;
    V3   at;                 // pawn location
    float depth = 0.0f;      // floor measured in from the lip
    const char* why = "";
};

template <class Clear, class ClearBox>
inline StandSpot findStandSpot(Clear clear, ClearBox clearBox, V3 edge, V3 outward, float radius,
                               float standHalf, float crouchHalf, const Config& c)
{
    StandSpot s;
    const V3 in = flatNorm(V3(-outward.x, -outward.y, 0.0f));
    if (lenXY(in) < 0.5f) { s.why = "no direction onto the top"; return s; }
    const V3 side(-in.y, in.x, 0.0f);
    const float top = edge.z;
    // Floor at the top's height with open air just above it - a wall behind a ledge is solid at
    // that height too, and must not count as floor.
    auto onTop = [&](V3 p) {
        return clear(V3(p.x, p.y, top + 40.0f), V3(p.x, p.y, top + 7.0f)) &&
               !clear(V3(p.x, p.y, top + 6.0f), V3(p.x, p.y, top - 6.0f));
    };
    float depth = 0.0f;
    for (float d = 3.0f; d <= c.standProbeMaxUU; d += 4.0f) {
        if (!onTop(edge + in * d)) break;
        depth = d;
    }
    s.depth = depth;
    if (depth < c.standDepthUU) { s.why = "too narrow to stand on"; return s; }
    float centre = radius + c.onTopInsetUU;
    if (centre > 0.5f * depth + 5.0f) centre = 0.5f * depth + 5.0f;
    const V3 lip = edge + in * 2.0f;
    for (float shift = 0.0f; shift <= 24.0f && centre + shift <= depth; shift += 12.0f) {
        const V3 p = edge + in * (centre + shift);
        if (!onTop(p + side * c.standWidthUU) || !onTop(p - side * c.standWidthUU)) {
            s.why = "too narrow to stand on (sideways)";
            continue;
        }
        if (!clear(V3(lip.x, lip.y, top + 12.0f), V3(p.x, p.y, top + 12.0f))) {
            s.why = "something between the edge and the spot";
            continue;
        }
        const V3 stand(p.x, p.y, top + standHalf + 2.0f);
        if (clearBox(stand + V3(0, 0, 4.0f), stand, V3(radius * 0.9f, radius * 0.9f, standHalf * 0.95f))) {
            s.ok = true; s.at = stand; s.why = "standing";
            return s;
        }
        const V3 crouch(p.x, p.y, top + crouchHalf + 2.0f);
        if (crouchHalf > 0.0f &&
            clearBox(crouch + V3(0, 0, 4.0f), crouch, V3(radius * 0.9f, radius * 0.9f, crouchHalf * 0.95f))) {
            s.ok = true; s.crouch = true; s.at = crouch; s.why = "crouched";
            return s;
        }
        s.why = "no room to stand or crouch there";
    }
    return s;
}

// On the ground (walking, crouched, sliding, landing) an edge at the feet is the floor you are on
// - a vent's lip, a roof edge - and grabbing it pins a player who only meant to move.
inline bool groundedMove(int move) { return move == MWalking || move == MCrouch || move == 16 || move == MLanding; }
inline bool edgeAtFeet(int move, float edgeZ, float feetZ, const Config& c)
{
    return groundedMove(move) && edgeZ < feetZ + c.groundGrabMinUU;
}

// ---------------------------------------------------------------- the per-hand step
enum class Event : int { None = 0, Grabbed, Released, Missed };

// Starts or ends one hand's grip from its closed state. `probe` runs the world probes and is only
// called while the hand is closed, not holding, and allowed to catch.
template <class ProbeFn>
Event stepHand(HandHold& h, const HandIn& in, int move, float dt, const Config& c, ProbeFn&& probe,
               Probe* result = nullptr)
{
    const int edge = updateClosed(h, in.grip, c);
    if (edge < 0) {
        h.needReopen = false;
        h.graceLeft = 0.0f;
        if (h.holding) { h.holding = false; h.kind = Kind::None; return Event::Released; }
        return Event::None;
    }
    if (edge > 0) h.graceLeft = c.graceSec;
    if (h.holding) {
        if (in.tracked) h.lastRel = in.handRel;
        return Event::None;
    }
    // A hand already closed when the game catches the player (reaching with the grip held) has no
    // closing moment to start from, so a caught state lets any closed hand take the hold.
    const bool caught = gameCaught(move);
    if (!h.closed || h.needReopen || (h.graceLeft <= 0.0f && !caught) || !in.tracked || !c.enabled) {
        h.graceLeft -= dt;
        return Event::None;
    }
    h.graceLeft -= dt;
    if (!mayStart(move)) return Event::None;
    Probe p = probe(in);
    if (result) *result = p;
    if (!p.ok) return h.graceLeft <= 0.0f ? Event::Missed : Event::None;
    h.holding = true;
    h.kind = p.kind;
    h.anchor = p.anchor;
    h.shown = p.shown;
    h.edge = p.edge;
    h.outward = p.outward;
    h.hasTop = p.hasTop;
    h.lastRel = in.handRel;
    return Event::Grabbed;
}

} // namespace grip
} // namespace mevr
