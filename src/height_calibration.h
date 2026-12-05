#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Pure, dependency-free P1 Height Calibration logic for mirrors-edge-vr-mod.
// Clean-room design: cleanroom/height-calibration-design.md.
// Unit-tested standalone via tools/test-height-calibration.ps1 (/W4 /WX /std:c++17 x86).
namespace mevr {

namespace height {

constexpr float kNominalFaithEyeM             = 1.55f; // measured Faith standing eye height: ~154.8 UU at 100 UU/m
constexpr float kStageSanityMinM              = 0.50f;
constexpr float kStageSanityMaxM              = 2.75f;
constexpr float kCommitEyeMinM                = 0.80f;
constexpr float kCommitEyeMaxM                = 2.30f;
constexpr float kAutoSeedEyeMinM              = 1.10f;
constexpr float kAutoSeedEyeMaxM              = 2.20f;
constexpr float kLocalOriginAboveFloorMinM    = -0.50f;
constexpr float kLocalOriginAboveFloorMaxM    = 3.00f;

constexpr float kFloorAlignMinM               = -0.25f;
constexpr float kFloorAlignMaxM               = 0.30f; // allows 1:1 up to 1.85 m eye height (same ceiling as before)
constexpr float kFullBodyFloorAlignMinM       = -0.08f;
constexpr float kFullBodyFloorAlignMaxM       = 0.08f;

constexpr int   kStandingTrimMinMm            = -250;
constexpr int   kStandingTrimMaxMm            = 200;
constexpr int   kSeatedOffsetMinMm            = -350;
constexpr int   kSeatedOffsetMaxMm            = 250;
constexpr int   kTrimStepMm                   = 10;

constexpr float kCrouchDropFractionDefault    = 0.20f;
constexpr float kCrouchDropFractionMin        = 0.08f;
constexpr float kCrouchDropFractionMax        = 0.25f;
constexpr float kCrouchDropMinM               = 0.12f;
constexpr float kCrouchDropMaxM               = 0.45f;
constexpr float kCrouchHystRatio              = 0.32f;
constexpr float kCrouchHystMinM               = 0.06f;
constexpr float kCrouchHystMaxM               = 0.10f;
constexpr int   kCrouchEnterDebounceFrames    = 3;

constexpr float kJumpRiseFraction             = 0.15f;
constexpr float kJumpRiseMinM                 = 0.16f;
constexpr float kJumpRiseMaxM                 = 0.32f;
constexpr float kJumpHystRatio                = 0.40f;
constexpr float kJumpHystMinM                 = 0.06f;
constexpr float kJumpHystMaxM                 = 0.12f;

constexpr float kCaptureHoldSec               = 1.0f;
constexpr float kCaptureMaxVertDriftM         = 0.02f;
constexpr float kCaptureMaxHorizDriftM        = 0.05f;
constexpr float kCaptureMaxPitchRad           = 20.0f * (3.14159265f / 180.0f);
constexpr float kCaptureMaxRollRad            = 15.0f * (3.14159265f / 180.0f);

constexpr float kParkourFadeSec               = 0.25f;
constexpr int   kStartupStableMinFrames       = 5;
constexpr double kStartupStableMinSec         = 0.50;
constexpr float kStartupStableMaxDriftM       = 0.02f;
constexpr int   kDiscontinuityCrouchPauseFrames = 5;

inline float clampf(float v, float lo, float hi)
{
    if (!std::isfinite(v)) return lo;
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

inline int clampi(int v, int lo, int hi)
{
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

inline bool isValidStageHeadY(float y)
{
    return std::isfinite(y) && y >= kStageSanityMinM && y <= kStageSanityMaxM;
}

inline bool isValidCommitEyeHeight(float y)
{
    return std::isfinite(y) && y >= kCommitEyeMinM && y <= kCommitEyeMaxM;
}

inline bool isValidAutoSeedEyeHeight(float y)
{
    return std::isfinite(y) && y >= kAutoSeedEyeMinM && y <= kAutoSeedEyeMaxM;
}

// floorYInLocal is xrLocateSpace(STAGE, LOCAL).pose.position.y (typically negative when LOCAL
// originates near eye level). Therefore localOriginAboveFloor = -floorYInLocal.
inline bool isValidFloorYInLocal(float floorYInLocal)
{
    if (!std::isfinite(floorYInLocal)) return false;
    const float localOriginAboveFloor = -floorYInLocal;
    return localOriginAboveFloor >= kLocalOriginAboveFloorMinM &&
           localOriginAboveFloor <= kLocalOriginAboveFloorMaxM;
}

inline float roundToMillimetre(float metres)
{
    if (!std::isfinite(metres)) return 0.0f;
    return std::round(metres * 1000.0f) * 0.001f;
}

} // namespace height

// Persisted P1 height configuration (mapped 1:1 to mevr.ini keys).
struct HeightConfig {
    float standingEyeHeightM = 0.0f;                              // 0 = unset, else [0.80, 2.30]
    int   standingTrimMm     = 0;                                 // [-250, +200]
    int   seatedOffsetMm     = 0;                                 // [-350, +250]
    bool  floorHeightAlign   = true;                              // bounded 1:1 floor eye offset in Standing
    bool  seatedMode         = false;                             // SeatedMode
    float crouchDropFraction = height::kCrouchDropFractionDefault;// 0 = fixed, else [0.10, 0.25]

    // Granular height reset: resets height calibration & offsets without changing Play Mode.
    void resetHeightOnly()
    {
        standingEyeHeightM = 0.0f;
        standingTrimMm     = 0;
        seatedOffsetMm     = 0;
        floorHeightAlign   = true;
        crouchDropFraction = height::kCrouchDropFractionDefault;
    }

    // Full shipped defaults reset (called by MenuRestoreDefaults).
    void resetAllDefaults()
    {
        resetHeightOnly();
        seatedMode = false;
    }
};

// Live head and floor sample polled every XR frame (including while VR menu is open).
struct HeightSample {
    float  localHead[3]   = { 0.0f, 0.0f, 0.0f };
    float  headPitchRad   = 0.0f;
    float  headRollRad    = 0.0f;
    bool   headTracked    = false;
    bool   stageAvailable = false; // true when runtime created a valid STAGE reference space
    float  stageHeadY     = 0.0f;  // VIEW in STAGE Y (metres above floor)
    bool   stageHeadValid = false;
    float  floorYInLocal  = 0.0f;  // STAGE origin in LOCAL Y (typically negative)
    bool   floorValid     = false;
    double timeSec        = 0.0;
};

// Caches STAGE-in-LOCAL floor elevation and invalidates cleanly at XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING.
struct FloorOracleCache {
    bool    valid               = false;
    float   floorYInLocal       = 0.0f;
    bool    pendingInvalidate   = false;
    int64_t pendingChangeTimeNs = 0;
    bool    refreshRequested    = false;

    void invalidate()
    {
        valid = false;
        pendingInvalidate = false;
        pendingChangeTimeNs = 0;
        refreshRequested = false;
    }

    // Request a fresh xrLocateSpace(STAGE, LOCAL) query on the next frame without dropping
    // the currently valid floor elevation for a frame (avoids a 1-frame camera height snap).
    void requestRefresh()
    {
        refreshRequested = true;
    }

    void scheduleSpaceChange(int64_t changeTimeNs)
    {
        if (changeTimeNs <= 0) {
            invalidate();
            return;
        }
        // Keep the earliest pending changeTime so an earlier event is never masked by a later one.
        if (!pendingInvalidate || changeTimeNs < pendingChangeTimeNs) {
            pendingInvalidate = true;
            pendingChangeTimeNs = changeTimeNs;
        }
    }

    // Returns true when the caller should re-query xrLocateSpace(STAGE, LOCAL).
    bool shouldQuery(int64_t nowNs)
    {
        if (pendingInvalidate && (pendingChangeTimeNs <= 0 || nowNs >= pendingChangeTimeNs)) {
            valid = false;
            pendingInvalidate = false;
            pendingChangeTimeNs = 0;
            refreshRequested = false;
        }
        if (refreshRequested) {
            refreshRequested = false;
            return true;
        }
        return !valid;
    }

    bool store(float yInLocal)
    {
        if (!height::isValidFloorYInLocal(yInLocal)) return false;
        floorYInLocal = yInLocal;
        valid = true;
        return true;
    }
};

// Smoothly fades static floor alignment out during ledge/pipe/bar holds and back in after exit.
struct ParkourFloorFade {
    float weight = 1.0f;

    void reset(bool inParkourHold = false)
    {
        weight = inParkourHold ? 0.0f : 1.0f;
    }

    float update(bool inParkourHold, float dtSec)
    {
        if (!std::isfinite(weight)) weight = inParkourHold ? 0.0f : 1.0f;
        const float dt = height::clampf(dtSec, 0.0f, 0.1f);
        const float step = dt / height::kParkourFadeSec;
        if (inParkourHold) {
            weight = (weight > step) ? (weight - step) : 0.0f;
        } else {
            weight = (weight + step < 1.0f) ? (weight + step) : 1.0f;
        }
        return weight;
    }
};

struct StatureThresholds {
    float crouchDropM = 0.25f;
    float crouchHystM = 0.08f;
    float jumpRiseM   = 0.25f;
    float jumpHystM   = 0.10f;
};

inline StatureThresholds computeStatureThresholds(float effectiveStandingH,
                                                  float crouchDropFraction,
                                                  float fallbackCrouchDropM = 0.25f,
                                                  float fallbackCrouchHystM = 0.08f,
                                                  float fallbackJumpRiseM   = 0.25f,
                                                  float fallbackJumpHystM   = 0.10f)
{
    StatureThresholds out;
    out.crouchDropM = fallbackCrouchDropM;
    out.crouchHystM = fallbackCrouchHystM;
    out.jumpRiseM   = fallbackJumpRiseM;
    out.jumpHystM   = fallbackJumpHystM;

    const bool haveH = height::isValidCommitEyeHeight(effectiveStandingH);
    if (haveH) {
        if (std::isfinite(crouchDropFraction) && crouchDropFraction > 0.0f) {
            const float frac = height::clampf(crouchDropFraction,
                                              height::kCrouchDropFractionMin,
                                              height::kCrouchDropFractionMax);
            out.crouchDropM = height::clampf(effectiveStandingH * frac,
                                             height::kCrouchDropMinM,
                                             height::kCrouchDropMaxM);
            out.crouchHystM = height::clampf(out.crouchDropM * height::kCrouchHystRatio,
                                             height::kCrouchHystMinM,
                                             height::kCrouchHystMaxM);
        }
        out.jumpRiseM = height::clampf(effectiveStandingH * height::kJumpRiseFraction,
                                       height::kJumpRiseMinM,
                                       height::kJumpRiseMaxM);
        out.jumpHystM = height::clampf(out.jumpRiseM * height::kJumpHystRatio,
                                       height::kJumpHystMinM,
                                       height::kJumpHystMaxM);
    }
    return out;
}

struct VerticalOffsets {
    float             effectiveStandingH   = 0.0f;
    bool              usingStageFloor      = false;
    float             dyHeadM              = 0.0f;
    float             dyFloorM             = 0.0f;
    float             dyTrimM              = 0.0f;
    float             totalUpM             = 0.0f;
    float             crouchBaselineLocalY = 0.0f;
    StatureThresholds thresholds;
};

inline VerticalOffsets computeVerticalOffsets(const HeightConfig& cfg,
                                              const HeightSample& sample,
                                              float sessionAutoEyeHeightM,
                                              float localCentreY,
                                              float parkourFadeWeight,
                                              bool fullBodyMode,
                                              float fallbackCrouchDropM = 0.25f,
                                              float fallbackCrouchHystM = 0.08f,
                                              float fallbackJumpRiseM   = 0.25f,
                                              float fallbackJumpHystM   = 0.10f)
{
    VerticalOffsets out;
    const float validSavedH = height::isValidCommitEyeHeight(cfg.standingEyeHeightM)
                              ? cfg.standingEyeHeightM : 0.0f;
    const float validAutoH  = height::isValidAutoSeedEyeHeight(sessionAutoEyeHeightM)
                              ? sessionAutoEyeHeightM : 0.0f;
    out.effectiveStandingH  = (validSavedH > 0.0f) ? validSavedH : validAutoH;

    // Stature-proportional thresholds use standing H when known (jump rise stays head-relative
    // and safe in Seated mode too; physical crouch itself is gated off in Seated mode).
    out.thresholds = computeStatureThresholds(out.effectiveStandingH,
                                              cfg.crouchDropFraction,
                                              fallbackCrouchDropM,
                                              fallbackCrouchHystM,
                                              fallbackJumpRiseM,
                                              fallbackJumpHystM);

    const bool floorOk = sample.floorValid && height::isValidFloorYInLocal(sample.floorYInLocal);
    out.usingStageFloor = !cfg.seatedMode && floorOk && (out.effectiveStandingH > 0.0f);

    const float safeCentreY = std::isfinite(localCentreY) ? localCentreY : 0.0f;
    const float headY = (sample.headTracked && std::isfinite(sample.localHead[1]))
                        ? sample.localHead[1] : safeCentreY;

    if (out.usingStageFloor) {
        const float standingPlaneLocalY = sample.floorYInLocal + out.effectiveStandingH;
        out.dyHeadM = headY - standingPlaneLocalY;
        out.crouchBaselineLocalY = standingPlaneLocalY;

        if (cfg.floorHeightAlign) {
            const float rawFloorDelta = out.effectiveStandingH - height::kNominalFaithEyeM;
            const float lo = fullBodyMode ? height::kFullBodyFloorAlignMinM : height::kFloorAlignMinM;
            const float hi = fullBodyMode ? height::kFullBodyFloorAlignMaxM : height::kFloorAlignMaxM;
            const float fade = height::clampf(parkourFadeWeight, 0.0f, 1.0f);
            out.dyFloorM = height::clampf(rawFloorDelta, lo, hi) * fade;
        } else {
            out.dyFloorM = 0.0f;
        }
    } else {
        out.dyHeadM = headY - safeCentreY;
        out.dyFloorM = 0.0f;
        out.crouchBaselineLocalY = safeCentreY;
    }

    if (cfg.seatedMode) {
        const int mm = height::clampi(cfg.seatedOffsetMm,
                                      height::kSeatedOffsetMinMm,
                                      height::kSeatedOffsetMaxMm);
        out.dyTrimM = static_cast<float>(mm) * 0.001f;
    } else {
        const int mm = height::clampi(cfg.standingTrimMm,
                                      height::kStandingTrimMinMm,
                                      height::kStandingTrimMaxMm);
        out.dyTrimM = static_cast<float>(mm) * 0.001f;
    }

    out.totalUpM = out.dyHeadM + out.dyFloorM + out.dyTrimM;
    return out;
}

// Whether a >0.25 m tracking step should also rebase g_centre[1].
// In Standing STAGE mode vertical is anchored to floorY + H, so only horizontal XZ rebases.
inline bool shouldRebaseVerticalOnStep(bool usingStageFloor)
{
    return !usingStageFloor;
}

// Consecutive-frame spike filter + hysteresis for physical crouch/slide.
struct CrouchDebounce {
    int  belowCount = 0;
    bool active     = false;

    void reset()
    {
        belowCount = 0;
        active = false;
    }

    bool update(float dropM,
                float enterThresholdM,
                float hystM,
                bool slideRateGateOn,
                bool fastDrop,
                bool suppressed)
    {
        if (suppressed || !std::isfinite(dropM) || !std::isfinite(enterThresholdM) ||
            enterThresholdM <= 0.0f) {
            reset();
            return false;
        }
        if (!active) {
            if (dropM > enterThresholdM && (!slideRateGateOn || fastDrop)) {
                ++belowCount;
                if (belowCount >= height::kCrouchEnterDebounceFrames) {
                    active = true;
                }
            } else {
                belowCount = 0;
            }
        } else {
            const float releaseDrop = enterThresholdM - height::clampf(hystM, 0.0f, enterThresholdM);
            if (dropM < releaseDrop) {
                active = false;
                belowCount = 0;
            }
        }
        return active;
    }
};

// Stability gate for initial session g_centre capture (prevents locking height while lifting HMD).
struct StartupStabilityGate {
    bool   locked        = false;
    bool   haveAnchor    = false;
    float  anchor[3]     = { 0.0f, 0.0f, 0.0f };
    float  lockedPos[3]  = { 0.0f, 0.0f, 0.0f };
    double anchorTimeSec = 0.0;
    int    stableFrames  = 0;
    double sumPos[3]     = { 0.0, 0.0, 0.0 };

    void reset()
    {
        locked = false;
        haveAnchor = false;
        anchor[0] = anchor[1] = anchor[2] = 0.0f;
        lockedPos[0] = lockedPos[1] = lockedPos[2] = 0.0f;
        anchorTimeSec = 0.0;
        stableFrames = 0;
        sumPos[0] = sumPos[1] = sumPos[2] = 0.0;
    }

    bool update(const float pos[3], bool tracked, double nowSec, float outLockedPos[3])
    {
        if (locked) {
            if (outLockedPos) {
                outLockedPos[0] = lockedPos[0];
                outLockedPos[1] = lockedPos[1];
                outLockedPos[2] = lockedPos[2];
            }
            return true;
        }
        if (!tracked || !pos ||
            !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]) ||
            !std::isfinite(nowSec)) {
            haveAnchor = false;
            stableFrames = 0;
            sumPos[0] = sumPos[1] = sumPos[2] = 0.0;
            return false;
        }

        auto reanchor = [&]() {
            anchor[0] = pos[0]; anchor[1] = pos[1]; anchor[2] = pos[2];
            anchorTimeSec = nowSec;
            haveAnchor = true;
            stableFrames = 1;
            sumPos[0] = pos[0]; sumPos[1] = pos[1]; sumPos[2] = pos[2];
        };

        if (!haveAnchor || nowSec < anchorTimeSec) {
            reanchor();
            return false;
        }

        const float dx = pos[0] - anchor[0];
        const float dy = pos[1] - anchor[1];
        const float dz = pos[2] - anchor[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        const float maxSq  = height::kStartupStableMaxDriftM * height::kStartupStableMaxDriftM;
        if (distSq > maxSq) {
            reanchor();
            return false;
        }

        if (stableFrames < 100000) {
            ++stableFrames;
            sumPos[0] += pos[0];
            sumPos[1] += pos[1];
            sumPos[2] += pos[2];
        }

        if (stableFrames >= height::kStartupStableMinFrames &&
            (nowSec - anchorTimeSec) >= height::kStartupStableMinSec) {
            locked = true;
            const double inv = 1.0 / static_cast<double>(stableFrames);
            lockedPos[0] = static_cast<float>(sumPos[0] * inv);
            lockedPos[1] = static_cast<float>(sumPos[1] * inv);
            lockedPos[2] = static_cast<float>(sumPos[2] * inv);
            if (outLockedPos) {
                outLockedPos[0] = lockedPos[0];
                outLockedPos[1] = lockedPos[1];
                outLockedPos[2] = lockedPos[2];
            }
            return true;
        }
        return false;
    }
};

// Interactive guided standing-height capture state machine.
enum class CapturePhase : int {
    Idle = 0,
    PromptPose = 1,
    Validating = 2,
    StabilityHold = 3,
    VerifiedWaitRelease = 4,
    Committed = 5,
    Cancelled = 6,
    Refused = 7
};

enum class CaptureHaptic : int {
    None = 0,
    Tick = 1,
    Verified = 2,
    Committed = 3
};

enum class CaptureRefusal : int {
    None = 0,
    SeatedMode = 1,
    InParkourHold = 2,
    NotStandingOnGround = 3
};

struct CaptureResult {
    CapturePhase   phase                  = CapturePhase::Idle;
    CaptureHaptic  haptic                 = CaptureHaptic::None;
    CaptureRefusal refusal                = CaptureRefusal::None;
    float          holdProgress           = 0.0f;  // 0..1
    bool           stageCommitted         = false;
    float          committedHeightM       = 0.0f;
    bool           localBaselineCommitted = false;
    float          committedLocalY        = 0.0f;
    const char*    statusText             = "";
};

struct HeightCaptureMachine {
    CapturePhase phase          = CapturePhase::Idle;
    HeightConfig snapshotCfg{};
    bool         haveSnapshot   = false;
    bool         usingStage     = false;
    float        anchorLocal[3] = { 0.0f, 0.0f, 0.0f };
    float        anchorStageY   = 0.0f;
    float        holdElapsedSec = 0.0f;
    double       heightSum      = 0.0;
    double       localYSum      = 0.0;
    int          sampleCount    = 0;
    float        verifiedStageM = 0.0f;
    float        verifiedLocalY = 0.0f;

    bool isActive() const
    {
        return phase == CapturePhase::PromptPose ||
               phase == CapturePhase::Validating ||
               phase == CapturePhase::StabilityHold ||
               phase == CapturePhase::VerifiedWaitRelease;
    }

    void reset()
    {
        phase = CapturePhase::Idle;
        haveSnapshot = false;
        usingStage = false;
        holdElapsedSec = 0.0f;
        heightSum = localYSum = 0.0;
        sampleCount = 0;
        verifiedStageM = verifiedLocalY = 0.0f;
    }

    CaptureResult begin(const HeightConfig& cfg, bool inParkourHold, bool pawnStandingOrMenu)
    {
        CaptureResult r;
        if (cfg.seatedMode) {
            reset();
            phase = CapturePhase::Refused;
            r.phase = phase;
            r.refusal = CaptureRefusal::SeatedMode;
            r.statusText = "SEATED MODE ACTIVE - USE SEATED HEIGHT OFFSET";
            return r;
        }
        if (inParkourHold) {
            reset();
            phase = CapturePhase::Refused;
            r.phase = phase;
            r.refusal = CaptureRefusal::InParkourHold;
            r.statusText = "FINISH CLIMBING OR HANGING TO CALIBRATE";
            return r;
        }
        if (!pawnStandingOrMenu) {
            reset();
            phase = CapturePhase::Refused;
            r.phase = phase;
            r.refusal = CaptureRefusal::NotStandingOnGround;
            r.statusText = "STAND ON LEVEL GROUND TO CALIBRATE";
            return r;
        }

        reset();
        snapshotCfg = cfg;
        haveSnapshot = true;
        phase = CapturePhase::PromptPose;
        r.phase = phase;
        r.statusText = "STAND STRAIGHT, LOOK LEVEL, HOLD BOTH GRIPS OR A FOR 1.0 S";
        return r;
    }

    CaptureResult cancel(HeightConfig* ioCfg)
    {
        CaptureResult r;
        if (haveSnapshot && ioCfg) {
            *ioCfg = snapshotCfg;
        }
        reset();
        phase = CapturePhase::Cancelled;
        r.phase = phase;
        r.statusText = "CALIBRATION CANCELLED - PREVIOUS HEIGHT KEPT";
        return r;
    }

    CaptureResult tick(const HeightSample& sample,
                       bool holdActive,
                       bool cancelPressed,
                       float dtSec,
                       HeightConfig* ioCfg)
    {
        CaptureResult r;
        if (!isActive()) {
            r.phase = phase;
            return r;
        }
        if (cancelPressed || (ioCfg && ioCfg->seatedMode)) {
            return cancel(ioCfg);
        }

        const float dt = height::clampf(dtSec, 0.0f, 0.1f);

        auto postureCheck = [&](const char** outWhy) -> bool {
            if (!sample.headTracked ||
                !std::isfinite(sample.localHead[0]) ||
                !std::isfinite(sample.localHead[1]) ||
                !std::isfinite(sample.localHead[2])) {
                *outWhy = "HEADSET TRACKING LOST - HOLD STILL";
                return false;
            }
            if (!std::isfinite(sample.headPitchRad) ||
                std::fabs(sample.headPitchRad) > height::kCaptureMaxPitchRad) {
                *outWhy = "LOOK STRAIGHT AHEAD (LEVEL GAZE)";
                return false;
            }
            if (!std::isfinite(sample.headRollRad) ||
                std::fabs(sample.headRollRad) > height::kCaptureMaxRollRad) {
                *outWhy = "KEEP HEAD LEVEL (REDUCE TILT)";
                return false;
            }
            if (sample.stageAvailable) {
                if (!sample.stageHeadValid || !height::isValidCommitEyeHeight(sample.stageHeadY)) {
                    *outWhy = "STAND UPRIGHT - HEIGHT OUT OF RANGE (0.80-2.30 M)";
                    return false;
                }
            }
            return true;
        };

        auto resetHold = [&]() {
            holdElapsedSec = 0.0f;
            heightSum = 0.0;
            localYSum = 0.0;
            sampleCount = 0;
        };

        if (phase == CapturePhase::VerifiedWaitRelease) {
            if (usingStage != sample.stageAvailable || !sample.headTracked) {
                resetHold();
                phase = CapturePhase::Validating;
                r.phase = phase;
                r.statusText = !sample.headTracked
                               ? "HEADSET TRACKING LOST - HOLD STILL TO RE-VERIFY"
                               : "FLOOR TRACKING CHANGED - RE-ANCHORING";
                return r;
            }
            r.holdProgress = 1.0f;
            if (!holdActive) {
                phase = CapturePhase::Committed;
                r.phase = phase;
                r.haptic = CaptureHaptic::Committed;
                haveSnapshot = false;
                if (usingStage) {
                    const float committed = height::clampf(height::roundToMillimetre(verifiedStageM),
                                                           height::kCommitEyeMinM,
                                                           height::kCommitEyeMaxM);
                    if (ioCfg) {
                        ioCfg->standingEyeHeightM = committed;
                        ioCfg->standingTrimMm = 0;
                    }
                    r.stageCommitted = true;
                    r.committedHeightM = committed;
                    r.statusText = "STANDING HEIGHT SAVED TO MEVR.INI";
                } else {
                    // LOCAL-only fallback: never clobber any previously saved STAGE height.
                    r.localBaselineCommitted = true;
                    r.committedLocalY = verifiedLocalY;
                    r.statusText = "NO FLOOR SPACE - SESSION BASELINE SET; USE FINE TUNE";
                }
                return r;
            }
            r.phase = phase;
            r.statusText = "VERIFIED - RELEASE TO SAVE STANDING HEIGHT";
            return r;
        }

        if (!holdActive) {
            resetHold();
            phase = CapturePhase::PromptPose;
            r.phase = phase;
            r.statusText = "STAND STRAIGHT, LOOK LEVEL, HOLD BOTH GRIPS OR A FOR 1.0 S";
            return r;
        }

        if (phase == CapturePhase::PromptPose) {
            phase = CapturePhase::Validating;
        }

        const char* why = "";
        if (!postureCheck(&why)) {
            resetHold();
            phase = CapturePhase::Validating;
            r.phase = phase;
            r.statusText = why;
            return r;
        }

        if (phase == CapturePhase::Validating) {
            usingStage = sample.stageAvailable;
            anchorLocal[0] = sample.localHead[0];
            anchorLocal[1] = sample.localHead[1];
            anchorLocal[2] = sample.localHead[2];
            anchorStageY   = sample.stageHeadY;
            holdElapsedSec = 0.0f;
            heightSum      = usingStage ? static_cast<double>(sample.stageHeadY) : 0.0;
            localYSum      = static_cast<double>(sample.localHead[1]);
            sampleCount    = 1;
            phase = CapturePhase::StabilityHold;
            r.phase = phase;
            r.haptic = CaptureHaptic::Tick;
            r.holdProgress = 0.0f;
            r.statusText = "HOLD STILL...";
            return r;
        }

        // StabilityHold
        if (usingStage != sample.stageAvailable) {
            resetHold();
            phase = CapturePhase::Validating;
            r.phase = phase;
            r.statusText = "FLOOR TRACKING CHANGED - RE-ANCHORING";
            return r;
        }

        const float dx = sample.localHead[0] - anchorLocal[0];
        const float dz = sample.localHead[2] - anchorLocal[2];
        const float horizDrift = std::sqrt(dx * dx + dz * dz);
        const float vertDrift  = usingStage
                                 ? std::fabs(sample.stageHeadY - anchorStageY)
                                 : std::fabs(sample.localHead[1] - anchorLocal[1]);

        if (vertDrift > height::kCaptureMaxVertDriftM || horizDrift > height::kCaptureMaxHorizDriftM) {
            resetHold();
            phase = CapturePhase::Validating;
            r.phase = phase;
            r.statusText = "MOVED TOO MUCH - HOLD STILL";
            return r;
        }

        holdElapsedSec += dt;
        if (usingStage) heightSum += static_cast<double>(sample.stageHeadY);
        localYSum += static_cast<double>(sample.localHead[1]);
        ++sampleCount;

        r.holdProgress = height::clampf(holdElapsedSec / height::kCaptureHoldSec, 0.0f, 1.0f);
        if (holdElapsedSec >= height::kCaptureHoldSec && sampleCount > 0) {
            const double inv = 1.0 / static_cast<double>(sampleCount);
            verifiedStageM = usingStage ? static_cast<float>(heightSum * inv) : 0.0f;
            verifiedLocalY = static_cast<float>(localYSum * inv);
            phase = CapturePhase::VerifiedWaitRelease;
            r.phase = phase;
            r.haptic = CaptureHaptic::Verified;
            r.holdProgress = 1.0f;
            r.statusText = "VERIFIED - RELEASE TO SAVE STANDING HEIGHT";
            return r;
        }

        r.phase = phase;
        r.statusText = "HOLD STILL...";
        return r;
    }
};

// Pre-game first-launch height calibration gate: shown in the void before the game's
// main menu when StandingEyeHeightM is unset (0) and SeatedMode is off.
inline bool shouldShowPreGameCalibration(const HeightConfig& cfg)
{
    return !cfg.seatedMode && !height::isValidCommitEyeHeight(cfg.standingEyeHeightM);
}

enum class PreGameAction : int {
    None = 0,
    CalibratedStage = 1,
    CalibratedLocal = 2,
    SwitchToSeated = 3,
    Skipped = 4
};

struct PreGameTickResult {
    PreGameAction action           = PreGameAction::None;
    CaptureHaptic haptic           = CaptureHaptic::None;
    float         holdProgress     = 0.0f;
    float         committedHeightM = 0.0f;
    float         committedLocalY  = 0.0f;
    const char*   statusText       = "";
};

struct PreGameHeightGate {
    bool                 evaluated    = false;
    bool                 active       = false;
    bool                 dismissed    = false;
    bool                 seatedArmed  = false;
    bool                 skipArmed    = false;
    HeightCaptureMachine capture{};
    const char*          statusText   = "";
    float                holdProgress = 0.0f;

    void reset()
    {
        evaluated = false;
        active = false;
        dismissed = false;
        seatedArmed = false;
        skipArmed = false;
        capture.reset();
        statusText = "";
        holdProgress = 0.0f;
    }

    // Evaluates once at session start (after mevr.ini is loaded). Returns true if active.
    bool evaluateStartup(const HeightConfig& cfg)
    {
        if (evaluated) return active;
        evaluated = true;
        if (!shouldShowPreGameCalibration(cfg)) {
            active = false;
            dismissed = true;
            return false;
        }
        const CaptureResult r = capture.begin(cfg, false, true);
        if (r.phase == CapturePhase::PromptPose) {
            active = true;
            dismissed = false;
            seatedArmed = false;
            skipArmed = false;
            holdProgress = 0.0f;
            statusText = r.statusText;
        } else {
            active = false;
            dismissed = true;
        }
        return active;
    }

    PreGameTickResult tick(const HeightSample& sample,
                           bool focused,
                           bool holdActive,
                           bool seatedPressed,
                           bool skipPressed,
                           float dtSec,
                           HeightConfig* ioCfg)
    {
        PreGameTickResult out;
        if (!active) return out;

        if (!focused) {
            seatedArmed = false;
            skipArmed = false;
            const CaptureResult r = capture.tick(sample, false, false, dtSec, ioCfg);
            holdProgress = r.holdProgress;
            statusText = "PUT ON HEADSET TO CALIBRATE HEIGHT";
            out.holdProgress = holdProgress;
            out.statusText = statusText;
            return out;
        }

        if (seatedArmed && seatedPressed) {
            capture.reset();
            active = false;
            dismissed = true;
            holdProgress = 0.0f;
            out.action = PreGameAction::SwitchToSeated;
            out.statusText = "SEATED MODE ENABLED";
            statusText = out.statusText;
            return out;
        }
        if (skipArmed && skipPressed) {
            capture.reset();
            active = false;
            dismissed = true;
            holdProgress = 0.0f;
            out.action = PreGameAction::Skipped;
            out.statusText = "CALIBRATION SKIPPED FOR THIS SESSION";
            statusText = out.statusText;
            return out;
        }
        if (!seatedPressed) seatedArmed = true;
        if (!skipPressed)   skipArmed = true;

        const CaptureResult r = capture.tick(sample, holdActive, false, dtSec, ioCfg);
        holdProgress = r.holdProgress;
        if (r.statusText && r.statusText[0]) statusText = r.statusText;
        out.haptic = r.haptic;
        out.holdProgress = holdProgress;
        out.statusText = statusText;

        if (r.phase == CapturePhase::Committed) {
            active = false;
            dismissed = true;
            if (r.stageCommitted) {
                out.action = PreGameAction::CalibratedStage;
                out.committedHeightM = r.committedHeightM;
            } else if (r.localBaselineCommitted) {
                out.action = PreGameAction::CalibratedLocal;
                out.committedLocalY = r.committedLocalY;
            }
        }
        return out;
    }
};

// ---- Strict INI parsers & formatters ----

inline bool parseStrictFloat(const char* s, float* out)
{
    if (!s || !out || s[0] == '\0') return false;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '\0') return false;
    // Reject hex floats (0x...) so INI values stay strictly decimal.
    const char* p = (*s == '+' || *s == '-') ? (s + 1) : s;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) return false;
    char* end = nullptr;
    const float v = std::strtof(s, &end);
    if (end == s || !std::isfinite(v)) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;
    *out = v;
    return true;
}

inline bool parseStrictInt(const char* s, int* out)
{
    if (!s || !out || s[0] == '\0') return false;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '\0') return false;
    char* end = nullptr;
    const long v = std::strtol(s, &end, 10);
    if (end == s) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;
    if (v < -1000000L || v > 1000000L) return false;
    *out = static_cast<int>(v);
    return true;
}

// StandingEyeHeightM: 0 (unset) or [0.80, 2.30]
inline bool parseStandingEyeHeightM(const char* s, float* out)
{
    float v = 0.0f;
    if (!parseStrictFloat(s, &v)) return false;
    if (v == 0.0f) {
        *out = 0.0f;
        return true;
    }
    if (!height::isValidCommitEyeHeight(v)) return false;
    *out = height::roundToMillimetre(v);
    return true;
}

// StandingHeightTrimMm: [-250, 200]
inline bool parseStandingTrimMm(const char* s, int* out)
{
    int v = 0;
    if (!parseStrictInt(s, &v)) return false;
    if (v < height::kStandingTrimMinMm || v > height::kStandingTrimMaxMm) return false;
    *out = v;
    return true;
}

// SeatedHeightOffsetMm: [-350, 250]
inline bool parseSeatedOffsetMm(const char* s, int* out)
{
    int v = 0;
    if (!parseStrictInt(s, &v)) return false;
    if (v < height::kSeatedOffsetMinMm || v > height::kSeatedOffsetMaxMm) return false;
    *out = v;
    return true;
}

// CrouchDropFraction: 0 (fixed metres) or [0.10, 0.25]
inline bool parseCrouchDropFraction(const char* s, float* out)
{
    float v = 0.0f;
    if (!parseStrictFloat(s, &v)) return false;
    if (v == 0.0f) {
        *out = 0.0f;
        return true;
    }
    if (v < height::kCrouchDropFractionMin || v > height::kCrouchDropFractionMax) return false;
    *out = v;
    return true;
}

inline void formatStandingEyeHeightIni(float metres, char* out, std::size_t cap)
{
    if (!out || cap == 0) return;
    if (!height::isValidCommitEyeHeight(metres)) {
        std::snprintf(out, cap, "0");
    } else {
        std::snprintf(out, cap, "%.3f", static_cast<double>(height::roundToMillimetre(metres)));
    }
}

} // namespace mevr
