// xr_local_gravity.h - spec check that the LOCAL reference space is gravity-aligned.
//
// OpenXR requires LOCAL and STAGE to be gravity-aligned (+Y up). Measured 2026-11-26 on
// SteamVR 2.19.5 with the null HMD: views located in LOCAL carried a pure 180-degree roll
// while OpenVR's standing pose for the same HMD was identity, so the whole game rendered
// upside down. The check compares LOCAL's up axis with STAGE's. When they disagree and the
// head is upright in STAGE, LOCAL is the broken one, and the mod replaces it with a yaw-only
// space built on STAGE: LOCAL's origin, the head's heading. Gated on the measurement, not on
// a runtime name. Pure math so it is unit-tested in tools/test-xr-runtime-select.cpp.
#pragma once
#include <cmath>

namespace mevr {

struct GravityQuat { float x, y, z, w; };

// Y component of the rotated +Y axis: 1 upright, -1 upside down.
inline float GravityUpY(const GravityQuat& q) { return 1.0f - 2.0f * (q.x * q.x + q.z * q.z); }

enum class LocalGravity { Aligned, ReplaceFromStage, AmbiguousKeep };

// localInStage: pose of LOCAL located in STAGE; headInStage: VIEW located in STAGE.
// More than ~20 degrees of tilt between the two is far beyond calibration noise.
inline LocalGravity ClassifyLocalGravity(const GravityQuat& localInStage, const GravityQuat& headInStage)
{
    if (GravityUpY(localInStage) >= 0.94f) return LocalGravity::Aligned;
    return GravityUpY(headInStage) > 0.5f ? LocalGravity::ReplaceFromStage : LocalGravity::AmbiguousKeep;
}

// A rotation about +Y only that faces where the head faces (OpenXR forward is -Z).
// Falls back to identity when the head looks straight up or down.
inline GravityQuat YawOnlyFacing(const GravityQuat& q)
{
    const float fx = -2.0f * (q.x * q.z + q.w * q.y);
    const float fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    if (std::sqrt(fx * fx + fz * fz) < 0.05f) return { 0.0f, 0.0f, 0.0f, 1.0f };
    const float yaw = std::atan2(-fx, -fz);
    return { 0.0f, std::sin(0.5f * yaw), 0.0f, std::cos(0.5f * yaw) };
}

} // namespace mevr
