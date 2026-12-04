#pragma once

#include <cmath>
#include <cctype>
#include <cstring>

namespace mevr {
// UE3 FMatrix: row-vector convention, rows 0..2 are the axes, row 3 is the origin.
struct BoneMatrix { float m[4][4]; };

// Visibility mode for the first-person upper body.
enum class BodyMode : int { Full = 0, Forearms = 1, Hands = 2 };

// Collapse destination for a hidden bone.
enum class BoneFate : int { Keep, ToLeftWrist, ToRightWrist, ToLeftElbow, ToRightElbow, ToCore };

// Measured indices of the SK_UpperBody first-person skeleton.
namespace skel {
// Root bone index.
constexpr int Root = 0;
// Hips bone index.
constexpr int Hips = 1;
// Left shoulder bone index.
constexpr int LeftShoulder = 16;
// Left upper arm bone index.
constexpr int LeftArm = 17;
// Left forearm bone index.
constexpr int LeftForeArm = 18;
// Left hand bone index.
constexpr int LeftHand = 19;
// Last bone of the left hand block.
constexpr int LeftHandLast = 39;
// Left forearm roll bone index.
constexpr int LeftForeArmRoll = 41;
// Right shoulder bone index.
constexpr int RightShoulder = 45;
// Right upper arm bone index.
constexpr int RightArm = 46;
// Right forearm bone index.
constexpr int RightForeArm = 47;
// Right hand bone index.
constexpr int RightHand = 48;
// Last bone of the right hand block.
constexpr int RightHandLast = 68;
// Right forearm roll bone index.
constexpr int RightForeArmRoll = 71;
// Camera joint bone index.
constexpr int CameraJoint = 73;
// Total bone count.
constexpr int BoneCount = 74;
}

// Fate of one bone in a mode.
inline BoneFate boneFate(int bone, BodyMode mode)
{
    if (bone < 0 || bone >= skel::BoneCount || mode == BodyMode::Full)
        return BoneFate::Keep;
    if (mode != BodyMode::Hands && mode != BodyMode::Forearms)
        return BoneFate::Keep;

    if (bone == skel::Root || bone == skel::CameraJoint)
        return BoneFate::Keep;
    if (bone >= skel::LeftHand && bone <= skel::LeftHandLast)
        return BoneFate::Keep;
    if (bone >= skel::RightHand && bone <= skel::RightHandLast)
        return BoneFate::Keep;

    if (mode == BodyMode::Hands)
    {
        if (bone == skel::LeftForeArm || bone == 40 || bone == skel::LeftForeArmRoll)
            return BoneFate::ToLeftWrist;
        if (bone == skel::RightForeArm || bone == 69 || bone == 70 || bone == skel::RightForeArmRoll)
            return BoneFate::ToRightWrist;
        return BoneFate::ToCore;
    }

    if (bone == skel::LeftForeArm || bone == 40 || bone == skel::LeftForeArmRoll ||
        bone == skel::RightForeArm || bone == 69 || bone == 70 || bone == skel::RightForeArmRoll)
        return BoneFate::Keep;
    if (bone == skel::LeftArm)
        return BoneFate::ToLeftElbow;
    if (bone == skel::RightArm)
        return BoneFate::ToRightElbow;
    return BoneFate::ToCore;
}

// Apply the mode in place.
inline int applyBodyVisibility(BoneMatrix* bones, int count, BodyMode mode)
{
    if (bones == nullptr || count != skel::BoneCount)
        return -1;

    if (mode == BodyMode::Full)
        return 0;
    if (mode != BodyMode::Hands && mode != BodyMode::Forearms)
        return -1;

    float lx = 0.0f, ly = 0.0f, lz = 0.0f;
    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
    float cx = 0.0f, cy = 0.0f, cz = 0.0f;

    if (mode == BodyMode::Hands)
    {
        lx = bones[skel::LeftHand].m[3][0];
        ly = bones[skel::LeftHand].m[3][1];
        lz = bones[skel::LeftHand].m[3][2];
        rx = bones[skel::RightHand].m[3][0];
        ry = bones[skel::RightHand].m[3][1];
        rz = bones[skel::RightHand].m[3][2];
        cx = bones[skel::CameraJoint].m[3][0];
        cy = bones[skel::CameraJoint].m[3][1];
        cz = bones[skel::CameraJoint].m[3][2];
    }
    else
    {
        lx = bones[skel::LeftForeArm].m[3][0];
        ly = bones[skel::LeftForeArm].m[3][1];
        lz = bones[skel::LeftForeArm].m[3][2];
        rx = bones[skel::RightForeArm].m[3][0];
        ry = bones[skel::RightForeArm].m[3][1];
        rz = bones[skel::RightForeArm].m[3][2];
        cx = bones[skel::CameraJoint].m[3][0];
        cy = bones[skel::CameraJoint].m[3][1];
        cz = bones[skel::CameraJoint].m[3][2];
    }

    if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lz) ||
        !std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(rz) ||
        !std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz))
        return -1;

    int collapsed = 0;
    for (int i = 0; i < count; ++i)
    {
        const BoneFate fate = boneFate(i, mode);
        if (fate == BoneFate::Keep)
            continue;

        float x = 0.0f, y = 0.0f, z = 0.0f;
        switch (fate)
        {
        case BoneFate::ToLeftWrist:
            x = lx; y = ly; z = lz;
            break;
        case BoneFate::ToRightWrist:
            x = rx; y = ry; z = rz;
            break;
        case BoneFate::ToLeftElbow:
            x = lx; y = ly; z = lz;
            break;
        case BoneFate::ToRightElbow:
            x = rx; y = ry; z = rz;
            break;
        case BoneFate::ToCore:
            x = cx; y = cy; z = cz;
            break;
        case BoneFate::Keep:
        default:
            break;
        }

        BoneMatrix& b = bones[i];
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
                b.m[r][c] = 0.0f;
        b.m[3][0] = x;
        b.m[3][1] = y;
        b.m[3][2] = z;
        b.m[3][3] = 1.0f;
        ++collapsed;
    }

    return collapsed;
}

// Parse a mode name or numeric string.
inline bool parseBodyMode(const char* s, BodyMode* out)
{
    if (s == nullptr || out == nullptr)
        return false;
    if (s[0] == '\0')
        return false;

    if (s[0] == '2' && s[1] == '\0')
    {
        *out = BodyMode::Hands;
        return true;
    }
    if (s[0] == '1' && s[1] == '\0')
    {
        *out = BodyMode::Forearms;
        return true;
    }
    if (s[0] == '0' && s[1] == '\0')
    {
        *out = BodyMode::Full;
        return true;
    }

    const char* const names[3] = { "hands", "forearms", "full" };
    const BodyMode values[3] = { BodyMode::Hands, BodyMode::Forearms, BodyMode::Full };
    const std::size_t len = std::strlen(s);
    const std::size_t nameCount = 3;

    for (std::size_t i = 0; i < nameCount; ++i)
    {
        const std::size_t targetLen = std::strlen(names[i]);
        if (len != targetLen)
            continue;

        bool match = true;
        for (std::size_t j = 0; j < len; ++j)
        {
            const unsigned char a = static_cast<unsigned char>(s[j]);
            const unsigned char b = static_cast<unsigned char>(names[i][j]);
            if (std::tolower(a) != std::tolower(b))
            {
                match = false;
                break;
            }
        }

        if (match)
        {
            *out = values[i];
            return true;
        }
    }

    return false;
}

// Return the canonical lowercase mode name.
inline const char* bodyModeName(BodyMode m)
{
    switch (m)
    {
    case BodyMode::Full:
        return "full";
    case BodyMode::Forearms:
        return "forearms";
    case BodyMode::Hands:
        return "hands";
    default:
        return "full";
    }
}
}
