// Gun tracking (docs/GUN_HANDLING.md): every firearm Faith can carry runs on the tracked-gun
// pipeline from gun_handling.h. Included from combat.inl after CombatCall, before
// combat_interaction.inl (whose RightWeapon redirect calls GunPresent).
//
// Threads: GunTick and GunPresent run on the game thread (combat tick and UpdateSkelPose).
// The pad thread only reads g_gunTriggerBlock. No game assets are modified.
#include "gun_handling.h"

namespace G = mevr::gun;

// Settings and g_gunTriggerBlock live in d3d9.cpp (the INI parser and pad thread precede this).
static int  g_gunAmmoOff = -1, g_gunTypeOff = -1, g_gunMoveSpeedModOff = -1, g_gunGroundSpeedOff = -1;
static int  g_gunSprintVelOff = -1, g_gunBaseVelOff = -1, g_gunBoundsScaleOff = -1;
static int  g_gunShellDelayOff = -1, g_gunAnimNotifiesOff = -1, g_gunSeqNameOff = -1;
// AnimSequence.RateScale. The first-person fire animations (standfire/zoomfire) are sped up by
// kGunFireAnimRateScale so they reach their last frame on the first tick. Every one of them ends
// on the idle hold pose (checked offline: tools/sim/arm_preview.py), so the game still
// plays the shot but the arms never leave the hold - at RateScale 1 the M95 pulled the hands up
// to 20 cm for 1.7 s and the shotguns up to 19 cm, fighting the tracked hands.
static int  g_gunSeqRateScaleOff = -1;
// Palm distance from where the primary hand held the gun for a squeeze to re-grip it while the
// support hand holds the gun alone. Generous - "close enough" - but well clear of empty air.
static const float kGunRegripRadiusCm = 10.0f;
// Both in reach: the bolt (while it needs working) wins unless the grip is clearly nearer.
static const float kGunBoltEdge = 1.15f;
static const float kGunFireAnimRateScale = 1000.0f;
static uintptr_t g_gunShellEjectFn = 0, g_gunPlaySoundFn = 0;
// Weapon.WeaponPlaySound(Sound, optional NoiseLoudness): a script function that calls PlaySound
// from bytecode. Actor.PlaySound itself is an indexed native, and this game's ProcessEvent returns
// without running indexed natives (combat_native.inl), so calling it directly never made a sound.
static uintptr_t g_gunWeaponPlaySoundFn = 0;
static bool      g_gunPlaySoundValidated = false;
static bool g_gunSpeedModApplied = false;
// The game's own recoil (RecoilAmount, MinRecoil, MaxRecoil, KickbackAmount): a RecoilControl1p
// arm impulse plus a view-pitch kick per shot. Zeroed while a gun is tracked; ours replaces it.
static int  g_gunRecoilOff[4] = { -1, -1, -1, -1 };

// Row-vector affine bone transform (see the bone-space helpers below GunBarrelAim).
struct GunAff { G::V3 r[3]; G::V3 t; };
static int g_gunLocalAtomsOff = -1;   // SkeletalMeshComponent.LocalAtoms (animation-only pose)

struct GunState {
    uint32_t weapon = 0;
    G::GunClass cls = G::GunClass::None;
    char className[64] = "";
    // Barrel axis in the RightWeapon(49) bone frame, learned from the muzzle socket.
    bool barrelKnown = false;
    G::V3 barrelLocal{ 1, 0, 0 };
    bool candidateValid = false;     // learning needs two samples that agree (hand held steady)
    G::V3 candidateDir{ 1, 0, 0 };
    float candidateDist = 0;
    float muzzleDist = 0;
    double peakUntil = 0;     // after a shot, log the kick the presented gun actually reached
    float peakRise = 0, peakPush = 0;      // UU from the bone origin to the muzzle along the barrel
    int learnTries = 0;
    long learnFrame = -1000;
    bool ammoKnown = false;
    int32_t lastAmmo = 0;
    long shots = 0;
    G::WeightFilter weight;
    G::Droop droop;
    G::Recoil recoil;
    G::SupportLatch latch;
    G::GripEdge grip[2];
    G::CycleAction cycle;
    bool wasLatched = false;
    bool gameRecoilSaved = false;
    float gameRecoil[4] = {};
    bool gameWeaponTypeSaved = false;
    uint8_t gameWeaponType = 0;
    bool braced = false;
    // The stock butt in the world, while a stocked gun is held (the takedown's rifle-butt strike).
    MEVR_Vec3 buttWorld{};
    long buttFrame = -100;
    int buttHand = -1;
    double lastMs = 0;
    long presentCount = 0;
    const char* skipWhy = "never run";
    // Published for the hand IK and the shot trace.
    bool supportValid = false;
    int supportHand = 0;
    MEVR_Vec3 supportWorld{};
    long supportFrame = -1000;
    // Support grip learned from the animation (LeftHand in the RightWeapon frame).
    bool relKnown = false, relCandidate = false;
    GunAff rel{}, relCand{};
    long relRejects = 0;
    float placeW = 0;          // support hand placement blend
    bool barrelWorldValid = false;
    MEVR_Vec3 barrelWorld{};
    long barrelFrame = -1000;
    // Last drawn weapon pose (component space) for bolt/pump hit-testing on the visible gun.
    bool drawnValid = false;
    GunAff drawnWeapon{};
    G::V3 drawnFwd{ 1, 0, 0 };
    bool wasBoltGripped = false;
    bool wasBoltRear = false;
    bool wasBoltInside = false;
    bool wasPumpRear = false;
    uint32_t cycleSoundCue = 0;    // SoundCue for manual bolt/pump foley (03Chamber / 02Rack / 04Rack)
    int  boltHand = -1;            // which hand is currently working the bolt (0=left, 1=right, -1=none)
    G::ScopeZoomRing zoomRing{};   // sniper magnification ring, twisted by the free hand
    int  zoomRingHand = -1;
    int  zoomRingAxis = 0;         // hand axis (0..2) measured for the twist, chosen at grab
    bool primaryReleased = false;  // primary hand released while support hand keeps holding fore-end
    // Support hand / bolt hand rotation locked in the gun's frame at latch/grab time.
    bool   latchSupportRelValid = false;
    GunAff latchSupportRel{};
    float  boltBlend = 0.0f;              // 0..1: how far the drawn hand has moved onto the bolt
    int    boltDrawHand = -1;             // which hand is drawn on (or easing off) the bolt
    bool   primaryGripLocalValid = false;  // where the primary PALM held the gun, gun-local
    GunAff primaryGripLocal{};
    bool   holdRelSwapped = false;  // latchSupportRel holds the release-time rotation (see below)
    GunAff latchSupportRelLatched{};  // the latch-time (animation) relation, restored on re-grip
    bool   boltRelValid = false;
    GunAff boltRel{};
    // Weapon 1P mesh (SK_Remington870 / SK_Neostead / SK_M95) rest poses relative to Wep_Root (bone 0)
    // so we completely suppress the game's automatic bolt/pump animations on every child bone.
    bool   weaponRestValid = false;
    int    weaponRestCount = 0;
    GunAff weaponRestRel[16]{};
    bool   weaponPoseLogged = false;
    G::AdaptiveAim scopeAim;
    bool scopeActive = false;
};
static GunState g_gun{};
static uintptr_t g_gunWeaponMesh1p = 0;

static G::GunClass GunClassOf(uintptr_t weapon, char* nameOut = nullptr, size_t nameSize = 0)
{
    static uintptr_t cachedWeapon = 0;
    static uint32_t cachedClassObj = 0;
    static G::GunClass cachedClass = G::GunClass::None;
    static char cachedName[64] = "";
    if (!weapon) return G::GunClass::None;
    uint32_t classObj = 0;
    if (!SafeU32(weapon + kUObjectClassOff, &classObj) || classObj < 0x10000) return G::GunClass::None;
    if (weapon != cachedWeapon || classObj != cachedClassObj) {
        char name[64] = "";
        if (!ReadClassName(weapon, name, sizeof(name))) return G::GunClass::None;
        cachedWeapon = weapon;
        cachedClassObj = classObj;
        cachedClass = G::Classify(name);
        strncpy_s(cachedName, name, _TRUNCATE);
    }
    if (nameOut && nameSize) strncpy_s(nameOut, nameSize, cachedName, _TRUNCATE);
    return cachedClass;
}

// Which weapons the tracked hands may hold. With GunTracking off, only the two pistols the old
// system was verified with.
static bool GunIsTracked(uintptr_t weapon)
{
    if (!weapon) return false;
    if (!g_gunTracking) return CombatPistolClass(weapon);
    return GunClassOf(weapon) != G::GunClass::None;
}

static const G::GunProfile& GunProfileNow() { return G::Profile(g_gun.cls); }

// ------------------------------------------------------------------ small conversions
static G::V3 GV(const MEVR_Vec3& v) { return { v.x, v.y, v.z }; }
static MEVR_Vec3 MV(const G::V3& v) { return { v.x, v.y, v.z }; }

// Quaternion whose rotation maps local x/y/z onto the given (orthonormal) axes.
static bool GunQuatFromAxes(G::V3 x, G::V3 y, G::V3 z, G::Q* out)
{
    const float det = G::Dot(G::Cross(x, y), z);
    if (!std::isfinite(det) || det < 0.9f || det > 1.1f) return false;
    const float m00 = x.x, m01 = y.x, m02 = z.x;
    const float m10 = x.y, m11 = y.y, m12 = z.y;
    const float m20 = x.z, m21 = y.z, m22 = z.z;
    const float tr = m00 + m11 + m22;
    G::Q q;
    if (tr > 0) {
        const float s = sqrtf(tr + 1.0f) * 2.0f;
        q = { (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
    } else if (m00 > m11 && m00 > m22) {
        const float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q = { 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
    } else if (m11 > m22) {
        const float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q = { (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
    } else {
        const float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q = { (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
    }
    *out = G::QNorm(q);
    return true;
}

// Component <-> world through a PrimitiveComponent LocalToWorld (row-vector convention).
static MEVR_Vec3 GunCompToWorld(const UE3Matrix44& l2w, const MEVR_Vec3& p)
{
    return { p.x*l2w.m[0][0] + p.y*l2w.m[1][0] + p.z*l2w.m[2][0] + l2w.m[3][0],
             p.x*l2w.m[0][1] + p.y*l2w.m[1][1] + p.z*l2w.m[2][1] + l2w.m[3][1],
             p.x*l2w.m[0][2] + p.y*l2w.m[1][2] + p.z*l2w.m[2][2] + l2w.m[3][2] };
}
static MEVR_Vec3 GunCompDirToWorld(const UE3Matrix44& l2w, const MEVR_Vec3& d)
{
    return { d.x*l2w.m[0][0] + d.y*l2w.m[1][0] + d.z*l2w.m[2][0],
             d.x*l2w.m[0][1] + d.y*l2w.m[1][1] + d.z*l2w.m[2][1],
             d.x*l2w.m[0][2] + d.y*l2w.m[1][2] + d.z*l2w.m[2][2] };
}
static MEVR_Vec3 GunWorldDirToComp(const UE3Matrix44& l2w, const MEVR_Vec3& d)
{
    float out[3];
    for (int r = 0; r < 3; ++r) {
        const float s2 = l2w.m[r][0]*l2w.m[r][0] + l2w.m[r][1]*l2w.m[r][1] + l2w.m[r][2]*l2w.m[r][2];
        out[r] = s2 > 1e-8f ? (d.x*l2w.m[r][0] + d.y*l2w.m[r][1] + d.z*l2w.m[r][2]) / s2 : 0.0f;
    }
    return { out[0], out[1], out[2] };
}
static MEVR_Vec3 GunWorldToComp(const UE3Matrix44& l2w, const MEVR_Vec3& p)
{
    const float d[3] = { p.x - l2w.m[3][0], p.y - l2w.m[3][1], p.z - l2w.m[3][2] };
    float out[3];
    for (int r = 0; r < 3; ++r) {
        const float s2 = l2w.m[r][0]*l2w.m[r][0] + l2w.m[r][1]*l2w.m[r][1] + l2w.m[r][2]*l2w.m[r][2];
        out[r] = s2 > 1e-8f ? (d[0]*l2w.m[r][0] + d[1]*l2w.m[r][1] + d[2]*l2w.m[r][2]) / s2 : 0.0f;
    }
    return { out[0], out[1], out[2] };
}

static void GunGameRecoil(uint32_t weapon, bool disable)
{
    if (!weapon) return;
    if (disable) {
        float zero = 0.0f;
        int done = 0;
        for (int i = 0; i < 4; ++i) {
            if (g_gunRecoilOff[i] < 0 || !SafeRead(weapon + g_gunRecoilOff[i], &g_gun.gameRecoil[i], 4)) continue;
            if (WriteRigBytes(weapon + g_gunRecoilOff[i], &zero, 4)) ++done;
        }
        // A gun picked back up after a drop is the same instance, already zeroed by us: keep the
        // first values seen for its class so a later restore gives the real ones back.
        static struct { char cls[64]; float v[4]; } seen[16]{};
        int slot = -1;
        for (int i = 0; i < 16 && slot < 0; ++i)
            if (!seen[i].cls[0] || !strcmp(seen[i].cls, g_gun.className)) slot = i;
        if (slot >= 0) {
            if (!seen[slot].cls[0]) { strncpy_s(seen[slot].cls, g_gun.className, _TRUNCATE); memcpy(seen[slot].v, g_gun.gameRecoil, sizeof(seen[slot].v)); }
            else memcpy(g_gun.gameRecoil, seen[slot].v, sizeof(g_gun.gameRecoil));
        }
        g_gun.gameRecoilSaved = done == 4;
        Log("[gun] game recoil %s (was RecoilAmount %.2f, Min %.2f, Max %.2f, Kickback %.0f)",
            done == 4 ? "disabled" : done ? "PARTLY disabled" : "NOT disabled (fields missing)",
            g_gun.gameRecoil[0], g_gun.gameRecoil[1], g_gun.gameRecoil[2], g_gun.gameRecoil[3]);
    } else if (g_gun.gameRecoilSaved) {
        for (int i = 0; i < 4; ++i) WriteRigBytes(weapon + g_gunRecoilOff[i], &g_gun.gameRecoil[i], 4);
        g_gun.gameRecoilSaved = false;
        Log("[gun] game recoil restored on %p", (void*)(uintptr_t)weapon);
    }
}

static bool GunHasHeavySlowdown(G::GunClass cls)
{
    return cls == G::GunClass::MachineGun || cls == G::GunClass::Sniper;
}

static void GunGameWeaponType(uint32_t weapon, bool lightOverride)
{
    if (!weapon || g_gunTypeOff < 0) return;
    if (lightOverride) {
        if (GunHasHeavySlowdown(g_gun.cls)) return;
        uint8_t wt = 0;
        if (SafeRead(weapon + g_gunTypeOff, &wt, 1) && wt == 1) {
            g_gun.gameWeaponType = wt;
            g_gun.gameWeaponTypeSaved = true;
            const uint8_t light = 2;
            WriteRigBytes(weapon + g_gunTypeOff, &light, 1);
            Log("[gun] %s WeaponType 1 (heavy) -> 2 (light) so parkour/sprint stay active (~5%% slowdown)",
                g_gun.className);
        }
    } else if (g_gun.gameWeaponTypeSaved) {
        WriteRigBytes(weapon + g_gunTypeOff, &g_gun.gameWeaponType, 1);
        g_gun.gameWeaponTypeSaved = false;
    }
}

static void GunApplyMoveSpeed(uintptr_t pawn, uint32_t tracked)
{
    if (!pawn || g_gunGroundSpeedOff < 0) return;
    static float s_baseGroundSpeed = 0.0f, s_lastWrittenGroundSpeed = -1.0f;
    static float s_baseSprintVel = 0.0f, s_lastWrittenSprintVel = -1.0f;
    static float s_baseBaseVel = 0.0f, s_lastWrittenBaseVel = -1.0f;
    uint8_t moveState = 0;
    const bool walking = g_offMoveState < 0 || !SafeRead(pawn + g_offMoveState, &moveState, 1) || moveState == 1;
    const bool heavy = tracked && GunHasHeavySlowdown(g_gun.cls);
    const bool lightGun = tracked && !heavy;
    const float base = lightGun ? 0.95f : 1.0f;
    const float over = heavy ? 0.0f : g_swingOverdrive;
    const float desired = base * (1.0f + 0.35f * over);
    const bool active = walking && (lightGun || over > 0.005f);
    static bool overdriveLogged = false;
    static float peakOver = 0.0f, peakMult = 1.0f, peakSpeedUU = 0.0f, peakBaseGS = 0.0f;
    if (over > 0.02f && !heavy) {
        if (!overdriveLogged) {
            overdriveLogged = true;
            peakOver = over; peakMult = desired; peakSpeedUU = 0.0f; peakBaseGS = 0.0f;
            Log("*** [swing] OVERDRIVE active (effort %.0f%% -> speed x%.2f)", over * 100.0f, desired);
        }
        if (over > peakOver) peakOver = over;
        if (desired > peakMult) peakMult = desired;
        float spdUU = 0.0f;
        if (ReadPawnGroundSpeed(&spdUU) && spdUU > peakSpeedUU) peakSpeedUU = spdUU;
        if (s_baseGroundSpeed > peakBaseGS) peakBaseGS = s_baseGroundSpeed;
    } else if (over <= 0.005f && overdriveLogged) {
        overdriveLogged = false;
        Log("[swing] OVERDRIVE ended (peak effort %.0f%%, peak mult x%.2f, baseGS %.0f, peak speed %.0f UU/s)",
            peakOver * 100.0f, peakMult, peakBaseGS, peakSpeedUU);
    }
    auto scaleFloatField = [&](int off, float& baseVal, float& lastWritten) {
        if (off < 0) return;
        float cur = 0.0f;
        if (!SafeRead(pawn + off, &cur, sizeof(cur)) || !std::isfinite(cur) || cur <= 10.0f) return;
        if (lastWritten < 0.0f || fabsf(cur - lastWritten) > 0.5f) baseVal = cur;
        if (active) {
            const float target = baseVal * desired;
            if (fabsf(cur - target) > 0.5f) WriteRigBytes(pawn + off, &target, sizeof(target));
            lastWritten = target;
        } else if (g_gunSpeedModApplied) {
            if (baseVal > 10.0f && fabsf(cur - lastWritten) <= 0.5f)
                WriteRigBytes(pawn + off, &baseVal, sizeof(baseVal));
            lastWritten = -1.0f;
        }
    };
    scaleFloatField(g_gunGroundSpeedOff, s_baseGroundSpeed, s_lastWrittenGroundSpeed);
    scaleFloatField(g_gunSprintVelOff, s_baseSprintVel, s_lastWrittenSprintVel);
    scaleFloatField(g_gunBaseVelOff, s_baseBaseVel, s_lastWrittenBaseVel);
    g_gunSpeedModApplied = active;
}

// ---- manual-cycle diagnostics (2026-12-01: auto cycle still visible, no sound, no casing) ----
//
// What the fire animations carry before they are muted, every sequence the weapon's anim set
// has (the shotguns' fire anims may not be called standfire/zoomfire), and - after each shot -
// which weapon-mesh bones the game tried to move before the lock overwrote them.
// UE3 AnimNotifyEvent is { float Time; UAnimNotify* Notify; FName Comment; [float Duration] }:
// the stride is checked against the data rather than assumed.
static void GunDiagNotifyDetail(uint32_t notify, char* out, size_t cap)
{
    char nName[64]{}, cName[64]{};
    uint32_t cls = 0;
    ReadObjName(notify, nName, sizeof(nName));
    if (SafeU32(notify + kUObjectClassOff, &cls)) ReadObjName(cls, cName, sizeof(cName));
    int n = _snprintf(out, cap, "%s (%s)", cName, nName);
    // Any SoundCue / ParticleSystem / anim object the notify points at, found by class, not offset.
    for (uint32_t off = 0x30; off < 0x90 && n > 0 && (size_t)n < cap - 64; off += 4) {
        uint32_t ref = 0, rc = 0;
        if (!SafeU32(notify + off, &ref) || ref < 0x10000 || !SafeU32(ref + kUObjectClassOff, &rc) || rc < 0x10000)
            continue;
        char rcName[48]{}, rName[64]{};
        if (!ReadObjName(rc, rcName, sizeof(rcName)) || !ReadObjName(ref, rName, sizeof(rName))) continue;
        if (strstr(rcName, "Sound") || strstr(rcName, "Particle") || strstr(rcName, "Anim"))
            n += _snprintf(out + n, cap - n, " +0x%02X=%s:%s", off, rcName, rName);
    }
}

static void GunDiagDumpNotifies(const char* outerName, const char* seqName, const UE3Array32& arr)
{
    int stride = 0;
    for (int st : { 16, 20, 12 }) {
        bool ok = true;
        for (int i = 0; i < arr.count && i < 3 && ok; ++i) {
            uint32_t notify = 0, cls = 0;
            float t = -1.0f;
            char cName[64]{};
            ok = SafeRead(arr.data + i * st, &t, sizeof(t)) && std::isfinite(t) && t >= 0.0f && t < 60.0f &&
                 SafeU32(arr.data + i * st + 4, &notify) && notify >= 0x10000 &&
                 SafeU32(notify + kUObjectClassOff, &cls) && ReadObjName(cls, cName, sizeof(cName)) &&
                 strstr(cName, "AnimNotify") != nullptr;
        }
        if (ok) { stride = st; break; }
    }
    if (!stride) {
        uint32_t raw[6]{};
        SafeRead(arr.data, raw, sizeof(raw));
        Log("[gundiag] %s.%s: %d notifies, layout not recognised - raw %08X %08X %08X %08X %08X %08X",
            outerName, seqName, arr.count, raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
        return;
    }
    Log("[gundiag] %s.%s: %d notifies (stride %d) before muting:", outerName, seqName, arr.count, stride);
    for (int i = 0; i < arr.count && i < 24; ++i) {
        float t = 0.0f;
        uint32_t notify = 0;
        SafeRead(arr.data + i * stride, &t, sizeof(t));
        SafeU32(arr.data + i * stride + 4, &notify);
        char detail[256]{};
        if (notify >= 0x10000) GunDiagNotifyDetail(notify, detail, sizeof(detail));
        Log("[gundiag]   #%d at %.3f s: %s", i, t, notify >= 0x10000 ? detail : "(none)");
    }
}

static void GunDiagSequenceSeen(uint32_t seq, const char* outerName, const char* seqName)
{
    static uint32_t seen[256]{};
    static int seenCount = 0;
    for (int i = 0; i < seenCount; ++i) if (seen[i] == seq) return;
    if (seenCount < 256) seen[seenCount++] = seq;
    UE3Array32 arr{};
    const bool haveArr = g_gunAnimNotifiesOff >= 0 && ReadUE3Array(seq, g_gunAnimNotifiesOff, 64, &arr);
    Log("[gundiag] anim set %s has sequence '%s' (%d notifies%s)", outerName, seqName,
        haveArr ? arr.count : -1, haveArr && arr.count == 0 && arr.capacity > 0 ? ", muted earlier" : "");
    if (haveArr && arr.count > 0 && _stricmp(seqName, "standfire") && _stricmp(seqName, "zoomfire"))
        GunDiagDumpNotifies(outerName, seqName, arr);
}

// After-shot bone watch for the weapon mesh (filled by GunApplyWeaponMeshPose).
static double g_gunDiagShotMs = 0.0;
static int    g_gunDiagBoneCount = 0;
static float  g_gunDiagMaxCm[64]{};
static float  g_gunDiagMaxDeg[64]{};
static int    g_gunDiagCalls = 0;

// Background cycle scan (see GunSetupManualCycle). Strings are literals, so the job copies safely.
struct GunCycleScanJob {
    uint32_t weapon = 0;
    bool bolt = false;
    const char* wantCue = "";
    const char* wantPkg = "";
    const char* wantAnimSub = "";
};
static GunCycleScanJob g_gunCycleScanJob{}, g_gunCycleScanPending{};
static volatile LONG g_gunCycleScanBusy = 0, g_gunCycleScanHasPending = 0;
static volatile LONG g_gunCycleScanCue = 0, g_gunCycleScanWeapon = 0;
static DWORD WINAPI GunCycleScanThread(LPVOID);

static void GunSetupManualCycle(uint32_t weapon)
{
    const G::GunProfile& p = GunProfileNow();
    if (!weapon || !g_gunCycleRequired || p.cycle == G::Cycle::None) return;
    // Prevent automatic post-shot shell ejection; we call PlayShellCaseEject manually when the
    // player pulls the bolt or pump back to the rear stop.
    if (g_gunShellDelayOff >= 0) {
        const float hugeDelay = 9999.0f;
        WriteRigBytes(weapon + g_gunShellDelayOff, &hugeDelay, sizeof(hugeDelay));
    }
    if (!g_gunPlaySoundValidated && g_gunPlaySoundFn) {
        g_gunPlaySoundValidated = CombatParameter(g_gunPlaySoundFn, "InSoundCue", "ObjectProperty", 0);
        if (!g_gunPlaySoundValidated) g_gunPlaySoundFn = 0;
    }
    const char* wantCue = nullptr;
    const char* wantPkg = nullptr;
    const char* wantAnimSub = nullptr;
    if (G::Contains(g_gun.className, "Barret") || G::Contains(g_gun.className, "Sniper") || G::Contains(g_gun.className, "M95")) {
        wantCue = "03Chamber"; wantPkg = "M95"; wantAnimSub = "M95";
    } else if (G::Contains(g_gun.className, "Remington") || G::Contains(g_gun.className, "870")) {
        wantCue = "02Rack"; wantPkg = "Remington"; wantAnimSub = "Remington";
    } else if (G::Contains(g_gun.className, "Neostead")) {
        wantCue = "04Rack"; wantPkg = "Neostead"; wantAnimSub = "Neostead";
    } else {
        return;
    }
    if (g_offOuter < 0) return;
    // ---- ⚠️ off the frame thread (2026-12-01: "the game freezes for a couple seconds") ----
    // The walk below reads every object in GObjects, and every read is a ReadProcessMemory call.
    // On the frame thread it cost 2.4 s at each shotgun pickup ([perf] arm update max 2435 ms).
    // It now runs on a worker. The cue reaches the gun through g_gunCycleScanCue, matched on the
    // weapon it was scanned for.
    GunCycleScanJob job{};
    job.weapon = weapon;
    job.bolt = p.cycle == G::Cycle::Bolt;
    job.wantCue = wantCue; job.wantPkg = wantPkg; job.wantAnimSub = wantAnimSub;
    if (InterlockedCompareExchange(&g_gunCycleScanBusy, 1, 0) != 0) {
        g_gunCycleScanPending = job;            // the running scan picks this up when it finishes
        InterlockedExchange(&g_gunCycleScanHasPending, 1);
        return;
    }
    g_gunCycleScanJob = job;
    HANDLE th = CreateThread(nullptr, 0, GunCycleScanThread, nullptr, 0, nullptr);
    if (th) { SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(th); }
    else { InterlockedExchange(&g_gunCycleScanBusy, 0); Log("[gun] cycle scan thread failed (%lu)", GetLastError()); }
}

// The scan itself. Objects are filtered by their class POINTER (two reads each) before any name is
// read, so only SoundCues and AnimSequences pay for the per-character name reads.
// What the game itself uses for the sniper zoom (asked 2026-12-01: "what does the game set it
// at?"). The sniper subclass is not in the decompiled scripts, so every Zoom/FOV property on the
// live weapon's class chain is logged once with its value, read both ways.
static void GunLogGameZoomProps(uint32_t weapon)
{
    static bool s_done = false;
    if (s_done || !weapon || g_offChildren < 0 || g_offNext < 0 || g_offPropOff < 0) return;
    s_done = true;
    uint32_t cls = 0;
    if (!SafeU32(weapon + kUObjectClassOff, &cls)) return;
    int lines = 0;
    for (int depth = 0; cls >= 0x10000 && depth < 12; ++depth) {
        char cn[96] = "?";
        ReadObjName(cls, cn, sizeof(cn));
        uint32_t p = 0;
        if (!SafeU32(cls + g_offChildren, &p)) break;
        for (int k = 0; p >= 0x10000 && k < 600; ++k) {
            char nm[96]{};
            uint32_t off = 0, nxt = 0;
            if (!ReadObjName(p, nm, sizeof(nm))) break;
            if ((strstr(nm, "Zoom") || strstr(nm, "FOV") || strstr(nm, "Fov")) &&
                SafeU32(p + g_offPropOff, &off) && off > 0 && off < 0x4000) {
                uint32_t raw = 0; float f = 0.0f;
                if (SafeU32(weapon + off, &raw)) {
                    memcpy(&f, &raw, 4);
                    Log("[gun] game zoom property %s.%s +0x%X = %.3f (raw %08X)", cn, nm, off, (double)f, raw);
                    ++lines;
                }
            }
            if (!SafeU32(p + g_offNext, &nxt) || nxt == p) break;
            p = nxt;
        }
        uint32_t super = 0;
        if (!SafeU32(cls + 0x3C, &super)) break;   // SuperField, as DumpClassProperties
        cls = super;
    }
    if (!lines) Log("[gun] game zoom: no Zoom/FOV property on the weapon's class chain");
}

static void GunCycleScanRun(const GunCycleScanJob& job)
{
    if (job.bolt) GunLogGameZoomProps(job.weapon);
    const double t0 = NowMs();
    const char* wantCue = job.wantCue;
    const char* wantPkg = job.wantPkg;
    const char* wantAnimSub = job.wantAnimSub;
    const char* cycleWord = job.bolt ? "bolt" : "pump";
    static uintptr_t s_soundCueCls = 0, s_animSeqCls = 0;
    if (!s_soundCueCls) s_soundCueCls = FindClassByName("SoundCue");
    if (!s_animSeqCls)  s_animSeqCls  = FindClassByName("AnimSequence");
    uint32_t data = 0, count = 0;
    if (!SafeU32(g_gobjAddr, &data) || !SafeU32(g_gobjAddr + 4, &count) || count > 2000000) return;
    // One read for the whole object table instead of one per entry.
    std::vector<uint32_t> objs(count);
    if (count && !SafeRead(data, objs.data(), count * 4)) {
        for (uint32_t i = 0; i < count; ++i) if (!SafeU32(data + i * 4, &objs[i])) objs[i] = 0;
    }
    uint32_t foundCue = 0;
    int seqs = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t obj = objs[i];
        uint32_t objCls = 0;
        if (obj < 0x10000 || !SafeU32(obj + kUObjectClassOff, &objCls) || objCls < 0x10000) continue;
        const bool isCue = s_soundCueCls ? objCls == s_soundCueCls : false;
        const bool isSeq = s_animSeqCls ? objCls == s_animSeqCls : false;
        // Class pointers not found (should not happen): fall back to reading names, slowly.
        const bool unknown = !s_soundCueCls || !s_animSeqCls;
        if (!isCue && !isSeq && !unknown) continue;
        char name[64]{};
        if (!ReadObjName(obj, name, sizeof(name))) continue;
        if (!foundCue && !strcmp(name, wantCue)) {
            uint32_t cls = objCls;
            if (isCue || (unknown && ObjNameIs(cls, "SoundCue"))) {
                // Verify outer chain belongs to this weapon's audio package (e.g. A_WP_*.Foley.<cue>).
                uint32_t o1 = 0, o2 = 0; char n1[64]{}, n2[64]{};
                SafeU32(obj + g_offOuter, &o1);
                if (o1) { ReadObjName(o1, n1, sizeof(n1)); SafeU32(o1 + g_offOuter, &o2); }
                if (o2) ReadObjName(o2, n2, sizeof(n2));
                if (strstr(n1, wantPkg) || strstr(n2, wantPkg) || !strcmp(n1, "Foley")) {
                    foundCue = obj;
                    Log("[gun] found manual %s SoundCue %s.%s.%s @ %p",
                        cycleWord, n2, n1, name, (void*)(uintptr_t)obj);
                }
            }
        }
        if (g_gunAnimNotifiesOff >= 0 && g_gunSeqNameOff >= 0) {
            if (isSeq || (unknown && ObjNameIs(objCls, "AnimSequence"))) {
                ++seqs;
                uint32_t outer = 0, seqIdx = 0; char outerName[64]{}, seqName[64]{};
                if (SafeU32(obj + g_offOuter, &outer) && ReadObjName(outer, outerName, sizeof(outerName)) &&
                    strstr(outerName, wantAnimSub) &&
                    SafeU32(obj + g_gunSeqNameOff, &seqIdx) && NameOf(seqIdx, seqName, sizeof(seqName)))
                    GunDiagSequenceSeen(obj, outerName, seqName);
                if (SafeU32(obj + g_offOuter, &outer) && ReadObjName(outer, outerName, sizeof(outerName)) &&
                    strstr(outerName, wantAnimSub) &&
                    SafeU32(obj + g_gunSeqNameOff, &seqIdx) && NameOf(seqIdx, seqName, sizeof(seqName)) &&
                    (!_stricmp(seqName, "standfire") || !_stricmp(seqName, "zoomfire"))) {
                    // First-person arm sets only: AS_AI_* (enemies) and AS_F3P_* keep their animation.
                    float rate = 0.0f;
                    if (g_gunSeqRateScaleOff >= 0 && !strncmp(outerName, "AS_C1P_", 7) &&
                        SafeRead(obj + g_gunSeqRateScaleOff, &rate, sizeof(rate)) && std::isfinite(rate) &&
                        rate > 0.0f && rate < kGunFireAnimRateScale) {
                        if (WriteRigBytes(obj + g_gunSeqRateScaleOff, &kGunFireAnimRateScale, sizeof(float)))
                            Log("[gun] %s.%s RateScale %.2f -> %.0f: fire animation ends on the hold pose at once,"
                                " hands stay with the controllers", outerName, seqName, rate, kGunFireAnimRateScale);
                        else
                            Log("[gun] %s.%s RateScale write FAILED - the arms will still play the shot",
                                outerName, seqName);
                    }
                    UE3Array32 arr{};
                    if (ReadUE3Array(obj, g_gunAnimNotifiesOff, 64, &arr) && arr.count > 0) {
                        GunDiagDumpNotifies(outerName, seqName, arr);
                        const uint32_t zero = 0;
                        if (WriteRigBytes(obj + g_gunAnimNotifiesOff + 4, &zero, sizeof(zero))) {
                            Log("[gun] muted %u auto-%s anim notifies on %s.%s",
                                (unsigned)arr.count, cycleWord, outerName, seqName);
                        }
                    }
                }
            }
        }
    }
    if (!foundCue) Log("[gun] manual cycle SoundCue '%s' not found in GObjects", wantCue);
    InterlockedExchange(&g_gunCycleScanCue, (LONG)foundCue);
    InterlockedExchange(&g_gunCycleScanWeapon, (LONG)job.weapon);
    Log("[gun] cycle scan for %s took %.0f ms on a worker thread (%u objects, %d anim sequences%s)",
        wantAnimSub, NowMs() - t0, count, seqs,
        (s_soundCueCls && s_animSeqCls) ? "" : ", class pointers NOT found - slow name path");
}

static DWORD WINAPI GunCycleScanThread(LPVOID)
{
    GunCycleScanJob job = g_gunCycleScanJob;
    for (;;) {
        GunCycleScanRun(job);
        // A pickup that arrived while this ran is scanned next, rather than dropped. Re-checked
        // after clearing Busy, so one queued in that gap is not lost either.
        if (InterlockedExchange(&g_gunCycleScanHasPending, 0) == 0) {
            InterlockedExchange(&g_gunCycleScanBusy, 0);
            if (InterlockedCompareExchange(&g_gunCycleScanHasPending, 0, 0) == 0 ||
                InterlockedCompareExchange(&g_gunCycleScanBusy, 1, 0) != 0)
                return 0;
            InterlockedExchange(&g_gunCycleScanHasPending, 0);
        }
        job = g_gunCycleScanPending;
    }
}

// The cue the worker found, once it is for the weapon currently held.
static uint32_t GunCycleCue()
{
    if (!g_gun.cycleSoundCue && g_gun.weapon &&
        (uint32_t)InterlockedCompareExchange(&g_gunCycleScanWeapon, 0, 0) == g_gun.weapon)
        g_gun.cycleSoundCue = (uint32_t)InterlockedCompareExchange(&g_gunCycleScanCue, 0, 0);
    return g_gun.cycleSoundCue;
}

// Offset of a named parameter of a UFunction, or -1. Same child walk as CombatParameter.
static int GunFunctionParamOffset(uintptr_t fn, const char* name)
{
    if (!fn || g_offNext < 0 || g_offOuter < 0 || g_offPropOff < 0) return -1;
    for (int head : { 0x4C, 0x70 }) {
        uint32_t cur = 0;
        if (!SafeU32(fn + head, &cur)) continue;
        for (int i = 0; cur >= 0x10000 && i < 64; ++i) {
            uint32_t owner = 0, off = 0, next = 0;
            if (!SafeU32(cur + g_offOuter, &owner) || owner != fn) break;
            if (ObjNameIs(cur, name) && SafeU32(cur + g_offPropOff, &off) && off < 64) return (int)off;
            if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
            cur = next;
        }
    }
    return -1;
}

#include "game_sound.inl"

// where: the hand working the action, in world UU. Actor.PlaySound's optional parameters are
// all "supplied" through ProcessEvent, so a zeroed block asks for SoundLocation (0,0,0) - the
// map origin, out of earshot. It is now set to the hand, and the sound kept local.
static void GunTriggerManualCycleEffects(uint32_t weapon, const MEVR_Vec3* where)
{
    if (!weapon) return;
    GunCycleCue();   // adopt the worker's result if it has arrived
    bool ejectOk = false, soundOk = false;
    if (g_gunShellEjectFn) {
        uint32_t empty[4]{};
        ejectOk = CombatCall(weapon, g_gunShellEjectFn, empty);
    }
    int route = kSoundNone;
    if (g_gun.cycleSoundCue) route = GamePlayCue(weapon, g_gun.cycleSoundCue, where);
    soundOk = route != kSoundNone;
    Log("[gundiag] cycle effects: shell eject %s, sound %s (cue %08X) at (%.0f %.0f %.0f)",
        !g_gunShellEjectFn ? "NO FUNCTION" : ejectOk ? "called" : "CALL FAILED",
        !g_gun.cycleSoundCue ? "NO CUE" : SoundRouteName(route),
        g_gun.cycleSoundCue, where ? where->x : 0.0f, where ? where->y : 0.0f, where ? where->z : 0.0f);
}

static void GunResetState(uint32_t weapon)
{
    const uint32_t prev = g_gun.weapon;
    g_gun = GunState{};
    g_gun.weapon = weapon;
    g_gunWeaponMesh1p = 0;
    if (weapon && g_combatMesh1p >= 0) {
        uint32_t wm = 0;
        if (SafeU32(weapon + g_combatMesh1p, &wm) && LooksLikeRigObject(wm, "TdSkeletalMeshComponent"))
            g_gunWeaponMesh1p = wm;
    }
    g_gun.recoil.seed(0x12345u ^ weapon);
    InterlockedExchange(&g_gunTriggerBlock, 0);
    if (!weapon) {
        GunPublishScope(GunScopeWorld{});
        if (prev) Log("[gun] weapon %p released", (void*)(uintptr_t)prev);
        return;
    }
    g_gun.cls = GunClassOf(weapon, g_gun.className, sizeof(g_gun.className));
    const G::GunProfile& p = GunProfileNow();
    g_gun.cycle.reset(true);   // a picked-up gun arrives with a round chambered
    GunGameRecoil(weapon, true);
    GunGameWeaponType(weapon, true);
    GunSetupManualCycle(weapon);
    uint8_t type = 0xFF;
    if (g_gunTypeOff >= 0) SafeRead(weapon + g_gunTypeOff, &type, 1);
    Log("*** [gun] equipped %s -> class '%s' (game WeaponType %u: %s) | %s-handed, stock %s, scope %s,"
        " cycle %s%s | weight %.1f Hz / %.0f deg lag at %d%%, droop %.0f deg, recoil %d%%, haptics %d%%",
        g_gun.className, p.name, type, type == 1 ? "heavy" : type == 2 ? "light" : "?",
        p.twoHanded ? "two" : "one", p.stock ? "yes" : "no", p.scope ? "yes" : "no",
        p.cycle == G::Cycle::Pump ? "pump" : p.cycle == G::Cycle::Bolt ? "bolt" : "none",
        p.cycle != G::Cycle::None ? (g_gunCycleRequired ? " (required)" : " (automatic)") : "",
        p.followHz, p.lagBoundDeg, g_gunWeightPct, p.droopDeg, g_gunRecoilPct, g_gunHapticPct);
}

// Learn the barrel axis in the RightWeapon bone frame: the muzzle socket axis that best lines up
// with bone->muzzle. Socket conventions differ between weapon meshes; a long gun's bore sits a
// few cm above the grip, so the raw bone->muzzle vector alone would aim several degrees high.
static void GunLearnBarrel(uint32_t weapon)
{
    if (g_gun.barrelKnown || g_gun.learnTries >= 40 || g_frames - g_gun.learnFrame < 15) return;
    if (g_combatMesh1p < 0 || g_combatMuzzleName < 0 || !g_combatSocketFn || !g_probeMesh1p ||
        g_offMeshSpaceBases < 0 || g_offPrimitiveLocalToWorld < 0) return;
    g_gun.learnFrame = g_frames;
    ++g_gun.learnTries;
    uint32_t mesh = 0;
    if (!SafeU32(weapon + g_combatMesh1p, &mesh) || !LooksLikeRigObject(mesh, "TdSkeletalMeshComponent")) {
        Log("[gun] barrel learn #%d: no first-person weapon mesh", g_gun.learnTries);
        return;
    }
    struct SocketParms { uint32_t name[2]; MEVR_Vec3 location; int32_t rotation[3]; uint32_t found; } sp{};
    if (!SafeRead(weapon + g_combatMuzzleName, sp.name, sizeof(sp.name)) ||
        !CombatCall(mesh, g_combatSocketFn, &sp) || sp.found != 1 || !FiniteVec(sp.location)) {
        Log("[gun] barrel learn #%d: muzzle socket not found", g_gun.learnTries);
        return;
    }
    UE3Array32 bases{};
    UE3Matrix44 l2w{}, bone{};
    if (!ReadUE3Array(g_probeMesh1p, g_offMeshSpaceBases, 512, &bases) || bases.count <= 49 ||
        !SafeRead(g_probeMesh1p + g_offPrimitiveLocalToWorld, &l2w, sizeof(l2w)) ||
        !SafeRead(bases.data + 49 * sizeof(UE3Matrix44), &bone, sizeof(bone))) return;
    MEVR_Vec3 axes[3];
    if (!BoneWorldBasis(bases.data, bases.count, l2w, 49, axes)) return;
    const MEVR_Vec3 origin = GunCompToWorld(l2w, { bone.m[3][0], bone.m[3][1], bone.m[3][2] });
    const G::V3 toMuzzle = G::Sub(GV(sp.location), GV(origin));
    const float dist = G::Len(toMuzzle);
    if (!(dist > 4.0f) || dist > 160.0f) {
        Log("[gun] barrel learn #%d: muzzle %.1f UU from RightWeapon - not attached there yet",
            g_gun.learnTries, dist);
        return;
    }
    const G::V3 dir = G::Norm(toMuzzle);
    // Socket world axes from its rotator (same convention as the pistol muzzle code).
    const float half = 3.14159265358979323846f / 65536.0f;
    const float hp = (float)(int16_t)sp.rotation[0]*half, hy = (float)(int16_t)sp.rotation[1]*half,
                hr = (float)(int16_t)sp.rotation[2]*half;
    const XrQuaternionf q = MultiplyQuaternion(MultiplyQuaternion({0,0,sinf(hy),cosf(hy)}, {0,-sinf(hp),0,cosf(hp)}),
                                               {-sinf(hr),0,0,cosf(hr)});
    const char* axisName[3] = { "X", "Y", "Z" };
    int best = -1; float bestDot = 0; G::V3 bestAxis{};
    for (int i = 0; i < 3; ++i) {
        MEVR_Vec3 e{}; if (i == 0) e.x = 1; else if (i == 1) e.y = 1; else e.z = 1;
        const G::V3 a = GV(RotateByQuaternion(q, e));
        const float d = G::Dot(a, dir);
        if (fabsf(d) > fabsf(bestDot)) { bestDot = d; best = i; bestAxis = d < 0 ? G::Mul(a, -1) : a; }
    }
    const bool socketAxis = fabsf(bestDot) >= 0.90f;
    const G::V3 barrel = socketAxis ? bestAxis : dir;
    const G::V3 local = G::Norm({ G::Dot(barrel, GV(axes[0])), G::Dot(barrel, GV(axes[1])), G::Dot(barrel, GV(axes[2])) });
    const float along = G::Dot(toMuzzle, barrel);
    // The weapon mesh follows last frame's bone, so a fast-moving hand skews one sample. Accept
    // only when two consecutive samples agree within 1.5 degrees, then average them.
    if (!g_gun.candidateValid || G::Dot(local, g_gun.candidateDir) < cosf(1.5f * G::kDeg)) {
        g_gun.candidateValid = true;
        g_gun.candidateDir = local;
        g_gun.candidateDist = along;
        if (g_gun.learnTries == 1 || g_gun.learnTries % 10 == 0)
            Log("[gun] barrel learn #%d: sample taken, waiting for a steady second one", g_gun.learnTries);
        return;
    }
    g_gun.barrelLocal = G::Norm(G::Add(local, g_gun.candidateDir));
    g_gun.muzzleDist = 0.5f * (along + g_gun.candidateDist);
    g_gun.barrelKnown = true;
    Log("*** [gun] barrel learned for %s: %s socket %s%s (dot %.3f with bone->muzzle) -> bone-local"
        " (%.3f %.3f %.3f), muzzle %.1f UU ahead of the grip (%.1f straight-line)",
        g_gun.className, socketAxis ? "using" : "NOT using", bestDot < 0 ? "-" : "+", axisName[best < 0 ? 0 : best],
        bestDot, g_gun.barrelLocal.x, g_gun.barrelLocal.y, g_gun.barrelLocal.z, g_gun.muzzleDist, dist);
}

static void GunOnShot(int count)
{
    const G::GunProfile& p = GunProfileNow();
    const float hold = G::HoldMultiplier(p, g_gun.latch.latched(), g_gun.braced);
    for (int i = 0; i < count; ++i) g_gun.recoil.shot(p.recoil, hold, (float)g_gunRecoilPct / 100.0f);
    g_gun.shots += count;
    if (g_gun.shots <= 3 || g_gun.shots % 25 == 0) { g_gun.peakUntil = NowMs() + 350.0; g_gun.peakRise = 0; g_gun.peakPush = 0; }
    if (!g_standardControllerActive && g_gunHapticPct > 0) {
        const float user = (float)g_gunHapticPct / 100.0f * g_hapticStrength;
        float amp = 0, sec = 0;
        const int primary = CombatHoldingHand() == 0 ? 0 : 1;
        G::ShotHaptic(p, hold, user, false, &amp, &sec);
        HapticSend(primary, amp, sec);
        if (g_gun.latch.latched()) {
            G::ShotHaptic(p, hold, user, true, &amp, &sec);
            HapticSend(1 - primary, amp, sec);
        }
    }
    if (p.cycle != G::Cycle::None && g_gunCycleRequired) {
        g_gun.cycle.onShot();
        g_gunDiagShotMs = NowMs();
        memset(g_gunDiagMaxCm, 0, sizeof(g_gunDiagMaxCm));
        memset(g_gunDiagMaxDeg, 0, sizeof(g_gunDiagMaxDeg));
        g_gunDiagCalls = 0;
        InterlockedExchange(&g_gunTriggerBlock, 1);
    }
    if (g_gun.shots <= 3 || g_gun.shots % 25 == 0)
        Log("[gun] shot #%ld (%s): hold x%.2f (%s%s), kick sized %.1f deg%s", g_gun.shots, p.name, hold,
            g_gun.latch.latched() ? "two hands" : "one hand", g_gun.braced ? ", stock braced" : "",
            p.recoil.riseDeg * hold * (float)g_gunRecoilPct / 100.0f,
            (p.cycle != G::Cycle::None && g_gunCycleRequired) ?
                (p.cycle == G::Cycle::Pump ? " - pump to chamber the next round" : " - work the bolt") : "");
}

// ------------------------------------------------------------------ enemy gun drops
// A killed TdBotPawn throws its weapon only when MainWeaponAmmo_Dropped is non-zero, and that
// number becomes the dropped gun's ammo. The AI template sets it per enemy type and difficulty
// (a level can override it), and many are zero. With EnemyGunDrops on, every enemy carrying a
// grabbable gun gets a non-zero value: its disarm amount if it has one, else a class default.
// Re-checked every half second, since the game sets the value when the enemy spawns.
static int g_dropWorldOff = -1, g_dropPawnListOff = -1, g_dropNextPawnOff = -1, g_dropAmmoOff = -1, g_dropDisarmOff = -1;

static int GunDropDefaultAmmo(G::GunClass c)
{
    switch (c) {
    case G::GunClass::Pistol: return 12;
    case G::GunClass::Taser: return 3;
    case G::GunClass::Smg: case G::GunClass::CompactSmg: return 30;
    case G::GunClass::MachineGun: return 60;
    case G::GunClass::PumpShotgun: return 6;
    case G::GunClass::Sniper: return 5;
    default: return 30;
    }
}

static void GunEnemyDropsTick(uintptr_t player)
{
    static long lastScan = -1000;
    static long forced = 0;
    if (!g_enemyGunDrops || g_frames - lastScan < 45) return;
    lastScan = g_frames;
    if (g_dropWorldOff < 0 || g_dropPawnListOff < 0 || g_dropNextPawnOff < 0 || g_dropAmmoOff < 0 || g_offWeapon < 0) {
        static bool warned = false;
        if (!warned) { warned = true; Log("*** [gun] enemy gun drops unavailable: metadata missing"); }
        return;
    }
    uint32_t world = 0, cur = 0;
    if (g_dropWorldOff < 0 || !SafeU32(player + g_dropWorldOff, &world) || !world || !SafeU32(world + g_dropPawnListOff, &cur)) return;
    for (int i = 0; cur && i < 256; ++i) {
        const uintptr_t p = cur;
        if (!SafeU32(p + g_dropNextPawnOff, &cur)) break;
        if (p == player) continue;
        // The VR disarm took this enemy's gun and zeroed its drop: forcing it back would spawn a
        // second gun. A dead enemy has already dropped (or not) whatever it was going to.
        if (p == g_disarmNoDropPawn && NowMs() < g_disarmNoDropUntilMs) continue;
        int32_t health = 1;
        if (g_bhHealthOff >= 0 && SafeRead(p + g_bhHealthOff, &health, 4) && health <= 0) continue;
        char cls[64] = "";
        if (!ReadClassName(p, cls, sizeof(cls)) || !strstr(cls, "TdBotPawn")) continue;
        uint32_t weapon = 0;
        int32_t dropped = 0;
        if (!SafeU32(p + g_offWeapon, &weapon) || !weapon || !SafeRead(p + g_dropAmmoOff, &dropped, 4) || dropped != 0)
            continue;
        char wcls[64] = "";
        if (!ReadClassName(weapon, wcls, sizeof(wcls))) continue;
        const G::GunClass gc = G::Classify(wcls);
        if (gc == G::GunClass::None) continue;   // riot shield, bag, grenade: not a grabbable gun
        int32_t ammo = 0;
        if (g_dropDisarmOff < 0 || !SafeRead(p + g_dropDisarmOff, &ammo, 4) || ammo <= 0 || ammo > 500)
            ammo = GunDropDefaultAmmo(gc);
        if (WriteRigBytes(p + g_dropAmmoOff, &ammo, 4) && (++forced <= 10 || forced % 50 == 0))
            Log("[gun] enemy %s (%p) will drop its %s with %d rounds (the game had it drop nothing) [#%ld]",
                cls, (void*)p, wcls, ammo, forced);
    }
}

// Game-thread tick: weapon changes, barrel learning, shot detection by ammo count.
static void GunTick(uintptr_t pawn, uint32_t weapon)
{
    if (pawn != g_playerPawn) return;
    GunEnemyDropsTick(pawn);
    // Only while the tracked hands can actually hold it: with GUNS off (or a gamepad) nothing
    // would ever run the pump/bolt check, and a blocked trigger would stay blocked.
    const bool active = g_gunTracking && g_pistolHands && g_motionHands && !g_standardControllerActive &&
                        g_combatReady && !g_combatFault;
    const uint32_t tracked = (active && weapon && GunIsTracked(weapon)) ? weapon : 0;
    if (tracked != g_gun.weapon) {
        // Still held but no longer tracked (setting turned off): give the game its recoil back.
        // A dropped instance is left alone - it may already be gone.
        if (g_gun.weapon && g_gun.weapon == weapon) {
            GunGameRecoil(g_gun.weapon, false);
            GunGameWeaponType(g_gun.weapon, false);
        }
        GunResetState(tracked);
    }
    GunApplyMoveSpeed(pawn, tracked);
    static const char* lastWhy = nullptr;
    static const char* lastRedirect = nullptr;
    static long lastStateLog = -1000;
    if (tracked && (g_gun.skipWhy != lastWhy || g_weaponRedirectWhy != lastRedirect) &&
        g_frames - lastStateLog >= 45) {
        lastStateLog = g_frames;
        lastWhy = g_gun.skipWhy; lastRedirect = g_weaponRedirectWhy;
        Log("[gun] state: redirect '%s', presentation '%s'", lastRedirect ? lastRedirect : "?", lastWhy);
    }
    if (!tracked) { g_gunWeaponMesh1p = 0; InterlockedExchange(&g_gunGripMask, 0); return; }
    // Armed jumps: TdMove_Jump uses BaseJumpZHeavy and skips ledge grabs when GetWeaponType() is
    // heavy (1). Name the type the game sees at each jump so a shallow jump can be told apart from
    // a gun class that is meant to stay heavy (machine gun, sniper).
    {
        static uint8_t s_lastMove = 0xFF;
        uint8_t mv = 0xFF;
        if (g_offMoveState >= 0 && SafeRead(pawn + g_offMoveState, &mv, 1) && mv != s_lastMove) {
            if (mv == 11) {
                uint8_t wt = 0xFF, anim = 0xFF;
                if (g_gunTypeOff >= 0) SafeRead(tracked + g_gunTypeOff, &wt, 1);
                if (g_offWeaponAnimState >= 0) SafeRead(pawn + g_offWeaponAnimState, &anim, 1);
                Log("[gun] jump with %s: game WeaponType %u (%s), weapon anim state %u", g_gun.className, wt,
                    wt == 1 ? "heavy - shallow jump, no ledge grab" : wt == 2 ? "light - full jump" : "?", anim);
            }
            s_lastMove = mv;
        }
    }
    if (!g_gunWeaponMesh1p && g_combatMesh1p >= 0) {
        uint32_t wm = 0;
        if (SafeU32(tracked + g_combatMesh1p, &wm) && LooksLikeRigObject(wm, "TdSkeletalMeshComponent"))
            g_gunWeaponMesh1p = wm;
    }
    if (g_gunBoundsScaleOff >= 0) {
        auto boostBounds = [&](uintptr_t comp) {
            float bs = 0.0f;
            if (comp && SafeRead(comp + g_gunBoundsScaleOff, &bs, sizeof(bs)) && std::isfinite(bs) && bs > 0.0f && bs < 10.0f) {
                const float big = 10.0f;
                WriteRigBytes(comp + g_gunBoundsScaleOff, &big, sizeof(big));
            }
        };
        boostBounds(g_gunWeaponMesh1p);
        boostBounds(g_probeMesh1p);
    }
    {
        const int holding = CombatHoldingHand() == 0 ? 0 : 1;
        LONG mask = 0;
        if (!g_gun.primaryReleased) mask |= 1L << holding;
        if (g_gun.latch.latched())  mask |= 1L << (1 - holding);
        const int dualHand = DualWieldHand();   // the second pistol's grip is not a grab either
        if (dualHand >= 0 && dualHand <= 1) mask |= 1L << dualHand;
        InterlockedExchange(&g_gunGripMask, mask);
    }
    GunLearnBarrel(tracked);
    if (g_gunAmmoOff >= 0) {
        int32_t ammo = 0;
        if (SafeRead(tracked + g_gunAmmoOff, &ammo, sizeof(ammo)) && ammo >= 0 && ammo < 10000) {
            if (g_gun.ammoKnown && ammo < g_gun.lastAmmo) {
                const int n = g_gun.lastAmmo - ammo;
                GunOnShot(n > 3 ? 3 : n);
            }
            g_gun.ammoKnown = true;
            g_gun.lastAmmo = ammo;
        }
    }
}

// Support-hand IK: while latched, the support hand sits on the gun's fore-end (or the pump/bolt
// handle position) instead of the raw controller. Called where the hand effector is written.
static void GunSnapSupportHand(int hand, MEVR_Vec3* effector)
{
    if (!effector || !g_gun.supportValid || hand != g_gun.supportHand || g_frames - g_gun.supportFrame > 3) return;
    *effector = g_gun.supportWorld;
}

static bool GunIsScopeActive()
{
    return g_gunTracking && g_gun.weapon != 0 &&
           (g_gun.scopeActive || InterlockedCompareExchange(&g_scopeAimEye, -1, -1) >= 0);
}

// The trace direction for the current shot: the presented (weighted, drooped, kicked) barrel.
static bool GunBarrelAim(uintptr_t weapon, int32_t aim[3])
{
    if (!g_gunTracking || weapon != g_gun.weapon || !g_gun.barrelWorldValid ||
        g_frames - g_gun.barrelFrame > 3) return false;
    const MEVR_Vec3& b = g_gun.barrelWorld;
    const float units = 32768.0f / 3.14159265358979323846f;
    aim[0] = (int32_t)lroundf(atan2f(b.z, sqrtf(b.x*b.x + b.y*b.y)) * units);
    aim[1] = (int32_t)lroundf(atan2f(b.y, b.x) * units);
    aim[2] = 0;
    return true;
}

// ------------------------------------------------------------------ bone-space helpers
// Row-vector affine, the UE3 convention: p' = p.x*r[0] + p.y*r[1] + p.z*r[2] + t, and a child's
// component transform is AffMul(local, parent).
static GunAff AffMul(const GunAff& a, const GunAff& b)
{
    GunAff o;
    for (int i = 0; i < 3; ++i)
        o.r[i] = G::Add(G::Add(G::Mul(b.r[0], a.r[i].x), G::Mul(b.r[1], a.r[i].y)), G::Mul(b.r[2], a.r[i].z));
    o.t = G::Add(G::Add(G::Add(G::Mul(b.r[0], a.t.x), G::Mul(b.r[1], a.t.y)), G::Mul(b.r[2], a.t.z)), b.t);
    return o;
}
static GunAff AffInv(const GunAff& a)   // rotation with uniform scale
{
    float s2 = G::Dot(a.r[0], a.r[0]);
    if (!(s2 > 1e-8f)) s2 = 1.0f;
    GunAff o;
    o.r[0] = G::Mul(G::V3{ a.r[0].x, a.r[1].x, a.r[2].x }, 1.0f / s2);
    o.r[1] = G::Mul(G::V3{ a.r[0].y, a.r[1].y, a.r[2].y }, 1.0f / s2);
    o.r[2] = G::Mul(G::V3{ a.r[0].z, a.r[1].z, a.r[2].z }, 1.0f / s2);
    o.t = G::Mul(G::Add(G::Add(G::Mul(o.r[0], a.t.x), G::Mul(o.r[1], a.t.y)), G::Mul(o.r[2], a.t.z)), -1.0f);
    return o;
}
static GunAff AffFromMat(const UE3Matrix44& m)
{
    GunAff o;
    for (int i = 0; i < 3; ++i) o.r[i] = { m.m[i][0], m.m[i][1], m.m[i][2] };
    o.t = { m.m[3][0], m.m[3][1], m.m[3][2] };
    return o;
}
static void AffToMat(const GunAff& a, UE3Matrix44* m)
{
    for (int i = 0; i < 3; ++i) { m->m[i][0] = a.r[i].x; m->m[i][1] = a.r[i].y; m->m[i][2] = a.r[i].z; m->m[i][3] = 0; }
    m->m[3][0] = a.t.x; m->m[3][1] = a.t.y; m->m[3][2] = a.t.z; m->m[3][3] = 1;
}
static bool AffFinite(const GunAff& a)
{
    for (int i = 0; i < 3; ++i) if (!std::isfinite(a.r[i].x + a.r[i].y + a.r[i].z)) return false;
    return std::isfinite(a.t.x + a.t.y + a.t.z);
}
// Rotate a bone's axes by d and move it about pivot, then shift (all component space).
static GunAff AffRotateAbout(const GunAff& a, G::Q d, G::V3 pivot, G::V3 shift)
{
    GunAff o;
    for (int i = 0; i < 3; ++i) o.r[i] = G::QRot(d, a.r[i]);
    o.t = G::Add(G::Add(pivot, G::QRot(d, G::Sub(a.t, pivot))), shift);
    return o;
}
// Partway from a to b: positions lerped, axes slerped (scale kept from a). Used to ease a hand
// onto and off the bolt instead of snapping it.
static GunAff GunBlendAff(const GunAff& a, const GunAff& b, float w)
{
    if (w <= 0.0f) return a;
    if (w >= 1.0f) return b;
    GunAff out = a;
    out.t = G::Add(a.t, G::Mul(G::Sub(b.t, a.t), w));
    G::V3 aa[3], ba[3];
    for (int i = 0; i < 3; ++i) { aa[i] = G::Norm(a.r[i]); ba[i] = G::Norm(b.r[i]); }
    G::Q qa, qb;
    if (!GunQuatFromAxes(aa[0], aa[1], aa[2], &qa) || !GunQuatFromAxes(ba[0], ba[1], ba[2], &qb)) return w < 0.5f ? a : b;
    const G::Q q = G::QSlerp(qa, qb, w);
    const float sc = G::Len(a.r[0]);
    out.r[0] = G::Mul(G::QRot(q, { 1, 0, 0 }), sc);
    out.r[1] = G::Mul(G::QRot(q, { 0, 1, 0 }), sc);
    out.r[2] = G::Mul(G::QRot(q, { 0, 0, 1 }), sc);
    return out;
}

static void GunMoveBlock(GunAff* sb, int first, int last, int skip, const GunAff& from, const GunAff& to)
{
    const GunAff inv = AffInv(from);
    for (int b = first; b <= last; ++b) if (b != skip) sb[b] = AffMul(AffMul(sb[b], inv), to);
}

// Called by CombatRedirectWeaponBone with the one-hand RightWeapon matrix (component space)
// before it is written. Applies lever, weight, droop and recoil to the gun AND the gun hand
// (pivoting at that hand, so the hand stays on the grip), and places the support hand on the
// gun in the same frame.
static void GunPresent(uintptr_t mesh, uint32_t bones, int count, int hand, UE3Matrix44* weapon)
{
    g_gun.supportValid = false;
    if (!g_gunTracking || !weapon || !g_gun.weapon) { g_gun.skipWhy = "no tracked weapon"; return; }
    if (!g_gun.barrelKnown) { g_gun.skipWhy = "barrel not learned yet"; return; }
    if (count <= 68 || count > 128) { g_gun.skipWhy = "unexpected skeleton"; return; }
    const G::GunProfile& p = GunProfileNow();
    const double now = NowMs();
    float dt = g_gun.lastMs > 0 ? (float)((now - g_gun.lastMs) / 1000.0) : 0.0f;
    g_gun.lastMs = now;
    if (dt < 0) dt = 0;

    UE3Matrix44 l2w{};
    if (!SafeRead(mesh + g_offPrimitiveLocalToWorld, &l2w, sizeof(l2w))) { g_gun.skipWhy = "LocalToWorld"; return; }
    static UE3Matrix44 raw[128];
    if (!SafeRead(bones, raw, sizeof(UE3Matrix44) * count)) { g_gun.skipWhy = "SpaceBases"; return; }
    static GunAff sb[128];
    for (int i = 0; i < count; ++i) sb[i] = AffFromMat(raw[i]);
    const GunAff w1 = AffFromMat(*weapon);   // one-hand weapon pose from the redirect
    G::V3 ax[3];
    for (int i = 0; i < 3; ++i) ax[i] = G::Norm(w1.r[i]);
    G::Q qO;
    if (!GunQuatFromAxes(ax[0], ax[1], ax[2], &qO)) { g_gun.skipWhy = "bone basis is not a rotation"; return; }
    const int primaryBone = hand == 0 ? 19 : 48;
    const int supportBone = hand == 0 ? 48 : 19;
    const G::V3 pivot = sb[primaryBone].t;                 // the gun hand: lag and recoil pivot here
    const float uu = g_worldScale / 100.0f;                // UU per cm

    // Raw tracked hands (world -> component), never the IK-solved bones.
    P13PoseSnapshot pose{};
    ReadP13PoseSnapshot(&pose);
    const auto& supportPose = hand == 0 ? pose.right : pose.left;
    const auto& primaryPose = hand == 0 ? pose.left : pose.right;
    const int other = 1 - hand;
    const bool supportTracked = supportPose.active && supportPose.worldValid;
    g_gun.grip[0].update(g_gripValue[0], pose.left.active);
    g_gun.grip[1].update(g_gripValue[1], pose.right.active);
    const G::V3 supportComp = supportTracked ? GV(GunWorldToComp(l2w, supportPose.worldPosition)) : pivot;
    const G::V3 primaryComp = primaryPose.worldValid ? GV(GunWorldToComp(l2w, primaryPose.worldPosition)) : pivot;

    // Gun frame: +X down the barrel. qB maps it onto the learned barrel axis of the bone frame.
    const G::Q qB = G::QFromTo({ 1, 0, 0 }, g_gun.barrelLocal);
    const G::Q qG = G::QNorm(G::QMul(qO, qB));
    const G::V3 fwd1 = G::QRot(qG, { 1, 0, 0 });
    const G::V3 upC = G::Norm(GV(GunWorldDirToComp(l2w, { 0, 0, 1 })));
    auto sideAxes = [&](G::V3 f, G::V3* rightOut, G::V3* upOut) {
        G::V3 r = G::Cross(upC, f);
        r = G::Len(r) > 1e-3f ? G::Norm(r) : G::Norm(G::Cross({ 0, 0, 1 }, f));
        *rightOut = r; *upOut = G::Cross(f, r);
    };

    // Exact mesh-measured weapon geometry in Wep_Root (RightWeapon bone 49) local cm.
    // Replaces the broken LocalAtoms bone-chain read (which placed the support point ~90 cm off
    // to the side) and works identically for both right-handed and left-handed play.
    const G::WeaponGeom geom = G::GeometryFor(g_gun.className);
    auto rootPoint = [&](const GunAff& wp, G::V3 localCm) -> G::V3 {
        return G::Add(wp.t,
            G::Add(G::Mul(wp.r[0], localCm.x * uu),
            G::Add(G::Mul(wp.r[1], localCm.y * uu),
                   G::Mul(wp.r[2], localCm.z * uu))));
    };
    auto supportTarget = [&](const GunAff& wp, G::V3 pv, G::V3 f, const GunAff& supportNow) {
        if (g_gun.latchSupportRelValid) return AffMul(g_gun.latchSupportRel, wp);
        GunAff t = supportNow;
        if (geom.hasForeEnd) {
            t.t = rootPoint(wp, geom.supportRoot);
        } else {
            G::V3 r, u; sideAxes(f, &r, &u);
            t.t = G::Add(G::Add(G::Add(pv, G::Mul(f, 2.0f * uu)), G::Mul(r, (hand == 1 ? -4.0f : 4.0f) * uu)),
                         G::Mul(u, -4.0f * uu));   // pistol cup: just under and in front of the gun hand
        }
        return t;
    };
    auto palmOffsetFor = [&](int handIdx, int wristBone) -> G::V3 {
        const int mid1 = handIdx == 0 ? 22 : 51;
        const int idx1 = handIdx == 0 ? 34 : 63;
        if (mid1 >= count || idx1 >= count) return G::V3{};
        const G::V3 knuckles = G::Mul(G::Add(sb[mid1].t, sb[idx1].t), 0.5f);
        const G::V3 d = G::Mul(G::Sub(knuckles, sb[wristBone].t), 0.60f);
        return (G::Len(d) <= 10.0f * uu) ? d : G::V3{};
    };
    // Measure support & bolt distances against the actually drawn gun (including droop and weight)
    // so what the player sees in VR is exactly where their hand grabs.
    const GunAff& hitW = g_gun.drawnValid ? g_gun.drawnWeapon : w1;
    const G::V3 hitFwd = g_gun.drawnValid ? g_gun.drawnFwd : fwd1;
    const GunAff support1 = supportTarget(hitW, pivot, hitFwd, sb[supportBone]);
    const float supportDist = G::Len(G::Sub(supportComp, support1.t)) / uu;
    // Support hand in the one-hand gun frame (cm), relative to the gun hand (for LeverAim).
    const G::V3 supportLocalCm = G::Mul(G::QRot(G::QConj(qG), G::Sub(supportComp, pivot)), 1.0f / uu);
    // The knob with the bolt CLOSED (the pull is measured against this), and where it is now -
    // a bolt left open stays open, and that is where the hand has to go to take it again.
    const G::V3 boltComp = geom.hasBolt ? rootPoint(hitW, geom.boltRoot) : pivot;
    const G::V3 boltNowComp = (geom.hasBolt && p.cycle == G::Cycle::Bolt)
        ? rootPoint(hitW, G::Sub(geom.boltRoot, { 0.0f, 0.0f, g_gun.cycle.travel() })) : boltComp;
    // From the PALM, not the wrist (2026-12-01: "hand wasnt on bolt"). The wrist sits ~6 cm behind
    // the palm, so a wrist test needed a huge radius and fired with the visible hand well off the
    // knob. The palm offset is the same one used to place the hand on the knob once gripped.
    const G::V3 supportPalm = G::Add(supportComp, palmOffsetFor(other, supportBone));
    const G::V3 primaryPalm = G::Add(primaryComp, palmOffsetFor(hand, primaryBone));
    const float supportBoltDist = G::Len(G::Sub(supportPalm, boltNowComp)) / uu;
    const float primaryBoltDist = G::Len(G::Sub(primaryPalm, boltNowComp)) / uu;
    const bool primaryTracked = primaryPose.active && primaryPose.worldValid;
    const float spanCm = G::Len(G::Sub(supportComp, primaryComp)) / uu;
    // Axial rearward displacement along the drawn barrel (positive when pulling toward the shooter).
    const float pumpAxialCm = -G::Dot(G::Sub(supportComp, pivot), hitFwd) / uu;

    const bool cycleNeeded = p.cycle != G::Cycle::None && g_gunCycleRequired;
    const G::CycleConfig cc = G::CycleConfigFor(p.cycle);

    // Two-handed fore-end hold: releasing the primary (trigger) hand while the support hand is
    // still gripping the fore-end transfers hold to the support hand instead of dropping the gun,
    // freeing the primary hand to work the Barrett's right-side bolt handle naturally.
    if (!g_gun.primaryReleased) {
        if (g_gun.latch.latched() && g_gun.latchSupportRelValid && !g_gun.grip[hand].held &&
            g_gun.grip[other].held && supportTracked) {
            g_gun.primaryReleased = true;
            // ---- no swing on letting go (2026-12-01) ----
            // "when i let go with my right hand the left hand moves the weapon alot". From here the
            // gun is derived from the support hand: gun = inverse(rel) x hand. rel was the
            // animation's grip (the game's own WeaponPose left hand), but the support hand's
            // ROTATION is the player's real controller, which is never turned exactly like Faith's
            // animated hand - so the gun swung by that difference. The grip POINT stays the
            // animation's; the rotation is taken from the hand as it is now, against the gun as it
            // was drawn last frame, so letting go changes nothing and the gun then follows the hand.
            const GunAff& gunNow = g_gun.drawnValid ? g_gun.drawnWeapon : w1;
            // Remember where the primary palm sat on the gun: only a squeeze back there re-grips.
            {
                GunAff palmPt = sb[primaryBone];
                palmPt.t = primaryPalm;
                const GunAff loc = AffMul(palmPt, AffInv(gunNow));
                g_gun.primaryGripLocal = loc;
                g_gun.primaryGripLocalValid = AffFinite(loc);
            }
            const GunAff handRel = AffMul(sb[supportBone], AffInv(gunNow));
            if (AffFinite(handRel)) {
                g_gun.latchSupportRelLatched = g_gun.latchSupportRel;
                GunAff rel = handRel;
                rel.t = g_gun.latchSupportRel.t;     // keep the animation's grip point as the pivot
                float dotSum = 0.0f;
                for (int i = 0; i < 3; ++i)
                    dotSum += G::Dot(G::Norm(handRel.r[i]), G::Norm(g_gun.latchSupportRel.r[i]));
                const float offDeg = acosf(G::Clamp((dotSum - 1.0f) * 0.5f, -1.0f, 1.0f)) / G::kDeg;
                const float offCm = G::Len(G::Sub(handRel.t, g_gun.latchSupportRel.t)) / uu;
                g_gun.latchSupportRel = rel;
                g_gun.holdRelSwapped = true;
                Log("[gun] primary hand released while support hand holds %s - fore-end hold active;"
                    " your grip is %.0f deg / %.1f cm off the animation's hand, gun kept where it was",
                    p.name, offDeg, offCm);
            } else {
                Log("[gun] primary hand released while support hand holds %s - fore-end hold active"
                    " (non-finite hand pose: animation grip used)", p.name);
            }
        }
    } else {
        if (!g_gun.grip[other].held || !supportTracked) {
            g_gun.primaryReleased = false;
            Log("[gun] support hand released fore-end hold on %s", p.name);
        } else if (g_gun.grip[hand].rising) {
            // ---- grab what the hand is actually on (2026-12-01) ----
            // "if i grab the air my fist should close and not grab the gun ... i should only grab
            // the trigger if i am on the trigger, and the bolt only if i am on the bolt". No fixed
            // priority: each target needs the palm inside its own radius, and when both are in
            // reach the NEARER one wins - the bolt with a small edge while it needs working, which
            // only decides the in-between cases (palm on the grip: ~1-3 cm from it, ~7-8 cm from
            // the knob). A squeeze on neither is an ordinary fist: the gun stays in the support
            // hand, and this hand's grip is not masked as a gun grip, so it punches and grabs.
            float gripCm = 1e9f;
            if (g_gun.primaryGripLocalValid && primaryTracked) {
                const G::V3 gripW = AffMul(g_gun.primaryGripLocal, hitW).t;
                gripCm = G::Len(G::Sub(primaryPalm, gripW)) / uu;
            }
            const bool gripInReach = !g_gun.primaryGripLocalValid ? primaryTracked : gripCm <= kGunRegripRadiusCm;
            const bool boltInReach = cycleNeeded && p.cycle == G::Cycle::Bolt &&
                                     !g_gun.cycle.chambered() && primaryTracked &&
                                     primaryBoltDist <= cc.grabRadiusCm;
            const bool grabbingBolt = boltInReach &&
                (!gripInReach || primaryBoltDist < gripCm * kGunBoltEdge);
            const bool onGrip = gripInReach && !grabbingBolt;
            if (onGrip) {
                g_gun.primaryReleased = false;
                if (!g_standardControllerActive) HapticSend(hand, 0.16f * g_hapticStrength, 0.020f);
                Log("[gun] primary hand re-gripped %s (%.1f cm from the grip)", p.name, gripCm);
            } else if (grabbingBolt) {
                Log("[gun] free hand squeeze goes to the bolt: %.1f cm from the knob, %.1f cm from the grip",
                    primaryBoltDist, gripCm);
            } else {
                Log("[gun] free hand squeezed %.1f cm from %s's grip (needs %.0f) - fist only, the gun stays"
                    " in the support hand", gripCm, p.name, kGunRegripRadiusCm);
            }
        }
    }
    // Back on two hands (or off the gun): the support hand returns to the animation's grip.
    if (!g_gun.primaryReleased && g_gun.holdRelSwapped) {
        g_gun.latchSupportRel = g_gun.latchSupportRelLatched;
        g_gun.holdRelSwapped = false;
    }

    // Manual bolt cycling: works with the free primary (right) hand while the support (left) hand
    // holds the fore-end, OR with the free support hand while the primary hand holds one-handed.
    bool chamberedNow = false;
    int chamberHapticHand = other;
    if (cycleNeeded && p.cycle == G::Cycle::Bolt) {
        int bHand = -1;
        if (g_gun.cycle.gripped() && g_gun.boltHand >= 0) {
            bHand = g_gun.boltHand;
        } else if (g_gun.primaryReleased) {
            bHand = hand;
        } else if (!g_gun.latch.latched()) {
            bHand = other;
        }
        if (bHand >= 0) {
            const bool bTracked = (bHand == hand) ? primaryTracked : supportTracked;
            const G::V3 bComp = (bHand == hand) ? primaryComp : supportComp;
            const float bDist = (bHand == hand) ? primaryBoltDist : supportBoltDist;
            const int bBone = (bHand == hand) ? primaryBone : supportBone;
            const float boltAxialCm = -G::Dot(G::Sub(bComp, boltComp), hitFwd) / uu;
            const bool boltInside = bTracked && bDist <= cc.grabRadiusCm;
            const bool boltEntered = boltInside && !g_gun.wasBoltInside;
            g_gun.wasBoltInside = boltInside;
            const bool start = (g_gun.grip[bHand].rising || (g_gun.grip[bHand].held && boltEntered)) &&
                               !g_gun.cycle.chambered();
            const float prevTravel = g_gun.cycle.travel();
            // stayOpen: the bolt stays where the hand leaves it and chambers only when pushed home
            // (2026-12-01 - it used to snap home on release and let go of the hand on chambering,
            // which teleported the drawn hand off the knob mid-push).
            chamberedNow = g_gun.cycle.update(start, g_gun.grip[bHand].held && bTracked, bDist, boltAxialCm, cc,
                                              false, true);
            const bool boltNow = g_gun.cycle.gripped();
            const bool rearNow = g_gun.cycle.reachedRear();
            if (boltNow && !g_gun.wasBoltGripped) {
                g_gun.boltHand = bHand;
                g_gun.boltDrawHand = bHand;
                GunAff desiredBolt = sb[bBone];
                desiredBolt.t = G::Sub(rootPoint(hitW, geom.boltRoot), palmOffsetFor(bHand, bBone));
                const GunAff relB = AffMul(desiredBolt, AffInv(hitW));
                g_gun.boltRel = relB;
                g_gun.boltRelValid = AffFinite(relB);
                if (!g_standardControllerActive) HapticSend(bHand, 0.18f * g_hapticStrength, 0.025f);
                Log("[gun] bolt grabbed by %s hand (dist %.1f cm) - pull back %.1f cm then push forward",
                    bHand == 0 ? "LEFT" : "RIGHT", bDist, cc.rearCm);
            } else if (!boltNow) {
                // boltRel stays valid: the hand eases off from where it was drawn.
                if (g_gun.wasBoltGripped)
                    Log("[gun] bolt let go at %.1f cm (%s)", prevTravel,
                        g_gun.cycle.chambered() ? "round chambered" : "stays open - grab it again to finish");
                g_gun.boltHand = -1;
            }
            if (rearNow && !g_gun.wasBoltRear) {
                if (!g_standardControllerActive) HapticSend(bHand, 0.28f * g_hapticStrength, 0.025f);
                const auto& bp = bHand == 0 ? pose.left : pose.right;
                GunTriggerManualCycleEffects(g_gun.weapon, bp.worldValid ? &bp.worldPosition : nullptr);
                Log("[gun] bolt rear stop reached (%.1f cm) - shell ejected + bolt sound, push forward to chamber",
                    g_gun.cycle.travel());
            }
            if (chamberedNow) {
                chamberHapticHand = bHand;
                // The hand STAYS on the knob until the player opens it; the chambered action is
                // locked, so moving back to the grip cannot start another stroke.
                g_gun.wasBoltGripped = boltNow;
                g_gun.wasBoltRear = false;
                Log("[gun] bolt pushed home - round chambered (hand stays on the knob until you let go)");
            } else {
                g_gun.wasBoltGripped = boltNow;
                g_gun.wasBoltRear = rearNow;
            }
        } else {
            g_gun.wasBoltGripped = false;
            g_gun.wasBoltRear = false;
            g_gun.wasBoltInside = false;
            g_gun.boltHand = -1;
        }
    } else {
        g_gun.wasBoltGripped = false;
        g_gun.wasBoltRear = false;
        g_gun.wasBoltInside = false;
        g_gun.boltHand = -1;
    }
    // Ease the drawn hand onto the knob (120 ms) and back to the controller (150 ms).
    {
        const bool onBolt = p.cycle == G::Cycle::Bolt && g_gun.cycle.gripped() && g_gun.boltHand >= 0;
        g_gun.boltBlend = G::Clamp(g_gun.boltBlend + (onBolt ? dt / 0.12f : -dt / 0.15f), 0.0f, 1.0f);
        if (g_gun.boltBlend <= 0.0f && !onBolt) g_gun.boltDrawHand = -1;
    }
    // Where the hand is drawn while on the bolt: the game's own bolt hand (standfire) riding the
    // bolt, or - without one - the hand as grabbed (palm on the knob), moved by the travel.
    auto boltHandTarget = [&](const GunAff& wGun, const G::V3& fwdGun, int h, const GunAff& current) -> GunAff {
        const float travelCm = g_gun.cycle.travel();
        GunAff target = current;
        if (h == 1 && geom.hasAuthoredBoltHand) {
            const G::Q qB = G::QNorm(geom.authoredBoltHandQ);
            GunAff relB{};
            relB.r[0] = G::QRot(qB, { 1, 0, 0 });
            relB.r[1] = G::QRot(qB, { 0, 1, 0 });
            relB.r[2] = G::QRot(qB, { 0, 0, 1 });
            relB.t    = G::Mul(G::Sub(geom.authoredBoltHandPos, { 0.0f, 0.0f, travelCm }), uu);
            target = AffMul(relB, wGun);
        } else if (g_gun.boltRelValid) {
            target = AffMul(g_gun.boltRel, wGun);
            target.t = G::Sub(target.t, G::Mul(fwdGun, travelCm * uu));
        }
        if (!AffFinite(target)) return current;
        return GunBlendAff(current, target, G::Smooth01(g_gun.boltBlend));
    };
    const bool supportBusyWithBolt = p.cycle == G::Cycle::Bolt && g_gun.cycle.gripped() && g_gun.boltHand == other;
    // A hand holding the second pistol (dual_wield.inl) never latches onto the main gun.
    const bool handFree = supportTracked && g_pkMode == PK_NONE && !supportBusyWithBolt && DualWieldHand() != other;
    // While in fore-end hold, the primary hand is free to move anywhere (e.g. to work the bolt)
    // without breaking the support hand's latch on the fore-end.
    const float latchSpan = g_gun.primaryReleased ? 35.0f : spanCm;
    g_gun.latch.update(dt, g_gun.grip[other], handFree, p.supportRadiusCm, supportDist, latchSpan, supportLocalCm,
                       geom.hasForeEnd);
    const bool latched = g_gun.latch.latched();
    if (g_gun.grip[other].rising && !latched && !supportBusyWithBolt)
        Log("[gun] support squeeze NOT latched (%s): %.1f cm from fore-end (radius %.0f), hands %.1f cm apart"
            " (needs %.0f..%.0f), hand %s", p.name, supportDist, p.supportRadiusCm, spanCm,
            G::SupportLatch::kMinSpanCm, G::SupportLatch::kMaxSpanCm,
            !supportTracked ? "NOT TRACKED" : g_pkMode != PK_NONE ? "busy with parkour" : "free");
    if (g_gun.grip[other].rising && geom.hasBolt && !g_gun.cycle.chambered() && !g_gun.cycle.gripped())
        Log("[gun] bolt squeeze missed: %.1f cm from bolt knob (radius %.0f), latched=%d",
            supportBoltDist, cc.grabRadiusCm, latched ? 1 : 0);
    if (latched != g_gun.wasLatched) {
        if (latched) {
            g_gun.latchSupportRelValid = false;
            g_gun.holdRelSwapped = false;   // a fresh latch computes a fresh relation below
            if (hand == 1 && geom.hasAuthoredHand) {
                const G::Q qA = G::QNorm(geom.authoredLeftQ);
                GunAff relS{};
                relS.r[0] = G::QRot(qA, { 1, 0, 0 });
                relS.r[1] = G::QRot(qA, { 0, 1, 0 });
                relS.r[2] = G::QRot(qA, { 0, 0, 1 });
                relS.t    = G::Mul(geom.authoredLeftPos, uu);
                g_gun.latchSupportRel = relS;
                g_gun.latchSupportRelValid = AffFinite(relS);
            } else {
                GunAff desiredSupport = supportTarget(w1, pivot, fwd1, sb[supportBone]);
                desiredSupport.t = G::Sub(desiredSupport.t, palmOffsetFor(other, supportBone));
                const GunAff relS = AffMul(desiredSupport, AffInv(w1));
                g_gun.latchSupportRel = relS;
                g_gun.latchSupportRelValid = AffFinite(relS);
            }
        }
        Log("[gun] support hand %s (%s, %s grip): %.1f cm from the support point, hands %.1f cm apart",
            latched ? "LATCHED" : "released", p.name,
            (hand == 1 && geom.hasAuthoredHand) ? "authored" : geom.hasForeEnd ? "mesh" : "cup",
            supportDist, spanCm);
        if (latched && !g_standardControllerActive) HapticSend(other, 0.18f * g_hapticStrength, 0.025f);
    }
    if (cycleNeeded && p.cycle == G::Cycle::Pump) {
        const bool start = latched && !g_gun.wasLatched;
        chamberedNow = g_gun.cycle.update(start || (latched && !g_gun.cycle.gripped()), latched, supportDist, pumpAxialCm, cc);
        const bool pumpRearNow = g_gun.cycle.reachedRear();
        if (pumpRearNow && !g_gun.wasPumpRear) {
            if (!g_standardControllerActive) HapticSend(other, 0.28f * g_hapticStrength, 0.025f);
            GunTriggerManualCycleEffects(g_gun.weapon, supportPose.worldValid ? &supportPose.worldPosition : nullptr);
            Log("[gun] pump rear stop reached (%.1f cm) - shell ejected + rack sound, push forward to chamber",
                g_gun.cycle.travel());
        }
        g_gun.wasPumpRear = pumpRearNow && !chamberedNow;
    } else {
        g_gun.wasPumpRear = false;
    }
    g_gun.wasLatched = latched;
    if (chamberedNow) {
        if (!g_standardControllerActive) HapticSend(chamberHapticHand, 0.35f * g_hapticStrength, 0.03f);
        Log("[gun] %s cycled by %s hand - round chambered (#%ld)",
            p.cycle == G::Cycle::Pump ? "pump" : "bolt", chamberHapticHand == 0 ? "LEFT" : "RIGHT", g_gun.cycle.cycles());
    }
    const bool blockTrig = g_gun.primaryReleased || (cycleNeeded && !g_gun.cycle.chambered());
    InterlockedExchange(&g_gunTriggerBlock, blockTrig ? 1 : 0);

    // Lever -> scope precision aim -> weight -> droop -> recoil (gun-frame orientations).
    G::Q qL = G::LeverAim(qG, pivot, supportComp, g_gun.latch.localDir(), g_gun.latch.weight() * 0.35f);
    RenderedHeadFrame head{};
    const bool haveHead = GetRenderedHeadFrame(&head);
    if (geom.hasScope && haveHead) {
        const bool optEye = InterlockedCompareExchange(&g_scopeAimEye, -1, -1) >= 0;
        bool eyeBehind = optEye;
        if (!eyeBehind) {
            const G::V3 ocW = GV(GunCompToWorld(l2w, MV(rootPoint(hitW, geom.scopeOcular))));
            const G::V3 fW  = G::Norm(GV(GunCompDirToWorld(l2w, MV(hitFwd))));
            const G::V3 upH = G::Norm(G::Mul(GV(GunCompDirToWorld(l2w, MV(hitW.r[1]))), -1.0f));
            const G::V3 rW  = G::Norm(G::Cross(upH, fW));
            const G::V3 uW  = G::Norm(G::Cross(fW, rW));
            const float halfIpd = g_halfIpdUU > 0.5f ? g_halfIpdUU : 3.2f * uu;
            for (int e = 0; e < 2 && !eyeBehind; ++e) {
                const float s = (e == 0 ? -1.0f : 1.0f) * halfIpd;
                const G::V3 ep = G::Add(GV(head.position), G::Mul(GV(head.right), s));
                const G::ScopeEyeResult sr = G::EvaluateScopeEye(G::Mul(ep, 1.0f / uu), G::Mul(ocW, 1.0f / uu), fW, rW, uW);
                if (sr.visibility > 0.15f) eyeBehind = true;
            }
        }
        if (eyeBehind) {
            qL = g_gun.scopeAim.update(qL, dt);
            g_gun.scopeActive = true;
        } else {
            g_gun.scopeAim.reset();
            g_gun.scopeActive = false;
        }
    } else {
        g_gun.scopeAim.reset();
        g_gun.scopeActive = false;
    }
    const G::Q qW = g_gun.weight.update(qL, dt, p.followHz, p.lagBoundDeg, (float)g_gunWeightPct / 100.0f);
    const G::V3 fwdW = G::Norm(G::QRot(qW, { 1, 0, 0 }));
    g_gun.braced = false;
    if (p.stock && haveHead) {
        // Wep_Root (Z = stockButtZ = 0) IS the stock butt on every long gun in Mirror's Edge.
        const MEVR_Vec3 buttW = GunCompToWorld(l2w, MV(rootPoint(hitW, { 0, 0, geom.stockButtZ })));
        g_gun.buttWorld = buttW; g_gun.buttFrame = g_frames; g_gun.buttHand = hand;
        const float side = hand == 0 ? -15.0f : 15.0f;
        const G::V3 shoulder = G::Add(G::Add(GV(head.position), G::Mul(GV(head.up), -20.0f * uu)), G::Mul(GV(head.right), side * uu));
        g_gun.braced = G::Len(G::Sub(GV(buttW), GV(head.position))) <= 16.0f * uu ||
                       G::Len(G::Sub(GV(buttW), shoulder)) <= 16.0f * uu;
    }
    const bool boltWorking = p.cycle == G::Cycle::Bolt && g_gun.cycle.gripped();
    g_gun.droop.update(dt, p.droopDeg, latched || g_gun.braced || boltWorking);
    g_gun.recoil.update(dt);
    if (g_gun.peakUntil > 0) {
        if (g_gun.recoil.riseDeg() > g_gun.peakRise) g_gun.peakRise = g_gun.recoil.riseDeg();
        if (g_gun.recoil.pushCm() > g_gun.peakPush) g_gun.peakPush = g_gun.recoil.pushCm();
        if (now >= g_gun.peakUntil) {
            g_gun.peakUntil = 0;
            Log("[gun] shot #%ld kick as drawn: muzzle rose %.1f deg (%.1f cm at the muzzle), pushed back %.1f cm",
                g_gun.shots, g_gun.peakRise, sinf(g_gun.peakRise * G::kDeg) * g_gun.muzzleDist / uu, g_gun.peakPush);
        }
    }
    G::V3 right, upG;
    sideAxes(fwdW, &right, &upG);
    const G::Q qDroop = G::QAxisAngle(right, g_gun.droop.deg() * G::kDeg);
    const G::Q qRise = G::QAxisAngle(right, -g_gun.recoil.riseDeg() * G::kDeg);
    const G::Q qYaw = G::QAxisAngle(upG, g_gun.recoil.yawDeg() * G::kDeg);
    const G::Q qRoll = G::QAxisAngle(fwdW, g_gun.recoil.rollDeg() * G::kDeg);
    const G::Q qF = G::QNorm(G::QMul(G::QMul(G::QMul(G::QMul(qYaw, qRise), qRoll), qDroop), qW));
    G::V3 fwdF = G::Norm(G::QRot(qF, { 1, 0, 0 }));
    const G::V3 push = G::Mul(fwdF, -g_gun.recoil.pushCm() * uu);
    // One rigid motion for the gun and the gun hand, pivoting at the hand, so the hand stays on
    // the grip however the gun lags, droops or kicks. When the primary hand released while the
    // support hand holds the fore-end, anchor the gun rigidly to the support hand instead.
    GunAff wF{};
    if (g_gun.primaryReleased && latched && g_gun.latchSupportRelValid) {
        wF = AffMul(AffInv(g_gun.latchSupportRel), sb[supportBone]);
        if (!AffFinite(wF)) { g_gun.skipWhy = "non-finite fore-end pose"; return; }
        G::V3 wax[3];
        for (int i = 0; i < 3; ++i) wax[i] = G::Norm(wF.r[i]);
        G::Q qWF;
        if (GunQuatFromAxes(wax[0], wax[1], wax[2], &qWF)) {
            fwdF = G::Norm(G::QRot(qWF, g_gun.barrelLocal));
        } else {
            fwdF = G::Norm(wF.r[2]);
        }
        AffToMat(wF, weapon);
        // Primary hand is free unless it is on (or easing off) the bolt handle.
        if (g_gun.boltBlend > 0.0f && g_gun.boltDrawHand == hand) {
            const GunAff target = boltHandTarget(wF, fwdF, hand, sb[primaryBone]);
            if (hand == 1) GunMoveBlock(sb, 48, 68, 49, sb[48], target);
            else GunMoveBlock(sb, 19, 39, -1, sb[19], target);
        }
    } else {
        const G::Q delta = G::QNorm(G::QMul(qF, G::QConj(qG)));
        wF = AffRotateAbout(w1, delta, pivot, push);
        const GunAff primaryF = AffRotateAbout(sb[primaryBone], delta, pivot, push);
        if (!AffFinite(wF) || !AffFinite(primaryF)) { g_gun.skipWhy = "non-finite pose"; return; }
        AffToMat(wF, weapon);
        if (hand == 1) GunMoveBlock(sb, 48, 68, 49, sb[48], primaryF);
        else GunMoveBlock(sb, 19, 39, -1, sb[19], primaryF);

        // Support hand: on the gun this frame (bones), and the arm IK target for the next frame.
        // Covers both fore-end/cup latching AND working the Barrett bolt handle with the support hand.
        const bool supportOnBolt = boltWorking && g_gun.boltHand == other;
        const bool handOnGun = latched || supportOnBolt;
        const float placeRate = handOnGun ? dt / 0.08f : -dt / 0.15f;
        g_gun.placeW = G::Clamp(g_gun.placeW + placeRate, 0.0f, 1.0f);
        if (handOnGun || g_gun.placeW > 0.0f) {
            GunAff target = supportTarget(wF, primaryF.t, fwdF, sb[supportBone]);
            if (supportOnBolt) {
                target = g_gun.boltRelValid ? AffMul(g_gun.boltRel, wF) : sb[supportBone];
                target.t = G::Sub(target.t, G::Mul(fwdF, g_gun.cycle.travel() * uu));   // placeW eases it
            } else {
                const float travel = g_gun.cycle.gripped() && p.cycle == G::Cycle::Pump ? g_gun.cycle.travel() : 0.0f;
                target.t = G::Sub(target.t, G::Mul(fwdF, travel * uu));
            }
            if (handOnGun) {
                g_gun.supportWorld = GunCompToWorld(l2w, MV(target.t));
                g_gun.supportHand = other;
                g_gun.supportValid = FiniteVec(g_gun.supportWorld);
                g_gun.supportFrame = g_frames;
            }
            const float w = G::Smooth01(g_gun.placeW);
            const GunAff cur = sb[supportBone];
            GunAff placed = cur;
            placed.t = G::Add(cur.t, G::Mul(G::Sub(target.t, cur.t), w));
            G::V3 ca[3], ta[3];
            for (int i = 0; i < 3; ++i) { ca[i] = G::Norm(cur.r[i]); ta[i] = G::Norm(target.r[i]); }
            G::Q qc, qt;
            if (GunQuatFromAxes(ca[0], ca[1], ca[2], &qc) && GunQuatFromAxes(ta[0], ta[1], ta[2], &qt)) {
                const G::Q qp = G::QSlerp(qc, qt, w);
                const float s = G::Len(cur.r[0]);
                for (int i = 0; i < 3; ++i) {
                    G::V3 e{}; if (i == 0) e.x = 1; else if (i == 1) e.y = 1; else e.z = 1;
                    placed.r[i] = G::Mul(G::QRot(qp, e), s);
                }
            } else {
                static bool told = false;
                if (!told) { told = true; Log("*** [gun] support hand basis is mirrored - placing its position only, not its rotation"); }
            }
            if (AffFinite(placed)) {
                if (hand == 1) GunMoveBlock(sb, 19, 39, -1, cur, placed);
                else GunMoveBlock(sb, 48, 68, 49, cur, placed);
            }
        } else {
            g_gun.latchSupportRelValid = false;
        }
    }
    // Save the drawn weapon pose for next frame's fore-end / bolt hit-testing.
    g_gun.drawnWeapon = wF;
    g_gun.drawnFwd = fwdF;
    g_gun.drawnValid = true;

    // Publish the shot direction first so the optical scope uses the EXACT same barrel axis.
    const MEVR_Vec3 bw = GunCompDirToWorld(l2w, MV(fwdF));
    const float bl = VecLength(bw);
    MEVR_Vec3 barrelDir{ 1, 0, 0 };
    if (std::isfinite(bl) && bl > 1e-4f) {
        barrelDir = { bw.x / bl, bw.y / bl, bw.z / bl };
        g_gun.barrelWorld = barrelDir;
        g_gun.barrelWorldValid = true;
        g_gun.barrelFrame = g_frames;
    }

    // Publish scope geometry in world space for the Barrett M95 native-res optical scope.
    if (geom.hasScope && g_gun.barrelWorldValid) {
        GunScopeWorld sw{};
        sw.active    = true;
        sw.ocular    = GunCompToWorld(l2w, MV(rootPoint(wF, geom.scopeOcular)));
        sw.objective = GunCompToWorld(l2w, MV(rootPoint(wF, geom.scopeObjective)));
        sw.muzzle    = GunCompToWorld(l2w, MV(rootPoint(wF, { 0.0f, -1.97f, 113.65f })));
        const G::V3 fW  = GV(barrelDir);
        const G::V3 upH = G::Norm(G::Mul(GV(GunCompDirToWorld(l2w, MV(wF.r[1]))), -1.0f));
        const G::V3 rW  = G::Norm(G::Cross(upH, fW));
        const G::V3 uW  = G::Norm(G::Cross(fW, rW));
        sw.fwd       = MV(fW);
        sw.right     = MV(rW);
        sw.up        = MV(uW);
        sw.radiusUU  = geom.scopeRadiusCm * uu;
        sw.frame     = g_frames;
        GunPublishScope(sw);

        // Magnification is fixed (ScopeZoom, default 4x). The twist ring was removed on
        // 2026-12-01: it did not work reliably in the headset and the player did not want it.
    } else {
        GunPublishScope(GunScopeWorld{});
        g_gun.zoomRing.release();
        g_gun.zoomRingHand = -1;
    }

    // Write the hand blocks back (19..68); RightWeapon(49) is written again by the caller.
    for (int b = 19; b <= 68; ++b) if (b != 49) AffToMat(sb[b], &raw[b]);
    raw[49] = *weapon;
    if (!WriteRigBytes(bones + 19 * sizeof(UE3Matrix44), &raw[19], sizeof(UE3Matrix44) * 50)) {
        g_gun.skipWhy = "hand write failed";
        return;
    }
    g_gun.skipWhy = "applied";
    if (++g_gun.presentCount == 1 || (g_gun.presentCount % 900) == 0)
        Log("[gun] %s presented #%ld: lag %.1f deg, droop %.1f, recoil rise %.1f push %.1f cm, support %s (%s grip)%s,"
            " chamber %s, trigger %s", p.name, g_gun.presentCount, G::QAngleDeg(qW, qL), g_gun.droop.deg(),
            g_gun.recoil.riseDeg(), g_gun.recoil.pushCm(), latched ? "latched" : "free",
            geom.hasForeEnd ? "mesh" : "cup",
            g_gun.braced ? ", braced" : "", g_gun.cycle.chambered() ? "loaded" : "EMPTY",
            InterlockedCompareExchange(&g_gunTriggerBlock, 0, 0) ? "BLOCKED" : "live");
}

static bool GunSupportLeavesFingersToGame(int h)
{
    return g_gunTracking && g_gun.weapon && g_gun.latch.latched() &&
           g_gun.supportValid && g_gun.supportHand == h &&
           G::GeometryFor(g_gun.className).hasAuthoredHand;
}

// How far the right hand's fingers are in the game's bolt grip (kBakedBoltGrip): follows the
// drawn hand onto and off the knob.
static float GunBoltGripWeight(int h)
{
    if (!g_gunTracking || !g_gun.weapon || h != 1 || g_gun.boltDrawHand != 1 || g_gun.boltBlend <= 0.0f)
        return 0.0f;
    if (!G::GeometryFor(g_gun.className).hasAuthoredBoltHand) return 0.0f;
    return G::Smooth01(g_gun.boltBlend);
}

// Suppress the game's automatic pump/bolt animation on ALL child bones of the weapon's 1P mesh
// (SK_M95 / SK_Remington870 / SK_Neostead) and instead drive Wep_Slide (bone 5) directly from
// the player's manual pump/bolt stroke.
static void GunApplyWeaponMeshPose(uintptr_t mesh)
{
    if (!g_gunTracking || !g_gunCycleRequired || !mesh || mesh != g_gunWeaponMesh1p ||
        !g_gun.weapon || g_offMeshSpaceBases < 0) return;
    const G::GunProfile& p = GunProfileNow();
    if (p.cycle == G::Cycle::None) return;
    UE3Array32 bases{};
    if (!ReadUE3Array(mesh, g_offMeshSpaceBases, 64, &bases) || bases.count <= 5) return;
    const int n = bases.count > 16 ? 16 : (int)bases.count;
    UE3Matrix44 mats[16]{};
    if (!SafeRead(bases.data, mats, sizeof(UE3Matrix44) * n)) return;
    const GunAff a0 = AffFromMat(mats[0]);
    if (!AffFinite(a0)) return;
    if (!g_gun.weaponRestValid && g_gun.cycle.chambered() && !g_gun.cycle.gripped()) {
        const GunAff inv0 = AffInv(a0);
        bool allOk = true;
        for (int b = 1; b < n; ++b) {
            const GunAff ab = AffFromMat(mats[b]);
            const GunAff rel = AffMul(ab, inv0);
            if (!AffFinite(rel)) { allOk = false; break; }
            g_gun.weaponRestRel[b] = rel;
        }
        if (allOk) {
            g_gun.weaponRestCount = n;
            g_gun.weaponRestValid = true;
        }
    }
    if (!g_gun.weaponRestValid) return;
    const float uu = g_worldScale > 1.0f ? g_worldScale / 100.0f : 1.0f;
    // A bolt stays where the hand left it; a pump springs home when let go.
    const float travel = (p.cycle == G::Cycle::Bolt || g_gun.cycle.gripped()) ? g_gun.cycle.travel() : 0.0f;
    const int lim = n < g_gun.weaponRestCount ? n : g_gun.weaponRestCount;
    // Diagnostics: for 2 s after a shot, how far the GAME moved each bone from rest before the
    // lock below overwrites it.
    if (g_gunDiagShotMs > 0.0) {
        const double since = NowMs() - g_gunDiagShotMs;
        if (since <= 2000.0) {
            ++g_gunDiagCalls;
            g_gunDiagBoneCount = bases.count;
            for (int b = 1; b < lim && b < 64; ++b) {
                const GunAff rest = AffMul(g_gun.weaponRestRel[b], a0);
                const GunAff cur = AffFromMat(mats[b]);
                const float dCm = G::Len(G::Sub(cur.t, rest.t)) / uu;
                const float c = G::Clamp(G::Dot(G::Norm(cur.r[0]), G::Norm(rest.r[0])), -1.0f, 1.0f);
                const float dDeg = acosf(c) / G::kDeg;
                if (dCm > g_gunDiagMaxCm[b]) g_gunDiagMaxCm[b] = dCm;
                if (dDeg > g_gunDiagMaxDeg[b]) g_gunDiagMaxDeg[b] = dDeg;
            }
        } else {
            char line[512]{};
            int k = 0;
            for (int b = 1; b < lim && b < 64 && k < 470; ++b)
                k += _snprintf(line + k, sizeof(line) - k, " b%d %.1fcm/%.0fdeg", b, g_gunDiagMaxCm[b], g_gunDiagMaxDeg[b]);
            Log("[gundiag] after shot on %s: mesh has %d bones, %d locked, %d pose-lock calls in 2 s;"
                " game moved:%s", g_gun.className, g_gunDiagBoneCount, lim - 1, g_gunDiagCalls, line);
            g_gunDiagShotMs = 0.0;
        }
    }
    for (int b = 1; b < lim; ++b) {
        GunAff bone = AffMul(g_gun.weaponRestRel[b], a0);
        if (b == 5 && travel > 0.0f) {
            const G::V3 barrelFwd = G::Norm(a0.r[2]);   // Wep_Root +Z is barrel forward on all weapons
            // Straight pull, no handle lift: the game's own M95 bolt cycle (standfire) never turns
            // Wep_Slide, and turning it swung the whole bolt carrier (removed 2026-12-01).
            bone.t = G::Sub(bone.t, G::Mul(barrelFwd, travel * uu));
        }
        AffToMat(bone, &mats[b]);
    }
    WriteRigBytes(bases.data + sizeof(UE3Matrix44), &mats[1], sizeof(UE3Matrix44) * (lim - 1));
    if (!g_gun.weaponPoseLogged) {
        g_gun.weaponPoseLogged = true;
        Log("[gun] manual %s pose lock active on %s (%d bones locked, Wep_Slide driven by hand)",
            p.cycle == G::Cycle::Bolt ? "bolt" : "pump", g_gun.className, lim - 1);
    }
}
