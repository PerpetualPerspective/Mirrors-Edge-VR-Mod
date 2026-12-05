// Physical punches and thrown-weapon hits (2026-12-01). Rules: body_hits.h (unit-tested by
// tools/test-body-hits.ps1). Included by combat_interaction.inl after combat_spatial.inl.
//
// What the game's own punch does (TdMove_Melee.TestHit -> TdMove_MeleeBase.DeliverDamage), and so
// what this does when a fist or a thrown gun reaches an enemy:
//
//     TargetPawn.TakeDamage(MeleeDamage, PlayerController, HitLocation, Momentum,
//                           TdDmgType_MeleeLeft/Right, HitInfo{PhysMaterial of 'Neck', 'Neck', Mesh3p})
//
// TdBotPawn.TakeDamage takes it from there: damage, the melee impact sound and effect, the hit
// reaction and the AI's NotifyDamage, or death. The game's test is "facing within 0.8 and under
// 170 UU"; here it is the fist actually touching the enemy's skeleton. The game's momentum is
// 150 UU along the player's facing; here it is 150 UU along the fist's (or the gun's) motion.
//
// Threads: hand velocities are sampled on the input thread (OpenXR) and published; everything
// that reads or calls the game runs on the game thread from CombatGameplayTick.
#include "body_hits.h"

// ---------------------------------------------------------------- metadata (background thread)
static int g_bhMesh3pOff = -1, g_bhMeleeDamageOff = -1;   // g_bhHealthOff: d3d9.cpp
static int g_bhSpaceBasesOff = -1, g_bhLocalToWorldOff = -1;
static int g_bhPhysAssetOff = -1, g_bhBodySetupOff = -1, g_bhBodyBoneOff = -1, g_bhBodyMatOff = -1, g_bhMatOverrideOff = -1;
static uintptr_t g_bhDmgLeft = 0, g_bhDmgRight = 0, g_bhDmgMelee = 0, g_bhDmgThrow = 0;
static uintptr_t g_bhDmgCrouch = 0;      // TdDmgType_MeleeCrouch: the game's crouched punch
static uintptr_t g_bhPrepareFn = 0;       // TdBotPawn.PrepareForMeleeAttack(Class<DamageType>)
static uintptr_t g_disarmFnTakeWeapon = 0, g_disarmFnOnDisarmed = 0;
static uintptr_t g_tutEventFn = 0;   // TdTutorialPawn.OnTutorialEvent(int): what the Y press reports first
static int g_disarmMovePawnOff = -1, g_disarmMoveWepOff = -1;
static uint32_t g_disarmBotMeleeName = 0;     // 'botMelee': the identifier of the melee-attack immunity
static bool g_disarmBotMeleeNameOk = false;
static int g_bhPawnCtlOff = -1, g_bhCustomTimeDilOff = -1;
static uint32_t g_bhNeckName = 0;
static bool g_bhNeckFound = false;
struct BhTakeDamageFn { uintptr_t outer = 0, fn = 0; };
static BhTakeDamageFn g_bhTakeDamage[24];
static int g_bhTakeDamageCount = 0;
static volatile LONG g_bhMetadataState = 0;   // 0 not run, 2 published

static bool BhFindNameIndex(const char* want, uint32_t* out)
{
    uint32_t data = 0, count = 0;
    const size_t len = strlen(want);
    if (!g_gnamesAddr || len == 0 || len > 30 || !SafeU32(g_gnamesAddr, &data) || !SafeU32(g_gnamesAddr + 4, &count))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t entry = 0;
        if (!SafeU32(data + i * 4, &entry) || entry < 0x10000) continue;
        if (!g_nameWide) {
            char buf[32]{};
            if (!SafeRead(entry + g_nameTextOff, buf, len + 1)) continue;
            if (!_strnicmp(buf, want, len) && buf[len] == 0) { *out = i; return true; }
        } else {
            uint16_t buf[32]{};
            if (!SafeRead(entry + g_nameTextOff, buf, (len + 1) * 2)) continue;
            bool same = buf[len] == 0;
            for (size_t k = 0; same && k < len; ++k)
                same = towlower(buf[k]) == towlower((wchar_t)(unsigned char)want[k]);
            if (same) { *out = i; return true; }
        }
    }
    return false;
}

// Called from CombatMetadataThread. Reflection reads only; no game calls.
static void BodyHitMetadata()
{
    const double started = NowMs();
    DetachedPropRequest fields[] = {
        {"Pawn", "Health", "IntProperty", &g_bhHealthOff},
        {"TdPawn", "Mesh3p", "ComponentProperty", &g_bhMesh3pOff},
        {"TdMove_MeleeBase", "MeleeDamage", "FloatProperty", &g_bhMeleeDamageOff},
        {"SkeletalMeshComponent", "SpaceBases", "ArrayProperty", &g_bhSpaceBasesOff},
        {"PrimitiveComponent", "LocalToWorld", "StructProperty", &g_bhLocalToWorldOff},
        // GetPhysicalMaterialFromBone, done by reading: PhysMaterialOverride, else the PhysicsAsset
        // body for the bone and its PhysMaterial. The melee impact sound is chosen from it.
        {"PrimitiveComponent", "PhysMaterialOverride", "ObjectProperty", &g_bhMatOverrideOff},
        {"SkeletalMeshComponent", "PhysicsAsset", "ObjectProperty", &g_bhPhysAssetOff},
        {"PhysicsAsset", "BodySetup", "ArrayProperty", &g_bhBodySetupOff},
        {"RB_BodySetup", "BoneName", "NameProperty", &g_bhBodyBoneOff},
        {"RB_BodySetup", "PhysMaterial", "ObjectProperty", &g_bhBodyMatOff},
        {"TdMOVE_Disarm", "DisarmedPawn", "ObjectProperty", &g_disarmMovePawnOff},
        {"TdMOVE_Disarm", "DisarmedWeapon", "ObjectProperty", &g_disarmMoveWepOff},
        {"Pawn", "Controller", "ObjectProperty", &g_bhPawnCtlOff},
        {"Actor", "CustomTimeDilation", "FloatProperty", &g_bhCustomTimeDilOff},
    };
    LookupDetachedPropsBatch(fields, (int)(sizeof(fields) / sizeof(fields[0])));
    g_disarmFnTakeWeapon = PkFindFunction("TakeDisarmedPawnsWeapon", "TdMOVE_Disarm");
    g_disarmFnOnDisarmed = PkFindFunction("OnDisarmed", "TdBotPawn");
    g_tutEventFn = PkFindFunction("OnTutorialEvent", "TdTutorialPawn");
    g_bhPrepareFn = PkFindFunction("PrepareForMeleeAttack", "TdBotPawn");
    g_disarmBotMeleeNameOk = BhFindNameIndex("botMelee", &g_disarmBotMeleeName);
    Log("[disarm] metadata: DisarmedPawn=%d DisarmedWep=%d DisarmState=%d PawnCtl=%d CustomTimeDil=%d bAIGodMode=%d"
        " bReactionTime=%d | TakeWeapon=%p OnDisarmed=%p SetCurrentWeapon=%p AttachWeaponToHand=%p"
        " RemoveAllInvulnerableTo=%p 'botMelee' %s",
        g_disarmMovePawnOff, g_disarmMoveWepOff, g_combatFields[CDisarmState].offset, g_bhPawnCtlOff,
        g_bhCustomTimeDilOff, g_combatFields[CGodMode].offset, g_combatFields[CReactionTime].offset,
        (void*)g_disarmFnTakeWeapon, (void*)g_disarmFnOnDisarmed, (void*)g_combatFunctions[CSetCurrentWeapon].fn,
        (void*)g_combatFunctions[CAttachToHand].fn, (void*)g_combatFunctions[CRemoveInvuln].fn,
        g_disarmBotMeleeNameOk ? "found" : "MISSING");
    g_bhDmgLeft = FindClassByName("TdDmgType_MeleeLeft");
    g_bhDmgRight = FindClassByName("TdDmgType_MeleeRight");
    g_bhDmgMelee = FindClassByName("TdDmgType_Melee");
    g_bhDmgCrouch = FindClassByName("TdDmgType_MeleeCrouch");
    // Thrown weapons use the jump-kick damage type (longer stagger/stun) when present, falling
    // back to barge/slide/melee.
    g_bhDmgThrow = FindClassByName("TdDmgType_MeleeAir");
    if (!g_bhDmgThrow) g_bhDmgThrow = FindClassByName("TdDmgType_MeleeSlide");
    if (!g_bhDmgThrow) g_bhDmgThrow = FindClassByName("TdDmgType_Barge");
    if (!g_bhDmgThrow) g_bhDmgThrow = g_bhDmgMelee;
    g_bhNeckFound = BhFindNameIndex("Neck", &g_bhNeckName);
    // Every TakeDamage function, in one walk by name index.
    uint32_t takeDamageName = 0;
    const bool haveTD = BhFindNameIndex("TakeDamage", &takeDamageName);
    uint32_t data = 0, count = 0;
    if (haveTD && g_gobjAddr && g_offName >= 0 && g_offOuter >= 0 &&
        SafeU32(g_gobjAddr, &data) && SafeU32(g_gobjAddr + 4, &count)) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t obj = 0, name = 0, cls = 0, outer = 0;
            if (!SafeU32(data + i * 4, &obj) || obj < 0x10000 || !SafeU32(obj + g_offName, &name)) continue;
            if (name != takeDamageName) continue;
            if (!SafeU32(obj + kUObjectClassOff, &cls) || !ObjNameIs(cls, "Function") ||
                !SafeU32(obj + g_offOuter, &outer) || outer < 0x10000) continue;
            if (g_bhTakeDamageCount < (int)(sizeof(g_bhTakeDamage) / sizeof(g_bhTakeDamage[0])))
                g_bhTakeDamage[g_bhTakeDamageCount++] = { outer, obj };
        }
    }
    Log("[hit] metadata: Health=%d Mesh3p=%d MeleeDamage=%d SpaceBases=%d LocalToWorld=%d |"
        " damage types L=%p R=%p melee=%p | TakeDamage x%d | PrepareForMelee=%p | Neck name %s #%u |"
        " phys material: override %d, PhysicsAsset %d, BodySetup %d, BoneName %d, PhysMaterial %d (%.0f ms)",
        g_bhHealthOff, g_bhMesh3pOff, g_bhMeleeDamageOff, g_bhSpaceBasesOff, g_bhLocalToWorldOff,
        (void*)g_bhDmgLeft, (void*)g_bhDmgRight, (void*)g_bhDmgMelee, g_bhTakeDamageCount, (void*)g_bhPrepareFn,
        g_bhNeckFound ? "found" : "MISSING", g_bhNeckName, g_bhMatOverrideOff, g_bhPhysAssetOff, g_bhBodySetupOff,
        g_bhBodyBoneOff, g_bhBodyMatOff, NowMs() - started);
    InterlockedExchange(&g_bhMetadataState, 2);
}

static bool BhMetadataReady()
{
    return InterlockedCompareExchange(&g_bhMetadataState, 0, 0) == 2 &&
        g_bhHealthOff >= 0 && g_bhMesh3pOff >= 0 && g_bhSpaceBasesOff >= 0 && g_bhLocalToWorldOff >= 0 &&
        g_bhDmgLeft && g_bhDmgRight && g_bhDmgMelee && g_bhNeckFound && g_bhTakeDamageCount > 0 &&
        g_dropWorldOff >= 0 && g_dropPawnListOff >= 0 && g_dropNextPawnOff >= 0 && g_offActorLocation >= 0;
}

// ---------------------------------------------------------------- hand velocity (input thread)
struct BhHandVelocity { MEVR_Vec3 world{}; float speed = 0.0f; double at = 0.0; bool valid = false; };
constexpr int kBhVelHistory = 48;   // ~0.5 s at the input rate; the speed window is 150 ms
struct BhVelHistory { BhHandVelocity s[kBhVelHistory]; int next = 0; };
static SRWLOCK g_bhVelLock = SRWLOCK_INIT;
static BhVelHistory g_bhVel[2];
static volatile LONG g_bhHapticRequest[2] = { 0, 0 };   // 1 light touch, 2 hit

// Room-space controller velocity (OpenXR base space), turned into world axes. Prefer the direct
// room-to-world yaw (`g_directWorldYaw`) so head rotation and stale `g_motionPoseHead` never skew
// the punch direction. Locomotion is not in it: only the real arm and body.
static void BodyHitSampleHands(XrTime when)
{
    BhHandVelocity out[2]{};
    const double now = NowMs();
    const bool useDirectYaw = g_directViewMatrix && g_directViewReady && g_directWorldYawValid;
    const float directYaw = g_directWorldYaw;
    if (when > 0 && g_xrSpace != XR_NULL_HANDLE && (useDirectYaw || (g_motionPoseHeadValid && g_viewSpace != XR_NULL_HANDLE))) {
        XrQuaternionf inverse{ 0.0f, 0.0f, 0.0f, 1.0f };
        bool headOk = useDirectYaw;
        if (!useDirectYaw) {
            XrSpaceLocation head{ XR_TYPE_SPACE_LOCATION };
            if (XR_SUCCEEDED(xrLocateSpace(g_viewSpace, g_xrSpace, when, &head)) &&
                (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                const auto q = head.pose.orientation;
                inverse = { -q.x, -q.y, -q.z, q.w };
                headOk = true;
            }
        }
        if (headOk) {
            for (int h = 0; h < 2; ++h) {
                const XrSpace space = h == 0 ? g_sLGripPose : g_sRGripPose;
                if (space == XR_NULL_HANDLE) continue;
                XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
                XrSpaceVelocity velocity{ XR_TYPE_SPACE_VELOCITY };
                location.next = &velocity;
                if (XR_FAILED(xrLocateSpace(space, g_xrSpace, when, &location)) ||
                    !(location.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) ||
                    !(velocity.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT)) continue;
                const MEVR_Vec3 room{ velocity.linearVelocity.x, velocity.linearVelocity.y, velocity.linearVelocity.z };
                const float speed = sqrtf(room.x * room.x + room.y * room.y + room.z * room.z);
                if (!std::isfinite(speed) || speed > 20.0f) continue;
                if (useDirectYaw) {
                    const float roomArr[3] = { room.x, room.y, room.z };
                    float worldArr[3]{};
                    mevr::XrRoomOffsetToUE(roomArr, g_worldScale, directYaw, worldArr);
                    out[h].world = { worldArr[0], worldArr[1], worldArr[2] };
                } else {
                    auto v = XrViewToUECamera(RotateByQuaternion(inverse, room));
                    out[h].world = CameraVectorToWorld(g_motionPoseHead, { v.x * g_worldScale, v.y * g_worldScale, v.z * g_worldScale });
                }
                out[h].speed = speed;
                out[h].at = now;
                out[h].valid = FiniteVec(out[h].world);
            }
        }
    }
    AcquireSRWLockExclusive(&g_bhVelLock);
    for (int h = 0; h < 2; ++h) if (out[h].valid) {
        g_bhVel[h].s[g_bhVel[h].next] = out[h];
        g_bhVel[h].next = (g_bhVel[h].next + 1) % kBhVelHistory;
    }
    ReleaseSRWLockExclusive(&g_bhVelLock);
    for (int h = 0; h < 2; ++h) {
        g_disarmHandSpeed[h] = out[h].valid ? out[h].speed : 0.0f;
        const LONG r = InterlockedExchange(&g_bhHapticRequest[h], 0);
        if (r == 2) HapticSend(h, 1.0f, 0.07f);
        else if (r == 1) HapticSend(h, 0.25f, 0.03f);
        if (InterlockedExchange(&g_disarmHapticRequest[h], 0) != 0)
            HapticSend(h, 0.45f, 0.035f);
    }
}

// ---------------------------------------------------------------- per-class TakeDamage
// GunFunctionParamOffset stops at +64, and TakeDamage's DamageCauser sits at +64 exactly.
static int BhParamOffset(uintptr_t fn, const char* name)
{
    if (!fn || g_offNext < 0 || g_offOuter < 0 || g_offPropOff < 0) return -1;
    for (int head : { 0x4C, 0x70 }) {
        uint32_t cur = 0;
        if (!SafeU32(fn + head, &cur)) continue;
        for (int i = 0; cur >= 0x10000 && i < 64; ++i) {
            uint32_t owner = 0, off = 0, next = 0;
            if (!SafeU32(cur + g_offOuter, &owner) || owner != fn) break;
            if (ObjNameIs(cur, name) && SafeU32(cur + g_offPropOff, &off) && off < 512) return (int)off;
            if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
            cur = next;
        }
    }
    return -1;
}
struct BhClassInfo {
    uintptr_t cls = 0, fn = 0;
    bool enemy = false, ok = false, boss = false;
    int infoOff = -1, infoSize = 0;
    char name[64]{};
};
// Find TakeDamage directly on a class (including classes streamed in after startup metadata).
static uintptr_t BhFindTakeDamageOnClass(uintptr_t cls)
{
    for (int k = 0; k < g_bhTakeDamageCount; ++k)
        if (g_bhTakeDamage[k].outer == cls) return g_bhTakeDamage[k].fn;
    if (g_offNext < 0 || g_offOuter < 0) return 0;
    for (int head : { 0x4C, 0x70 }) {
        uint32_t cur = 0;
        if (!SafeU32(cls + head, &cur)) continue;
        for (int i = 0; cur >= 0x10000 && i < 256; ++i) {
            uint32_t owner = 0, next = 0, fnCls = 0;
            if (!SafeU32(cur + g_offOuter, &owner) || owner != cls) break;
            if (ObjNameIs(cur, "TakeDamage") && SafeU32(cur + kUObjectClassOff, &fnCls) &&
                ObjNameIs(fnCls, "Function")) return cur;
            if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
            cur = next;
        }
    }
    return 0;
}
// Keyed by class object. Enemy classes are reloaded at a new address on every level and checkpoint
// load, so entries go stale; a full table used to return nothing for every new class, which silently
// switched off punches, thrown hits and VR takedowns from then on (32 entries ~ a few levels).
static BhClassInfo g_bhClasses[32];
static int g_bhClassCount = 0, g_bhClassEvict = 0;

static const BhClassInfo* BhClassFor(uintptr_t pawn)
{
    uint32_t cls = 0;
    if (!SafeU32(pawn + kUObjectClassOff, &cls) || cls < 0x10000) return nullptr;
    const int cap = (int)(sizeof(g_bhClasses) / sizeof(g_bhClasses[0]));
    int slot = -1;
    for (int i = 0; i < g_bhClassCount; ++i) {
        if (g_bhClasses[i].cls != cls) continue;
        if (ObjNameIs(cls, g_bhClasses[i].name)) return &g_bhClasses[i];
        slot = i;   // a freed class's address reused by another class: rebuild this entry
        break;
    }
    if (slot < 0 && g_bhClassCount < cap) slot = g_bhClassCount++;
    if (slot < 0) {
        // Full: prefer an entry whose class object is gone (no longer carries its name), else the oldest.
        for (int i = 0; i < cap && slot < 0; ++i)
            if (!ObjNameIs(g_bhClasses[i].cls, g_bhClasses[i].name)) slot = i;
        if (slot < 0) { slot = g_bhClassEvict; g_bhClassEvict = (g_bhClassEvict + 1) % cap; }
    }
    BhClassInfo& c = g_bhClasses[slot];
    c = BhClassInfo{};
    c.cls = cls;
    ReadObjName(cls, c.name, sizeof(c.name));
    c.boss = strstr(c.name, "Celeste") != nullptr || strstr(c.name, "Boss") != nullptr;
    // Walk the class chain: an enemy is a TdBotPawn; the function is the most-derived TakeDamage.
    uint32_t walk = cls;
    for (int depth = 0; walk >= 0x10000 && depth < 16; ++depth) {
        if (ObjNameIs(walk, "TdBotPawn")) c.enemy = true;
        if (!c.fn) c.fn = BhFindTakeDamageOnClass(walk);
        uint32_t super = 0;
        if (!SafeU32(walk + 0x3C, &super) || super < 0x10000) break;   // SuperField
        walk = super;
    }
    if (c.enemy && c.fn) {
        // TakeDamage(int Damage, Controller, Vector HitLocation, Vector Momentum,
        //            class<DamageType>, optional TraceHitInfo HitInfo, optional Actor DamageCauser)
        uint32_t flags = 0;
        const int dmg = BhParamOffset(c.fn, "Damage");
        const int inst = BhParamOffset(c.fn, "InstigatedBy");
        const int loc = BhParamOffset(c.fn, "HitLocation");
        int mom = BhParamOffset(c.fn, "damageMomentum");
        if (mom < 0) mom = BhParamOffset(c.fn, "Momentum");
        const int type = BhParamOffset(c.fn, "DamageType");
        const int info = BhParamOffset(c.fn, "HitInfo");
        const int causer = BhParamOffset(c.fn, "DamageCauser");
        const bool script = SafeU32(c.fn + 0x90, &flags) && !(flags & 0x400);
        c.infoOff = info; c.infoSize = causer - info;
        c.ok = script && dmg == 0 && inst == 4 && loc == 8 && mom == 20 && type == 32 && info == 36 &&
               (c.infoSize == 28 || c.infoSize == 24);
        Log("[hit] %s: TakeDamage %p %s (Damage +%d InstigatedBy +%d HitLocation +%d Momentum +%d"
            " DamageType +%d HitInfo +%d (%d bytes) flags %08X)", c.name, (void*)c.fn,
            c.ok ? "usable" : "REJECTED - unexpected layout", dmg, inst, loc, mom, type, info, c.infoSize, flags);
    }
    return &c;
}

// ---------------------------------------------------------------- enemies near a point
struct BhEnemy {
    uintptr_t pawn = 0, mesh = 0;
    const BhClassInfo* info = nullptr;
    int health = 0;
    int boneCount = 0;
    mevr::HitVec bones[160];
};
static BhEnemy g_bhEnemies[6];
static int g_bhEnemyCount = 0;
static uintptr_t g_bhLastHitPawn = 0;
static long      g_bhLastHitFrame = 0;
static uint32_t  g_bhHitSeq = 0;          // counts delivered fist hits (the disarm's beat 2 reads it)
static int       g_bhLastHitHand = -1;
// The enemy in a VR takedown (disarm_takedown.inl): blows on him are counted for the takedown's
// beats but deal no damage, since his own animation finishes him and a punch could kill him halfway.
static uintptr_t g_takedownPawn = 0;
#include "combat_trace.inl"

static bool BhReadBones(BhEnemy& e, const MEVR_Vec3& location)
{
    uint32_t mesh = 0;
    UE3Array32 bases{};
    float l2w[16]{};
    if (!SafeU32(e.pawn + g_bhMesh3pOff, &mesh) || mesh < 0x10000 ||
        !ReadUE3Array(mesh, g_bhSpaceBasesOff, 512, &bases) ||
        !SafeRead(mesh + g_bhLocalToWorldOff, l2w, sizeof(l2w))) return false;
    static float mats[160 * 16];
    const int n = bases.count < 160 ? bases.count : 160;
    if (!SafeRead(bases.data, mats, (size_t)n * 64)) return false;
    const float reach = 3.0f * g_worldScale;   // nothing of a body is 3 m from its origin
    e.mesh = mesh; e.boneCount = 0;
    // Standard Mirror's Edge 3P humanoid rig (88 bones: Hips..Head 1..6, L arm 25..27, L hand+fingers
    // 28..48, R arm 51..53, R hand+fingers 54..75, legs 78..87). Excluding the 38 outstretched finger
    // bones and weapon sockets stops an enemy's rifle-holding hands from intercepting punches aimed
    // at their head/chest or blocking re-arming in boxing range.
    const bool standardHumanoid = (n >= 86 && n <= 110);
    auto keepBone = [&](int idx) -> bool {
        if (!standardHumanoid) return true;
        return (idx >= 1 && idx <= 6) ||      // Hips, Spine, Spine1, Spine2, Neck, Head
               (idx >= 25 && idx <= 27) ||    // LeftShoulder, LeftArm, LeftForeArm
               (idx >= 51 && idx <= 53) ||    // RightShoulder, RightArm, RightForeArm
               (idx >= 78 && idx <= 80) ||    // LeftUpLeg, LeftLeg, LeftFoot
               (idx >= 83 && idx <= 85);      // RightUpLeg, RightLeg, RightFoot
    };
    for (int i = 1; i < n; ++i) {             // bone 0 is the root on the floor
        if (!keepBone(i)) continue;
        const float* m = mats + i * 16;
        const float x = m[12], y = m[13], z = m[14];
        const mevr::HitVec w = { x * l2w[0] + y * l2w[4] + z * l2w[8] + l2w[12],
                                 x * l2w[1] + y * l2w[5] + z * l2w[9] + l2w[13],
                                 x * l2w[2] + y * l2w[6] + z * l2w[10] + l2w[14] };
        if (!std::isfinite(w.x) || !std::isfinite(w.y) || !std::isfinite(w.z)) continue;
        const float dx = w.x - location.x, dy = w.y - location.y, dz = w.z - location.z;
        if (dx * dx + dy * dy + dz * dz > reach * reach) continue;
        e.bones[e.boneCount++] = w;
    }
    return e.boneCount >= 10;
}

// Living enemies whose origin is within `radius` UU of any of the query points.
static void BhGatherEnemies(uintptr_t player, const MEVR_Vec3* points, int pointCount, float radius)
{
    g_bhEnemyCount = 0;
    uint32_t world = 0, cur = 0;
    if (!SafeU32(player + g_dropWorldOff, &world) || !world || !SafeU32(world + g_dropPawnListOff, &cur)) return;
    for (int guard = 0; cur >= 0x10000 && guard < 128 && g_bhEnemyCount < 6; ++guard) {
        const uintptr_t pawn = cur;
        if (!SafeU32(pawn + g_dropNextPawnOff, &cur)) cur = 0;
        if (pawn == player) continue;
        MEVR_Vec3 at{};
        if (!SafeRead(pawn + g_offActorLocation, &at, sizeof(at)) || !FiniteVec(at)) continue;
        bool close = false;
        for (int i = 0; i < pointCount && !close; ++i) {
            const float dx = at.x - points[i].x, dy = at.y - points[i].y, dz = at.z - points[i].z;
            close = dx * dx + dy * dy + dz * dz <= radius * radius;
        }
        if (!close) continue;
        int health = 0;
        if (!SafeRead(pawn + g_bhHealthOff, &health, 4) || health <= 0) continue;
        const BhClassInfo* info = BhClassFor(pawn);
        if (!info || !info->enemy || !info->ok) continue;
        BhEnemy& e = g_bhEnemies[g_bhEnemyCount];
        e.pawn = pawn; e.info = info; e.health = health;
        if (BhReadBones(e, at)) ++g_bhEnemyCount;
    }
}

// ---------------------------------------------------------------- the hit itself
// USkeletalMeshComponent::GetPhysicalMaterialFromBone, by reading: the component's
// PhysMaterialOverride if set, else the PhysMaterial of the PhysicsAsset body for the bone.
// (The function is native and cannot be called here.) Cached per mesh.
static uintptr_t BhPhysMaterial(uintptr_t mesh)
{
    static uintptr_t cachedMesh = 0, cachedMat = 0;
    if (!mesh) return 0;
    if (mesh == cachedMesh) return cachedMat;
    uint32_t mat = 0, asset = 0;
    const char* how = "nothing found";
    if (g_bhMatOverrideOff >= 0 && SafeU32(mesh + g_bhMatOverrideOff, &mat) && mat >= 0x10000) how = "override";
    else {
        mat = 0;
        UE3Array32 bodies{};
        if (g_bhPhysAssetOff >= 0 && g_bhBodySetupOff >= 0 && g_bhBodyBoneOff >= 0 && g_bhBodyMatOff >= 0 &&
            SafeU32(mesh + g_bhPhysAssetOff, &asset) && asset >= 0x10000 &&
            ReadUE3Array(asset, g_bhBodySetupOff, 256, &bodies)) {
            uint32_t fallback = 0;
            for (int i = 0; i < bodies.count && !mat; ++i) {
                uint32_t body = 0, name = 0, m = 0;
                if (!SafeU32(bodies.data + i * 4, &body) || body < 0x10000) continue;
                if (!SafeU32(body + g_bhBodyMatOff, &m) || m < 0x10000) continue;
                if (SafeU32(body + g_bhBodyBoneOff, &name) && name == g_bhNeckName) { mat = m; how = "Neck body"; }
                else if (!fallback) fallback = m;
            }
            if (!mat && fallback) { mat = fallback; how = "first body (no Neck body)"; }
        }
    }
    char matName[64] = "-";
    if (mat) ReadObjName(mat, matName, sizeof(matName));
    static int logged = 0;
    if (logged++ < 8)
        Log("[hit] mesh %p physical material %s (%p) from %s - the punch sound is chosen from it",
            (void*)mesh, matName, (void*)(uintptr_t)mat, how);
    cachedMesh = mesh; cachedMat = mat;
    return mat;
}

static float BhMeleeDamage()
{
    float d = 0.0f;
    if (g_combatMeleeMove && g_bhMeleeDamageOff >= 0 && SafeRead(g_combatMeleeMove + g_bhMeleeDamageOff, &d, 4) &&
        std::isfinite(d) && d >= 1.0f && d <= 1000.0f) return d;
    return 50.0f;   // TdMove_MeleeBase default
}

// A punch thrown while Faith is crouched (Crouch 15, or the game's own MeleeCrouch 63) lands as
// the game's crouched punch: TdMove_MeleeCrouch.TestHit delivers its own MeleeDamage (33.5 by
// default) with TdDmgType_MeleeCrouch and 800 UU of momentum, and bots react to that damage type
// with their crouch-hit stumble (and block/dodge it as such). Standing punches keep the
// TdMove_Melee values.
struct BhPunchKind { uintptr_t type; float damage; float momentum; bool crouch; };
static BhPunchKind BhPunchFor(uintptr_t pawn, int hand)
{
    BhPunchKind k{ hand == 0 ? g_bhDmgLeft : g_bhDmgRight, 0.0f, 150.0f, false };
    uint8_t move = 0xFF;
    if (g_bhDmgCrouch && g_offMoveState >= 0 && SafeRead(pawn + g_offMoveState, &move, 1) && (move == 15 || move == 63)) {
        char cls[48]{};
        uintptr_t obj = 0;
        float d = 0.0f;
        k.type = g_bhDmgCrouch;
        k.damage = 33.5f;   // TdMove_MeleeCrouch default
        if (ReadMoveClassName(pawn, 63, cls, sizeof(cls), &obj) && obj && !_stricmp(cls, "TdMove_MeleeCrouch") &&
            g_bhMeleeDamageOff >= 0 && SafeRead(obj + g_bhMeleeDamageOff, &d, 4) && std::isfinite(d) && d >= 1.0f && d <= 1000.0f)
            k.damage = d;
        k.momentum = 800.0f;
        k.crouch = true;
        return k;
    }
    k.damage = BhMeleeDamage();
    return k;
}

static bool BhPrepareMelee(uintptr_t enemyPawn, uintptr_t damageType)
{
    if (!g_bhPrepareFn || !enemyPawn || !damageType) return false;
    alignas(4) uint8_t parms[16]{};
    const uint32_t dt = (uint32_t)damageType;
    memcpy(parms, &dt, 4);
    return CombatCall(enemyPawn, g_bhPrepareFn, parms);
}

static bool BhDeliver(const BhEnemy& e, MEVR_Vec3 at, MEVR_Vec3 direction, uintptr_t damageType, float damage, int* healthAfter,
                      float momentumMag = 150.0f)
{
    if (!g_playerCtl || !e.info || !e.info->ok) return false;
    alignas(4) uint8_t parms[256]{};
    int32_t amount = (int32_t)(damage + 0.5f);
    if (e.info->boss && e.health > 0 && amount >= e.health) {
        // Bosses (e.g. TdBotPawn_Celeste) progress via scripted disarm/Kismet, never via
        // Health <= 0 -> ReportBotDied() (which knocks them unconscious and stalls the fight).
        amount = e.health > 1 ? e.health - 1 : 0;
    }
    const uint32_t ctl = (uint32_t)g_playerCtl, type = (uint32_t)damageType, mesh = (uint32_t)e.mesh;
    const float len = sqrtf(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    const MEVR_Vec3 momentum = len > 1e-3f ? MEVR_Vec3{ direction.x / len * momentumMag, direction.y / len * momentumMag, direction.z / len * momentumMag }
                                           : MEVR_Vec3{ 0, 0, 0 };
    memcpy(parms + 0, &amount, 4);
    memcpy(parms + 4, &ctl, 4);
    memcpy(parms + 8, &at, 12);
    memcpy(parms + 20, &momentum, 12);
    memcpy(parms + 32, &type, 4);
    // TraceHitInfo {Material, PhysMaterial, Item, [LevelIndex,] BoneName, HitComponent}, as TestHit
    // fills it: the Neck's physical material and bone, on the enemy's Mesh3p.
    uint8_t* hit = parms + e.info->infoOff;
    const uint32_t physMat = (uint32_t)BhPhysMaterial(e.mesh);
    const int nameAt = e.info->infoSize == 28 ? 16 : 12;
    const uint32_t neck[2] = { g_bhNeckName, 0 };
    memcpy(hit + 4, &physMat, 4);
    memcpy(hit + nameAt, neck, 8);
    memcpy(hit + nameAt + 8, &mesh, 4);
    if (!CombatCall(e.pawn, e.info->fn, parms)) return false;
    int h = 0;
    *healthAfter = SafeRead(e.pawn + g_bhHealthOff, &h, 4) ? h : -9999;
    return true;
}

// ---------------------------------------------------------------- thrown weapons
struct BhThrown {
    uint32_t object = 0;
    double since = 0, prevAt = 0;
    MEVR_Vec3 prev{}, first{};
    mevr::ThrownHitGate gate;
    float closestCm = 1e9f, closestSpeed = 0;    // nearest approach to any enemy joint (diagnostic)
    const char* closestName = nullptr;
    bool hit = false, fadeNoted = false;
    int samples = 0, sweeps = 0, enemySweeps = 0;
    float topSpeed = 0;
    const char* why = "tracking ended";
};
// One line per throw, so a gun that visibly went through someone shows what the tracker saw.
static void BhThrownEnd(const BhThrown& t)
{
    if (!t.object || t.hit) return;
    // Where the tracked gun went: compare with where it was seen to land.
    if (t.samples > 0)
        Log("[hit] thrown weapon %p tracked path (%.0f %.0f %.0f) -> (%.0f %.0f %.0f), %.1f m",
            (void*)(uintptr_t)t.object, t.first.x, t.first.y, t.first.z, t.prev.x, t.prev.y, t.prev.z,
            (double)(VecLength({ t.prev.x - t.first.x, t.prev.y - t.first.y, t.prev.z - t.first.z }) / g_worldScale));
    if (t.closestName)
        Log("[hit] thrown weapon %p missed (%s): closest %.0f cm from a %s joint (contact at %.0f) at %.1f m/s; "
            "%d samples, %d sweeps, %d near enemies, top %.1f m/s",
            (void*)(uintptr_t)t.object, t.why, (double)t.closestCm, t.closestName, (double)mevr::kThrownBoneRadiusCm,
            (double)t.closestSpeed, t.samples, t.sweeps, t.enemySweeps, (double)t.topSpeed);
    else
        Log("[hit] thrown weapon %p: no enemy within 2.5 m of its path (%s); %d samples, %d sweeps, top %.1f m/s",
            (void*)(uintptr_t)t.object, t.why, t.samples, t.sweeps, (double)t.topSpeed);
}
static BhThrown g_bhThrown[4];

static void BodyHitTrackThrown(uint32_t object)
{
    if (!object || !g_thrownHits) return;
    BhThrown* slot = &g_bhThrown[0];
    for (auto& t : g_bhThrown) if (!t.object || t.since < slot->since) { slot = &t; if (!t.object) break; }
    *slot = BhThrown{};
    slot->object = object;
    slot->since = NowMs();
}

// ---------------------------------------------------------------- per frame (game thread)
struct BhHand {
    mevr::FistHitGate gate;
    MEVR_Vec3 prev{};
    bool havePrev = false;
    long prevFrame = 0;
};
static BhHand g_bhHands[2];

static bool BhHandIsFree(int h, uint32_t weapon)
{
    if (PkHandIsTheGames(h)) return false;                                  // on a ledge, pipe, bar
    if (!weapon) return true;
    if ((InterlockedCompareExchange(&g_gunGripMask, 0, 0) & (1L << h)) != 0) return false;   // on the fore-end
    if (g_gun.weapon == weapon) {
        if (g_gun.cycle.gripped() && g_gun.boltHand == h) return false;   // working the bolt
        if (h == CombatHoldingHand() && !g_gun.primaryReleased) return false;
        return true;
    }
    return h != CombatHoldingHand();
}

static void BodyHitTick(uintptr_t pawn, uint32_t weapon)
{
    static bool announced = false;
    if (!BhMetadataReady()) return;
    if (!announced) {
        announced = true;
        Log("[hit] physical hits ready: punches %s (fist into the body at %.1f m/s or faster),"
            " thrown weapons %s (%.1f m/s or faster)", g_motionPunch && g_punchPhysical ? "ON" : "off",
            (double)g_punchSpeedMs, g_thrownHits ? "ON" : "off", (double)g_throwHitSpeedMs);
    }
    const double now = NowMs();
    const float uuPerCm = g_worldScale / 100.0f;
    P13PoseSnapshot pose{};
    const bool poseOk = ReadP13PoseSnapshot(&pose) && pose.presentFrame > 0 &&
                        g_frames - pose.presentFrame >= 0 && g_frames - pose.presentFrame <= 3;
    // Match Update1pArms: re-anchor the hand poses onto the live pawn + direct VR room yaw so the
    // collision fist is in the exact world position the player sees rendered.
    if (poseOk) LateReanchorP13Pose(pawn, &pose);
    const bool punchLive = poseOk && g_motionPunch && g_punchPhysical && g_motionHands && g_gripToGrip &&
                           g_xrState == XR_SESSION_STATE_FOCUSED && CurrentViewTargetIsPawn(pawn);
    static BhVelHistory hist[2];
    AcquireSRWLockShared(&g_bhVelLock);
    hist[0] = g_bhVel[0]; hist[1] = g_bhVel[1];
    ReleaseSRWLockShared(&g_bhVelLock);
    // Per hand: the newest sample (room speed, for the log) and the history as plain arrays.
    static mevr::HitVec winVel[2][kBhVelHistory];
    static double winAt[2][kBhVelHistory];
    BhHandVelocity vel[2];
    for (int h = 0; h < 2; ++h) {
        for (int k = 0; k < kBhVelHistory; ++k) {
            const BhHandVelocity& v = hist[h].s[k];
            winVel[h][k] = { v.world.x / g_worldScale, v.world.y / g_worldScale, v.world.z / g_worldScale };
            winAt[h][k] = v.valid ? v.at : 0.0;
        }
        vel[h] = hist[h].s[(hist[h].next + kBhVelHistory - 1) % kBhVelHistory];
    }

    // Sweeps this frame: up to two fists and four thrown guns.
    struct Sweep { MEVR_Vec3 a, b; bool live; float dt; };
    Sweep fist[2]{};
    for (int h = 0; h < 2; ++h) {
        BhHand& hand = g_bhHands[h];
        const auto& p = h == 0 ? pose.left : pose.right;
        const bool tracked = punchLive && p.active && p.worldValid && FiniteVec(p.worldPosition) && BhHandIsFree(h, weapon);
        // Not tracked this frame: no sweep. The gate keeps its state, so a one-frame tracking or
        // pose-snapshot blip does not re-arm a fist that is still inside the body it just hit.
        if (!tracked) { hand.havePrev = false; continue; }
        // Prefer Faith's actual rendered Mesh1p middle-knuckle bone (SpaceBases * LocalToWorld) so
        // visual-to-collision alignment is 0.0 cm exact even when arm-clamp or LocalToWorld shifts
        // the rendered hand from the raw controller pose. Fall back to wrist + 9 cm forward.
        MEVR_Vec3 meshH{}, meshK{};
        MEVR_Vec3 strikePos{};
        if (CombatTraceReadMesh1pHand(h, &meshH, &meshK)) {
            strikePos = meshK;
        } else {
            const MEVR_Vec3 fwd = RotateByQuaternion(p.worldOrientation, { 1.0f, 0.0f, 0.0f });
            const float knuckleOff = mevr::kFistKnuckleOffsetCm * uuPerCm;
            strikePos = FiniteVec(fwd)
                ? MEVR_Vec3{ p.worldPosition.x + fwd.x * knuckleOff,
                             p.worldPosition.y + fwd.y * knuckleOff,
                             p.worldPosition.z + fwd.z * knuckleOff }
                : p.worldPosition;
        }
        MEVR_Vec3 from = strikePos;
        if (hand.havePrev && g_frames - hand.prevFrame <= 3) {
            const float dx = strikePos.x - hand.prev.x, dy = strikePos.y - hand.prev.y,
                        dz = strikePos.z - hand.prev.z;
            // A snap turn or teleport moves the hand's world point a long way in one frame: no sweep.
            if (dx * dx + dy * dy + dz * dz <= (60.0f * uuPerCm) * (60.0f * uuPerCm)) from = hand.prev;
        }
        fist[h] = { from, strikePos, true, 0.0f };
        hand.prev = strikePos; hand.havePrev = true; hand.prevFrame = g_frames;
    }
    uint32_t world = 0;
    const bool haveWorld = CombatReadField(pawn, CWorld, &world, 4) && world;
    Sweep thrown[4]{};
    for (int i = 0; i < 4; ++i) {
        BhThrown& t = g_bhThrown[i];
        if (!t.object) continue;
        MEVR_Vec3 at{};
        t.why = !g_thrownHits ? "thrown hits off" : !haveWorld ? "no world" : now - t.since > 3000.0 ? "3 s elapsed" :
                t.gate.done ? "touched (gate done)" : "pickup gone/hidden";
        // A fading pickup (an empty gun) is still in flight and drawn: keep tracking it.
        if (!g_thrownHits || !g_combatSpatialReady || !haveWorld || now - t.since > 3000.0 || t.gate.done ||
            !CombatPickupAlive(t.object, world, &at, nullptr, true, nullptr, true)) { BhThrownEnd(t); t = BhThrown{}; continue; }
        bool fading = false;
        if (!t.fadeNoted && CombatBoolField(t.object, CFade, &fading) && fading) {
            t.fadeNoted = true;
            Log("[hit] thrown weapon %p is fading out (empty gun) after %d samples - still tracked for hits",
                (void*)(uintptr_t)t.object, t.samples);
        }
        if (!t.samples) t.first = at;
        ++t.samples;
        if (t.prevAt > 0 && now - t.prevAt < 100.0) { thrown[i] = { t.prev, at, true, (float)((now - t.prevAt) * 0.001) }; ++t.sweeps; }
        t.prev = at; t.prevAt = now;
    }

    // Enemies near anything that could strike this frame.
    // An open hand only re-arms; a fist is a query point.
    MEVR_Vec3 points[6]; int pointCount = 0;
    for (int h = 0; h < 2; ++h) {
        if (!fist[h].live) continue;
        if (g_bhHands[h].gate.isFist(g_gripValue[h])) points[pointCount++] = fist[h].b;
        else { g_bhHands[h].gate.update(g_gripValue[h], false, 0, 0.0f, g_punchSpeedMs, true); fist[h].live = false; }
    }
    for (int i = 0; i < 4; ++i) if (thrown[i].live) points[pointCount++] = thrown[i].b;
    if (!pointCount) return;
    BhGatherEnemies(pawn, points, pointCount, 2.5f * g_worldScale);

    const float fistR = mevr::kBodyBoneRadiusCm * uuPerCm, clearR = fistR + mevr::kBodyClearMarginCm * uuPerCm;
    CombatTraceHand traceHands[2]{};
    bool traceRecord = false;
    int  traceEnemyIdx = g_bhEnemyCount > 0 ? 0 : -1;
    for (int h = 0; h < 2; ++h) {
        if (!fist[h].live) continue;
        BhHand& hand = g_bhHands[h];
        // Earliest contact over all nearby enemies, and whether the spent enemy is now clear.
        mevr::BodyContact best; int bestEnemy = -1;
        bool clear = true;
        float nearest = 1e9f; int nearestEnemy = -1; mevr::HitVec nearestBonePos{};
        const mevr::HitVec a{ fist[h].a.x, fist[h].a.y, fist[h].a.z }, b{ fist[h].b.x, fist[h].b.y, fist[h].b.z };
        for (int e = 0; e < g_bhEnemyCount; ++e) {
            const auto& en = g_bhEnemies[e];
            const mevr::BodyContact c = mevr::HitSweepBones(a, b, en.bones, en.boneCount, fistR);
            // Only an ENTRY counts: a bone the sweep starts inside (a fist left in it, or the enemy
            // stepping onto a held fist) is not a new contact - but entering another bone from
            // there is (HitSweepBones; a hook that grazed the gun arm still lands on the chest).
            if (c.touching && !c.startedInside && (bestEnemy < 0 || c.along < best.along)) { best = c; bestEnemy = e; }
            for (int k = 0; k < en.boneCount; ++k) {
                const float d2 = mevr::HitSegmentPointDist2(a, b, en.bones[k], nullptr);
                if (d2 < nearest * nearest) { nearest = sqrtf(d2); nearestEnemy = e; nearestBonePos = en.bones[k]; }
            }
            if (en.pawn == hand.gate.spentOn)
                for (int k = 0; k < en.boneCount && clear; ++k) {
                    const mevr::HitVec d = mevr::HitSub(b, en.bones[k]);
                    clear = mevr::HitDot(d, d) > clearR * clearR;
                }
        }
        // Incoming-punch telegraph (35-85 cm out): notify the enemy before impact so Pursuit cops
        // and Celeste can dodge/counter and regular cops can raise a block, while blindside punches
        // from behind still land cleanly.
        if (g_bhPrepareFn && bestEnemy < 0 && nearestEnemy >= 0 && vel[h].valid && now - vel[h].at < 100.0 &&
            vel[h].speed >= g_punchSpeedMs && nearest >= 35.0f * uuPerCm && nearest <= 85.0f * uuPerCm) {
            const BhEnemy& en = g_bhEnemies[nearestEnemy];
            if (en.pawn != g_takedownPawn && en.pawn != hand.gate.spentOn) {
                const float teleClosing = mevr::HitPeakClosingSpeed(winVel[h], winAt[h], kBhVelHistory, now,
                                                                    mevr::kPunchSpeedWindowMs, b, nearestBonePos);
                if (teleClosing >= g_punchSpeedMs) {
                    bool inFront = true;
                    int32_t eYaw = 0;
                    if (g_offActorRotation >= 0 && SafeRead(en.pawn + g_offActorRotation + 4, &eYaw, 4)) {
                        const float y = (float)eYaw * (6.2831853f / 65536.0f);
                        inFront = cosf(y) * (b.x - nearestBonePos.x) + sinf(y) * (b.y - nearestBonePos.y) > 0.0f;
                    }
                    if (inFront) {
                        struct PrepCooldown { uintptr_t pawn = 0; double at = 0; };
                        static PrepCooldown s_prep[4]{};
                        static int s_prepNext = 0;
                        int slot = -1;
                        for (int i = 0; i < 4; ++i) if (s_prep[i].pawn == en.pawn) { slot = i; break; }
                        if (slot < 0 || now - s_prep[slot].at >= 650.0) {
                            if (slot < 0) { slot = s_prepNext; s_prepNext = (s_prepNext + 1) & 3; }
                            s_prep[slot] = { en.pawn, now };
                            BhPrepareMelee(en.pawn, BhPunchFor(pawn, h).type);
                            Log("[hit] %s fist telegraphed %s at %.0f cm (%.1f m/s into body) -> PrepareForMeleeAttack",
                                h ? "RIGHT" : "LEFT", en.info->name, (double)(nearest / uuPerCm), (double)teleClosing);
                        }
                    }
                }
            }
        }
        float closing = 0.0f;
        float peakRoom = vel[h].valid ? vel[h].speed : 0.0f;
        for (int k = 0; k < kBhVelHistory; ++k) {
            if (winAt[h][k] > 0.0 && now - winAt[h][k] <= mevr::kPunchSpeedWindowMs) {
                const float s = mevr::HitLen(winVel[h][k]);
                if (s > peakRoom) peakRoom = s;
            }
        }
        if (bestEnemy >= 0) {
            closing = mevr::HitPeakClosingSpeed(winVel[h], winAt[h], kBhVelHistory, now, mevr::kPunchSpeedWindowMs,
                                                best.point, best.bonePos);
            if (closing < -1e8f) closing = 0.0f;   // no samples in the window
        }
        const uintptr_t target = bestEnemy >= 0 ? g_bhEnemies[bestEnemy].pawn : 0;
        const mevr::FistHit r = hand.gate.update(g_gripValue[h], bestEnemy >= 0, target, closing, g_punchSpeedMs, clear, peakRoom);
        {
            const auto& p = h == 0 ? pose.left : pose.right;
            auto& th = traceHands[h];
            th.valid = true;
            th.grip = g_gripValue[h];
            th.wrist = p.worldPosition;
            th.strike = fist[h].b;
            th.meshOk = CombatTraceReadMesh1pHand(h, &th.meshHand, &th.meshKnuckle);
            th.velMs = { vel[h].world.x / g_worldScale, vel[h].world.y / g_worldScale, vel[h].world.z / g_worldScale };
            th.roomSpeed = vel[h].speed;
            th.closing = closing;
            th.nearestCm = nearest / uuPerCm;
            th.hitBone = bestEnemy >= 0 ? best.bone : -1;
            th.event = r == mevr::FistHit::Hit ? "hit"
                     : r == mevr::FistHit::TooSlow ? "slow"
                     : r == mevr::FistHit::Wait ? "wait"
                     : (nearestEnemy >= 0 && nearest < fistR + 35.0f * uuPerCm) ? "near" : "none";
            if (nearestEnemy >= 0 && (vel[h].speed >= 1.5f || r == mevr::FistHit::Hit || r == mevr::FistHit::TooSlow)) {
                traceRecord = true;
                traceEnemyIdx = bestEnemy >= 0 ? bestEnemy : nearestEnemy;
            }
        }
        // Diagnostics for "the punch did not count": a fast fist that entered a body while the last
        // stroke was still spent, or that passed close to a body without touching it.
        static double lastNote[2] = { 0, 0 };
        // A fast fist touched a bone side-on: not a hit, and the stroke stays ready for the head or
        // torso next frame (FistHitGate). Silent before, so these strokes read as misses in the log.
        static double lastGraze[2] = { 0, 0 };
        if (r == mevr::FistHit::None && bestEnemy >= 0 && now - lastGraze[h] > 300.0) {
            lastGraze[h] = now;
            Log("[hit] %s fist grazed %s bone #%d side-on - %.1f m/s into it at %.1f m/s room speed; still armed",
                h ? "RIGHT" : "LEFT", g_bhEnemies[bestEnemy].info->name, best.bone, (double)closing, (double)peakRoom);
        }
        if (now - lastNote[h] > 500.0 && vel[h].valid && now - vel[h].at < 100.0 && vel[h].speed >= g_punchSpeedMs) {
            if (r == mevr::FistHit::Wait && bestEnemy >= 0) {
                lastNote[h] = now;
                Log("[hit] %s fist reached %s at %.1f m/s but the last punch is still spent - it needs to come %.0f cm clear first",
                    h ? "RIGHT" : "LEFT", g_bhEnemies[bestEnemy].info->name, (double)closing, (double)mevr::kBodyClearMarginCm);
            } else if (bestEnemy < 0 && nearestEnemy >= 0 && nearest > fistR && nearest < fistR + 20.0f * uuPerCm) {
                lastNote[h] = now;
                Log("[hit] %s fist swung past %s at %.1f m/s room speed, %.0f cm from the nearest bone (contact at %.0f) - a miss",
                    h ? "RIGHT" : "LEFT", g_bhEnemies[nearestEnemy].info->name, (double)vel[h].speed,
                    (double)(nearest / uuPerCm), (double)mevr::kBodyBoneRadiusCm);
            }
        }
        if (r == mevr::FistHit::Hit) {
            const BhEnemy& en = g_bhEnemies[bestEnemy];
            int after = en.health;
            const bool takedown = en.pawn == g_takedownPawn;
            const BhPunchKind kind = BhPunchFor(pawn, h);
            const float damage = takedown ? 0.0f : kind.damage;
            const bool ok = takedown || BhDeliver(en, { best.point.x, best.point.y, best.point.z }, vel[h].world,
                                                  kind.type, damage, &after, kind.momentum);
            if (ok) { g_bhLastHitPawn = en.pawn; g_bhLastHitFrame = g_frames; g_bhLastHitHand = h; ++g_bhHitSeq; }
            InterlockedExchange(&g_bhHapticRequest[h], 2);
            Log("[hit] %s %sfist hit %s (%p) at %.1f m/s into the body (room speed %.1f), bone #%d, %.0f damage: %s, health %d -> %d",
                h ? "RIGHT" : "LEFT", kind.crouch ? "crouched " : "", en.info->name, (void*)en.pawn, (double)closing, (double)vel[h].speed, best.bone,
                (double)damage, takedown ? "takedown blow (no damage)" : ok ? "delivered" : "CALL FAILED", en.health, after);
        } else if (r == mevr::FistHit::TooSlow) {
            InterlockedExchange(&g_bhHapticRequest[h], 1);
            static double lastSlow = 0;
            if (now - lastSlow > 1000.0) {
                lastSlow = now;
                Log("[hit] %s fist touched %s at %.1f m/s - under PunchSpeed %.1f, no hit (pull back to try again)",
                    h ? "RIGHT" : "LEFT", g_bhEnemies[bestEnemy].info->name, (double)closing, (double)g_punchSpeedMs);
            }
        }
    }
    if (traceRecord && traceEnemyIdx >= 0 && traceEnemyIdx < g_bhEnemyCount)
        CombatTraceWritePunch(now, pawn, pose.sampledHead.position, traceHands, &g_bhEnemies[traceEnemyIdx]);
    const float gunR = mevr::kThrownBoneRadiusCm * uuPerCm;
    // Account for WorldInfo.TimeDilation (Reaction Time / slow-mo): a gun thrown at 10 m/s in
    // 0.25x slow-mo moves 4x slower per wall-clock second, so divide by game-dilated dt.
    float worldDil = 1.0f;
    if (haveWorld && g_offTimeDilation >= 0) {
        float td = 1.0f;
        if (SafeRead((uintptr_t)world + g_offTimeDilation, &td, sizeof(td)) &&
            std::isfinite(td) && td >= 0.05f && td <= 2.0f) worldDil = td;
    }
    for (int i = 0; i < 4; ++i) {
        if (!thrown[i].live) continue;
        BhThrown& t = g_bhThrown[i];
        const mevr::HitVec a{ thrown[i].a.x, thrown[i].a.y, thrown[i].a.z }, b{ thrown[i].b.x, thrown[i].b.y, thrown[i].b.z };
        mevr::BodyContact best; int bestEnemy = -1;
        // Speed from the gun's own motion over the last frame, in undilated game m/s.
        const float wallDt = thrown[i].dt > 0.004f ? thrown[i].dt : 1.0f / 90.0f;
        const float gameDt = wallDt * worldDil;
        const mevr::HitVec v{ (b.x - a.x) / gameDt / g_worldScale, (b.y - a.y) / gameDt / g_worldScale,
                              (b.z - a.z) / gameDt / g_worldScale };
        const float gunSpd = mevr::HitLen(v);
        if (gunSpd > t.topSpeed) t.topSpeed = gunSpd;
        if (g_bhEnemyCount > 0) ++t.enemySweeps;
        for (int e = 0; e < g_bhEnemyCount; ++e) {
            const mevr::BodyContact c = mevr::HitSweepBones(a, b, g_bhEnemies[e].bones, g_bhEnemies[e].boneCount, gunR);
            if (c.touching && (bestEnemy < 0 || c.along < best.along)) { best = c; bestEnemy = e; }
            for (int k = 0; k < g_bhEnemies[e].boneCount; ++k) {
                const float cm = sqrtf(mevr::HitSegmentPointDist2(a, b, g_bhEnemies[e].bones[k], nullptr)) / uuPerCm;
                if (cm < t.closestCm) { t.closestCm = cm; t.closestSpeed = gunSpd; t.closestName = g_bhEnemies[e].info->name; }
            }
        }
        if (bestEnemy < 0) continue;
        const float closing = mevr::HitClosingSpeed(v, best.point, best.bonePos);
        // Edge clips on a fast-flying gun still count: use full gun speed whenever it is not
        // moving away from the bone (closing > 0).
        const float effSpeed = closing > 0.0f ? gunSpd : closing;
        const mevr::FistHit r = t.gate.update(true, effSpeed, g_throwHitSpeedMs);
        const BhEnemy& en = g_bhEnemies[bestEnemy];
        if (r == mevr::FistHit::Hit) {
            t.hit = true;
            int after = en.health;
            const float damage = BhMeleeDamage();
            if (en.pawn == g_takedownPawn) continue;   // see g_takedownPawn
            const uintptr_t dmgType = g_bhDmgThrow ? g_bhDmgThrow : g_bhDmgMelee;
            const bool ok = BhDeliver(en, { best.point.x, best.point.y, best.point.z }, { b.x - a.x, b.y - a.y, b.z - a.z },
                                      dmgType, damage, &after, 400.0f);
            char dtName[48] = "Melee";
            if (dmgType) ReadObjName(dmgType, dtName, sizeof(dtName));
            Log("[hit] thrown weapon %p hit %s (%p) at %.1f m/s (dil %.2fx), bone #%d, %.0f dmg (%s): %s, health %d -> %d",
                (void*)(uintptr_t)t.object, en.info->name, (void*)en.pawn, (double)effSpeed, (double)worldDil,
                best.bone, (double)damage, dtName, ok ? "delivered" : "CALL FAILED", en.health, after);
        } else if (r == mevr::FistHit::TooSlow) {
            Log("[hit] thrown weapon %p reached %s at %.1f m/s (dil %.2fx) - under ThrowHitSpeed %.1f, no damage",
                (void*)(uintptr_t)t.object, en.info->name, (double)effSpeed, (double)worldDil, (double)g_throwHitSpeedMs);
        }
    }
}
