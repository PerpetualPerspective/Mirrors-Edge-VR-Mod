// ViewAnchor (docs/BODY_ANCHORED_VIEW_SPEC.md): pure-math helpers for placing the VR view
// from Faith's collision capsule instead of the animated CameraJoint bone, pinning
// CameraJoint inside a smooth vertical band around standing eye height, and building a
// direct OpenXR world->clip eye matrix without Euler angles or game-camera undo-patches.
//
// Pure and header-only so tools/test-view-anchor.cpp can drive it directly.
#pragma once

#include <cmath>

namespace mevr {

// Smooth vertical saturation band around standing eye height (UU).
// Identity inside [-30, +8], continuous with slope 1 at both edges,
// saturating to at most +14 UU above and -36 UU below standing.
inline float EyeBandAllowed(float off)
{
    const float hi = 8.0f, lo = -30.0f, soft = 6.0f;
    if (off > hi) return hi + soft * tanhf((off - hi) / soft);
    if (off < lo) return lo - soft * tanhf((lo - off) / soft);
    return off;
}

// Compute the world-Z view target for body-anchored mode.
// On crouch (move states 15 Crouch, 63 MeleeCrouch), keep the target at standing eye height
// over the feet so the player's real head provides the crouch. Returns false if crouching
// before the collision cylinder is known (caller falls back to legacy).
// For all other states (standing, slide, air, etc.), track pawnZ + up directly.
inline bool AnchorTargetZ(int st, float pawnZ, float halfH, bool haveCyl,
                          float halfStand, float up, float* outZ)
{
    if (!outZ) return false;
    if (st == 15 || st == 63) {
        if (haveCyl && halfStand > 0.0f && halfH > 0.0f) {
            *outZ = (pawnZ - halfH) + halfStand + up;
            return true;
        }
        return false;
    }
    *outZ = pawnZ + up;
    return true;
}

// Advance linear blend weight w in [0, 1] toward 1 (wantBody) or 0 (legacy) by at most step.
inline float AnchorBlendStep(float w, bool wantBody, float step)
{
    if (!(step > 0.0f)) step = 0.0f;
    const float target = wantBody ? 1.0f : 0.0f;
    float d = target - w;
    if (d > step) d = step;
    if (d < -step) d = -step;
    float next = w + d;
    if (next < 0.0f) next = 0.0f;
    if (next > 1.0f) next = 1.0f;
    return next;
}

// Cubic smoothstep on [0, 1].
inline float Smoothstep01(float w)
{
    if (w <= 0.0f) return 0.0f;
    if (w >= 1.0f) return 1.0f;
    return w * w * (3.0f - 2.0f * w);
}

// Convert a world-space vertical delta (0, 0, dz) into mesh-space translation delta for a
// UE3 row-vector LocalToWorld matrix L = s * Q (uniform scale s, orthogonal rotation Q),
// where L^-1 = L^T / s^2.
inline void WorldDzToMeshDelta(const float L[4][4], float dz, float out[3])
{
    const float s2 = L[0][0] * L[0][0] + L[0][1] * L[0][1] + L[0][2] * L[0][2];
    if (!(s2 > 1e-8f) || !std::isfinite(s2) || !std::isfinite(dz)) {
        out[0] = out[1] = out[2] = 0.0f;
        return;
    }
    const float invS2 = dz / s2;
    out[0] = invS2 * L[0][2];
    out[1] = invS2 * L[1][2];
    out[2] = invS2 * L[2][2];
}

// Extract UE3's exact perspective depth-buffer mapping (l3, A, B) from a row-vector world->clip
// matrix M (M[r*4 + c]) without assuming near/far planes or standard vs reversed-Z:
//   clip.w = ((v - E) . F) * l3
//   clip.z = ((v - E) . F) * A + B
inline bool ExtractProjectionDepth(const float M[16], float* outL3, float* outA, float* outB)
{
    if (!outL3 || !outA || !outB) return false;
    const float c3x = M[3], c3y = M[7], c3z = M[11];
    const float l3 = sqrtf(c3x * c3x + c3y * c3y + c3z * c3z);
    if (!(l3 > 1e-6f) || !std::isfinite(l3)) return false;
    const float fx = c3x / l3, fy = c3y / l3, fz = c3z / l3;
    const float A = M[2] * fx + M[6] * fy + M[10] * fz;
    const float B = M[14] - A * (M[15] / l3);
    if (!std::isfinite(A) || !std::isfinite(B)) return false;
    *outL3 = l3;
    *outA = A;
    *outB = B;
    return true;
}

// Map an OpenXR room-space vector (right +X, up +Y, back +Z) scaled by worldScale into UE3
// world space (forward +X, right +Y, up +Z) rotated by worldYawRad (+ turns right around +Z).
inline void XrRoomOffsetToUE(const float roomOffM[3], float worldScale, float worldYawRad, float outUE[3])
{
    const float tx = -roomOffM[2] * worldScale;
    const float ty =  roomOffM[0] * worldScale;
    const float tz =  roomOffM[1] * worldScale;
    const float cy = cosf(worldYawRad), sy = sinf(worldYawRad);
    outUE[0] = tx * cy - ty * sy;
    outUE[1] = tx * sy + ty * cy;
    outUE[2] = tz;
}

// Exact horizontal inverse of XrRoomOffsetToUE: converts a UE3 world XY displacement (UU)
// back into OpenXR room-space XZ metres using the same worldScale and worldYawRad.
inline void UEWorldDeltaToXrRoom(const float dUE[2], float worldScale, float worldYawRad, float outRoomXZ[2])
{
    if (!(worldScale > 1e-6f)) { outRoomXZ[0] = 0.0f; outRoomXZ[1] = 0.0f; return; }
    const float cy = cosf(worldYawRad), sy = sinf(worldYawRad);
    const float tx = ( dUE[0] * cy + dUE[1] * sy) / worldScale;
    const float ty = (-dUE[0] * sy + dUE[1] * cy) / worldScale;
    outRoomXZ[0] =  ty;
    outRoomXZ[1] = -tx;
}

// Convert an OpenXR eye/head orientation quaternion (x, y, z, w) plus worldYawRad into an
// orthonormal UE3 world-space camera basis (right R, up U, forward F). No Euler angles,
// so there is no gimbal-lock singularity at +-90 deg pitch.
inline void XrQuatToUEBasis(const float q[4], float worldYawRad,
                            float outR[3], float outU[3], float outF[3])
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float xrR[3] = {
        1.0f - 2.0f * (y * y + z * z),
        2.0f * (x * y + w * z),
        2.0f * (x * z - w * y)
    };
    const float xrU[3] = {
        2.0f * (x * y - w * z),
        1.0f - 2.0f * (x * x + z * z),
        2.0f * (y * z + w * x)
    };
    const float xrF[3] = {
        -2.0f * (x * z + w * y),
        -2.0f * (y * z - w * x),
        -(1.0f - 2.0f * (x * x + y * y))
    };
    XrRoomOffsetToUE(xrR, 1.0f, worldYawRad, outR);
    XrRoomOffsetToUE(xrU, 1.0f, worldYawRad, outU);
    XrRoomOffsetToUE(xrF, 1.0f, worldYawRad, outF);
}

// Build a row-vector UE3 world->clip matrix from an explicit UE3 camera origin and orthonormal
// right/up/forward basis (R, U, F), projection tangents, and UE3's extracted depth constants.
inline bool BuildDirectEyeMatrixFromBasis(const float eyePosUE[3],
                                          const float R[3], const float U[3], const float F[3],
                                          float tanHalfFovX, float tanHalfFovY,
                                          float l3, float projA, float projB, float outM[16])
{
    if (!(tanHalfFovX > 1e-6f) || !(tanHalfFovY > 1e-6f) || !(l3 > 1e-6f)) return false;
    const float sx = l3 / tanHalfFovX;
    const float sy = l3 / tanHalfFovY;
    const float eR = eyePosUE[0] * R[0] + eyePosUE[1] * R[1] + eyePosUE[2] * R[2];
    const float eU = eyePosUE[0] * U[0] + eyePosUE[1] * U[1] + eyePosUE[2] * U[2];
    const float eF = eyePosUE[0] * F[0] + eyePosUE[1] * F[1] + eyePosUE[2] * F[2];

    outM[0]  = R[0] * sx;  outM[1]  = U[0] * sy;  outM[2]  = F[0] * projA;  outM[3]  = F[0] * l3;
    outM[4]  = R[1] * sx;  outM[5]  = U[1] * sy;  outM[6]  = F[1] * projA;  outM[7]  = F[1] * l3;
    outM[8]  = R[2] * sx;  outM[9]  = U[2] * sy;  outM[10] = F[2] * projA;  outM[11] = F[2] * l3;
    outM[12] = -eR * sx;   outM[13] = -eU * sy;   outM[14] = -eF * projA + projB; outM[15] = -eF * l3;
    return true;
}

// Build a row-vector UE3 world->clip matrix directly from an OpenXR eye pose (eyePosUE, qEyeXR)
// and UE3's extracted depth mapping (l3, projA, projB). Completely bypasses the game camera's
// position and orientation (no CameraJoint, TdSwanNeck, or Euler undo-patches).
inline bool BuildDirectEyeMatrix(const float eyePosUE[3], const float qEyeXR[4],
                                 float worldYawRad, float tanHalfFovX, float tanHalfFovY,
                                 float l3, float projA, float projB, float outM[16])
{
    if (!(tanHalfFovX > 1e-6f) || !(tanHalfFovY > 1e-6f) || !(l3 > 1e-6f)) return false;
    float R[3], U[3], F[3];
    XrQuatToUEBasis(qEyeXR, worldYawRad, R, U, F);
    return BuildDirectEyeMatrixFromBasis(eyePosUE, R, U, F, tanHalfFovX, tanHalfFovY, l3, projA, projB, outM);
}

} // namespace mevr
