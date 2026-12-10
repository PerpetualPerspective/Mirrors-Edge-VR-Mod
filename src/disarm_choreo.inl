// VR-native slow-mo disarm (2026-12-01). The rules: disarm_choreo.h (tools/test-disarm-choreo.ps1,
// ported in tools/sim/combat_sim.py). Included by combat_interaction.inl after combat_body_hits.inl,
// whose metadata, enemy bones, physical material and TakeDamage call it reuses.
//
// Y is only taken from the game when this disarm is sure to end with the enemy disarmed and down:
//   - the game's own disarm check passes with DisarmState >= 2 (the enemy's weapon is flashing);
//   - the enemy can be knocked out: not the tutorial bot, a boss or scripted AI, not in AI god mode,
//     not a shield material at the neck, and its TakeDamage layout validated.
// Otherwise Y goes to the game and the game's own disarm runs.
//
// During: the enemy's pawn, AI controller and weapon are frozen (CustomTimeDilation 0); the world
// runs at 0.02x. Ends: by the player (beat 2), by itself after autoFinishSec, if the enemy dies, the
// player walks away, dies, or the world/pawn changes. The headset leaving focus pauses it.
// Finish order: unfreeze all three -> RemoveAllInvulnerableTo('botMelee') -> take the gun as
// TdMOVE_Disarm does (TakeDisarmedPawnsWeapon, SetCurrentWeapon, AttachWeaponToHand) -> zero the
// enemy's dropped ammo so no second gun appears -> 300 melee damage -> world time back to normal,
// unless the game's own reaction time is running.
#include "disarm_choreo.h"

static void CombatTryDisarm(uintptr_t pawn);   // combat_interaction.inl: the game's own disarm

static mevr::DisarmChoreoState  g_disarmChoreoState{};
static mevr::DisarmChoreoConfig g_disarmChoreoCfg{};
static double    g_disarmLastTickMs = 0.0;
static double    g_disarmLastLogMs  = 0.0;
static int       g_disarmAutoPickupHand = -1;
static double    g_disarmAutoPickupUntilMs = 0.0;
static uintptr_t g_disarmParryCandidate = 0;
static uintptr_t g_disarmSessionPawn = 0;
static uint32_t  g_disarmSessionWorld = 0;
static int       g_disarmReadFailFrames = 0;
static MEVR_Vec3 g_disarmLastWep{}, g_disarmLastHead{};
static uint32_t  g_disarmLastMesh = 0;
static int       g_disarmLastHp = 0;

// A created gun that SetCurrentWeapon has not put in the player's hands yet: retried for a few
// frames, only while the player pawn and world are unchanged and the gun keeps its class.
struct DisarmEquipRetry { uint32_t weapon = 0; char cls[64]{}; uintptr_t pawn = 0; uint32_t world = 0; int hand = 1; int framesLeft = 0; };
static DisarmEquipRetry g_disarmEquip{};

// ---------------------------------------------------------------- freezing the enemy
struct DisarmFrozen { uintptr_t obj = 0; float original = 1.0f; char cls[64]{}; };
static DisarmFrozen g_disarmFrozen[3];       // enemy pawn, its AI controller, its weapon
static uintptr_t g_disarmFrozenPlayer = 0;
static uint32_t  g_disarmFrozenWorld = 0;

static uint32_t DisarmWorldOf(uintptr_t pawn)
{
    uint32_t world = 0;
    return CombatReadField(pawn, CWorld, &world, 4) ? world : 0;
}

static void DisarmFreezeOne(int slot, uintptr_t obj)
{
    DisarmFrozen& f = g_disarmFrozen[slot];
    f = DisarmFrozen{};
    if (g_bhCustomTimeDilOff < 0 || obj < 0x10000) return;
    float original = 1.0f;
    if (!SafeRead(obj + g_bhCustomTimeDilOff, &original, 4) || !std::isfinite(original) ||
        original <= 0.0f || original > 10.0f) original = 1.0f;
    if (!ReadClassName(obj, f.cls, sizeof(f.cls))) return;
    const float zero = 0.0f;
    if (!WriteRigBytes(obj + g_bhCustomTimeDilOff, &zero, sizeof(zero))) return;
    f.obj = obj;
    f.original = original;
}

static void DisarmFreezeTarget(uintptr_t enemy, uintptr_t player, uint32_t world)
{
    uint32_t controller = 0, weapon = 0;
    if (g_bhPawnCtlOff >= 0) SafeU32(enemy + g_bhPawnCtlOff, &controller);
    if (g_offWeapon >= 0) SafeU32(enemy + g_offWeapon, &weapon);
    DisarmFreezeOne(0, enemy);
    DisarmFreezeOne(1, controller);
    DisarmFreezeOne(2, weapon);
    g_disarmFrozenPlayer = player;
    g_disarmFrozenWorld = world;
}

// Writes the original CustomTimeDilation back only when the player pawn and world are the ones the
// freeze was made in, and each object still has the class it had. After a death, a checkpoint
// reload or a level change the pointers may be freed or reused: then nothing is written.
static void DisarmUnfreezeAll(uintptr_t player, uint32_t world)
{
    const bool same = player && world && player == g_disarmFrozenPlayer && world == g_disarmFrozenWorld;
    int restored = 0, dropped = 0;
    for (auto& f : g_disarmFrozen) {
        if (!f.obj) continue;
        char cls[64]{};
        if (same && ReadClassName(f.obj, cls, sizeof(cls)) && !strcmp(cls, f.cls) &&
            WriteRigBytes(f.obj + g_bhCustomTimeDilOff, &f.original, sizeof(f.original))) ++restored;
        else ++dropped;
        f = DisarmFrozen{};
    }
    g_disarmFrozenPlayer = 0;
    g_disarmFrozenWorld = 0;
    if (dropped)
        Log("[disarm] unfreeze: %d restored, %d left alone (pawn or world changed, or the object is gone)",
            restored, dropped);
}

// World time back to normal - unless the game's own reaction time is running, which drives the
// dilation and its fade itself.
static void DisarmRestoreTime()
{
    bool reaction = false;
    if (g_playerCtl && CombatBoolField(g_playerCtl, CReactionTime, &reaction) && reaction) {
        Log("[disarm] reaction time is active - leaving world time to the game");
        return;
    }
    SetWorldTimeDilation(1.0f);
}

// Clears the disarm's cues. The ghost-hand channel is shared with the parkour hints: it is only
static void DisarmSetHintBanner(const char* text, uint32_t rgb)
{
    AcquireSRWLockExclusive(&g_disarmHintLock);
    if (text && text[0]) {
        strncpy_s(g_disarmHintText, text, _TRUNCATE);
        g_disarmHintRgb = rgb;
    } else {
        g_disarmHintText[0] = '\0';
        g_disarmHintRgb = 0;
    }
    ReleaseSRWLockExclusive(&g_disarmHintLock);
}

// cleared if the disarm was the one drawing on it.
static void DisarmChoreoClearCue()
{
    if (InterlockedExchange(&g_disarmGhostActive, 0) != 0) {
        InterlockedExchange(&g_pkGhostSegs[0], 0);
        InterlockedExchange(&g_pkGhostSegs[1], 0);
    }
    InterlockedExchange(&g_disarmGhostMatched[0], 0);
    InterlockedExchange(&g_disarmGhostMatched[1], 0);
    InterlockedExchange(&g_disarmGhostRgb[0], 0);
    InterlockedExchange(&g_disarmGhostRgb[1], 0);
    DisarmSetHintBanner(nullptr, 0);
}

static void DisarmEndSession(uintptr_t pawn, uint32_t world, const char* why, bool restoreTime)
{
    g_disarmChoreoState.reset();
    DisarmUnfreezeAll(pawn, world);
    DisarmChoreoClearCue();
    if (restoreTime) DisarmRestoreTime();
    InterlockedExchange(&g_disarmYQuietUntil, (LONG)(GetTickCount64() + 1000));
    InterlockedExchange(&g_disarmActive, 0);
    g_disarmSessionPawn = 0;
    g_disarmSessionWorld = 0;
    g_disarmReadFailFrames = 0;
    if (why) Log("*** [disarm] ended: %s", why);
}

// Publishes clear 3D diegetic cues using ParkourGhostHands (up to 20 segs per channel):
//   - Beat 1 (GrabGun): large glowing 3D octahedron right on the enemy's weapon.
//   - Beat 2 (StrikeOrRip): bright green 3D PULL ARROW pointing from the gun back toward the
//     player (showing "PULL/RIP IT!") + a cyan 3D strike crosshair on the enemy's head!
static void DisarmChoreoPublishCues(mevr::DisarmPhase phase, const MEVR_Vec3& gunPos,
                                    const MEVR_Vec3& headPos, const MEVR_Vec3& playerPos,
                                    float uuPerCm, bool handNear)
{
    auto buildOcta = [](PkGhostSeg* seg, const MEVR_Vec3& c, float r) -> int {
        const MEVR_Vec3 px{ c.x + r, c.y, c.z }, nx{ c.x - r, c.y, c.z };
        const MEVR_Vec3 py{ c.x, c.y + r, c.z }, ny{ c.x, c.y - r, c.z };
        const MEVR_Vec3 pz{ c.x, c.y, c.z + r }, nz{ c.x, c.y, c.z - r };
        int n = 0;
        seg[n++] = { nx, px }; seg[n++] = { ny, py }; seg[n++] = { nz, pz };
        seg[n++] = { pz, px }; seg[n++] = { pz, nx }; seg[n++] = { pz, py }; seg[n++] = { pz, ny };
        seg[n++] = { nz, px }; seg[n++] = { nz, nx }; seg[n++] = { nz, py }; seg[n++] = { nz, ny };
        return n;
    };

    PkGhostSeg seg0[kPkGhostSegMax]{}, seg1[kPkGhostSegMax]{};
    int n0 = 0, n1 = 0;
    bool hi0 = false, hi1 = false;

    if (phase == mevr::DisarmPhase::GrabGun) {
        n0 = buildOcta(seg0, gunPos, 12.0f * uuPerCm);
        hi0 = handNear;
    } else if (phase == mevr::DisarmPhase::StrikeOrRip) {
        // Channel 0 (bright green): 3D PULL ARROW from gun toward player (24 cm long + arrowhead!)
        MEVR_Vec3 dir{ playerPos.x - gunPos.x, playerPos.y - gunPos.y, 0.0f };
        const float dlen = sqrtf(dir.x * dir.x + dir.y * dir.y);
        if (dlen > 1e-3f) { dir.x /= dlen; dir.y /= dlen; }
        else { dir = { -1.0f, 0.0f, 0.0f }; }
        const MEVR_Vec3 side{ -dir.y, dir.x, 0.0f };
        const MEVR_Vec3 up{ 0.0f, 0.0f, 1.0f };
        const float shaftLen = 24.0f * uuPerCm;
        const float headLen  = 8.0f * uuPerCm;
        const float headW    = 6.0f * uuPerCm;
        const MEVR_Vec3 tip{ gunPos.x + dir.x * shaftLen, gunPos.y + dir.y * shaftLen, gunPos.z };
        const MEVR_Vec3 base{ tip.x - dir.x * headLen, tip.y - dir.y * headLen, tip.z };
        seg0[n0++] = { gunPos, tip };
        seg0[n0++] = { tip, { base.x + side.x * headW, base.y + side.y * headW, base.z } };
        seg0[n0++] = { tip, { base.x - side.x * headW, base.y - side.y * headW, base.z } };
        seg0[n0++] = { tip, { base.x, base.y, base.z + headW } };
        seg0[n0++] = { tip, { base.x, base.y, base.z - headW } };
        // Second chevron halfway along the shaft so direction is unmistakable!
        const MEVR_Vec3 mid{ gunPos.x + dir.x * (shaftLen * 0.55f), gunPos.y + dir.y * (shaftLen * 0.55f), gunPos.z };
        const MEVR_Vec3 midB{ mid.x - dir.x * (headLen * 0.7f), mid.y - dir.y * (headLen * 0.7f), mid.z };
        seg0[n0++] = { mid, { midB.x + side.x * (headW * 0.7f), midB.y + side.y * (headW * 0.7f), midB.z } };
        seg0[n0++] = { mid, { midB.x - side.x * (headW * 0.7f), midB.y - side.y * (headW * 0.7f), midB.z } };
        hi0 = true;

        // Channel 1 (cyan): 3D strike target on enemy's head/jaw
        n1 = buildOcta(seg1, headPos, 10.0f * uuPerCm);
        hi1 = handNear;
    }

    InterlockedExchange(&g_pkGhostSegs[0], 0);
    InterlockedExchange(&g_pkGhostSegs[1], 0);
    if (n0 > 0) memcpy(g_pkGhostSeg[0], seg0, sizeof(PkGhostSeg) * (size_t)n0);
    if (n1 > 0) memcpy(g_pkGhostSeg[1], seg1, sizeof(PkGhostSeg) * (size_t)n1);
    InterlockedExchange(&g_disarmGhostMatched[0], hi0 ? 1 : 0);
    InterlockedExchange(&g_disarmGhostMatched[1], hi1 ? 1 : 0);
    InterlockedExchange(&g_disarmGhostRgb[0], 0);
    InterlockedExchange(&g_disarmGhostRgb[1], 0);
    InterlockedExchange(&g_pkGhostSegs[0], n0);
    InterlockedExchange(&g_pkGhostSegs[1], n1);
    InterlockedExchange(&g_disarmGhostActive, (n0 > 0 || n1 > 0) ? 1 : 0);
    if (phase == mevr::DisarmPhase::GrabGun) {
        DisarmSetHintBanner("GRAB GUN (THAT HAND KEEPS IT)", 0xE0F2FFu);
    } else if (phase == mevr::DisarmPhase::StrikeOrRip) {
        const int gh = g_disarmChoreoState.gunHand;
        if (gh == 0) DisarmSetHintBanner("LEFT: PULL GUN  OR  RIGHT: PUNCH HEAD", 0x46D2FFu);
        else if (gh == 1) DisarmSetHintBanner("RIGHT: PULL GUN  OR  LEFT: PUNCH HEAD", 0xFFB030u);
        else DisarmSetHintBanner("PULL GUN  OR  PUNCH HEAD", 0x60FF90u);
    } else {
        DisarmSetHintBanner(nullptr, 0);
    }
}

// ---------------------------------------------------------------- when Y starts it
// Any living pawn other than the player within `range` UU. The parry check below makes game calls
// and a trace, so it only runs with an enemy in reach.
static bool DisarmEnemyWithin(uintptr_t player, float range)
{
    if (g_dropWorldOff < 0 || g_dropPawnListOff < 0 || g_dropNextPawnOff < 0 || g_bhHealthOff < 0) return false;
    MEVR_Vec3 me{};
    uint32_t world = 0, cur = 0;
    if (!SafeRead(player + g_offActorLocation, &me, sizeof(me)) || !SafeU32(player + g_dropWorldOff, &world) ||
        !world || !SafeU32(world + g_dropPawnListOff, &cur)) return false;
    for (int guard = 0; cur >= 0x10000 && guard < 128; ++guard) {
        const uintptr_t p = cur;
        if (!SafeU32(p + g_dropNextPawnOff, &cur)) cur = 0;
        if (p == player) continue;
        int health = 0;
        MEVR_Vec3 at{};
        if (!SafeRead(p + g_bhHealthOff, &health, 4) || health <= 0 ||
            !SafeRead(p + g_offActorLocation, &at, sizeof(at)) || !FiniteVec(at)) continue;
        const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
        if (dx * dx + dy * dy + dz * dz <= range * range) return true;
    }
    return false;
}

// The game's own TdMOVE_Disarm.CanDoMove() for the enemy the game would target, without starting
// move 18. CanDoMove passes for a miss too (DisarmState 1, the snatch-fail animation); the weapon
// flashes - and only then is this a parry - when DisarmState is 2 or more.
static uintptr_t DisarmFindParryTarget(uintptr_t pawn, uint8_t* outState)
{
    *outState = 0;
    if (!g_playerCtl || g_combatFields[CDisarmState].offset < 0) return 0;
    float minimum = 0, maximum = 0, angle = 0;
    MEVR_Vec3 velocity{};
    int32_t rotation[3]{};
    if (!CombatReadField(g_playerCtl, CMinRange, &minimum, 4) ||
        !CombatReadField(g_playerCtl, CMaxRange, &maximum, 4) ||
        !CombatReadField(g_playerCtl, CMaxAngle, &angle, 4) ||
        !CombatReadField(pawn, CActorVelocity, &velocity, sizeof(velocity)) ||
        !SafeRead(pawn + g_offActorRotation, rotation, sizeof(rotation)) ||
        !FiniteVec(velocity) || !std::isfinite(minimum) || !std::isfinite(maximum) ||
        !std::isfinite(angle) || minimum < 0 || maximum < minimum)
        return 0;
    if (!DisarmEnemyWithin(pawn, maximum + 50.0f)) return 0;

    const float radians = 3.14159265358979323846f / 32768.0f;
    const float p = rotation[0] * radians, y = rotation[1] * radians;
    const float speed = velocity.x * cosf(p) * cosf(y) + velocity.y * cosf(p) * sinf(y) + velocity.z * sinf(p);
    struct Target { float distance, angle; uint32_t result; } target{};
    target.distance = (std::min)(maximum, (std::max)(minimum, (std::max)(0.0f, speed) * 0.4f));
    target.angle = angle;
    if (!CombatInvoke(g_playerCtl, CGetTarget, &target) || !LooksLikeRigObject(target.result, "TdPawn"))
        return 0;

    uintptr_t disarm = 0;
    char name[64]{};
    uint32_t previousTarget = 0;
    if (!ReadMoveClassName(pawn, 18, name, sizeof(name), &disarm) ||
        !LooksLikeRigObject(disarm, "TdMOVE_Disarm") ||
        !CombatReadField(g_playerCtl, CTarget, &previousTarget, 4) ||
        !WriteRigBytes(g_playerCtl + g_combatFields[CTarget].offset, &target.result, 4))
        return 0;
    bool allowed = false;
    const bool ok = CombatBoolCall(disarm, CCanDisarm, &allowed) && allowed;
    WriteRigBytes(g_playerCtl + g_combatFields[CTarget].offset, &previousTarget, 4);
    uint8_t state = 0;
    if (!ok || !CombatReadField(disarm, CDisarmState, &state, 1)) return 0;
    *outState = state;
    return state >= 2 ? (uintptr_t)target.result : 0;
}

// The player controller's state. Crouch, slide, melee and running all stay in PlayerWalking (only
// the pawn's move changes); every other state is grabbing, balance, ledge, wall-run, dying, or a
// scripted state such as Ropeburn, whose finale disarm is Y handled by the controller itself.
static bool DisarmControllerWalking(char* stateName, size_t cap)
{
    snprintf(stateName, cap, "unknown");
    uint32_t state[2]{};
    if (!g_playerCtl || !CombatInvoke(g_playerCtl, CState, state) || !NameOf(state[0], stateName, cap)) return false;
    return !strcmp(stateName, "PlayerWalking");
}

// Every way the 300-damage knockout could do nothing, checked before Y is taken from the game.
static bool DisarmTargetKnockable(uintptr_t target, const char** why)
{
    int health = 0;
    if (!SafeRead(target + g_bhHealthOff, &health, 4) || health <= 0) { *why = "it is already down"; return false; }
    const BhClassInfo* info = BhClassFor(target);
    if (!info || !info->enemy || !info->ok) { *why = "its TakeDamage could not be validated"; return false; }
    char cls[64]{};
    if (ReadClassName(target, cls, sizeof(cls)) && strstr(cls, "Tutorial")) {
        *why = "the tutorial bot (takes no damage; the tutorial counts the game's own disarm)"; return false;
    }
    uint32_t controller = 0;
    char ctlCls[64]{};
    if (g_bhPawnCtlOff >= 0 && SafeU32(target + g_bhPawnCtlOff, &controller) && controller >= 0x10000 &&
        ReadClassName(controller, ctlCls, sizeof(ctlCls)) &&
        (strstr(ctlCls, "Boss") || strstr(ctlCls, "Celeste") || strstr(ctlCls, "Tutorial") || strstr(ctlCls, "Dummy"))) {
        *why = "a boss or scripted AI (staged disarms)"; return false;
    }
    bool god = false;
    if (CombatBoolField(target, CGodMode, &god) && god) { *why = "AI god mode is on"; return false; }
    uint32_t mesh = 0;
    char mat[64]{};
    if (SafeU32(target + g_bhMesh3pOff, &mesh) && mesh >= 0x10000) {
        const uintptr_t m = BhPhysMaterial(mesh);
        if (m && ReadObjName(m, mat, sizeof(mat)) && !strcmp(mat, "PM_Character_Shield")) {
            *why = "a shield material at the neck (takes 0 damage)"; return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- the enemy's gun and head
enum { kDisarmReadOk, kDisarmReadDead, kDisarmReadFail };

static int DisarmReadEnemyTargets(uintptr_t enemy, MEVR_Vec3* outWeapon, MEVR_Vec3* outHead,
                                  uint32_t* outMesh, int* outHealth)
{
    if (!enemy || !BhMetadataReady()) return kDisarmReadFail;
    int health = 0;
    if (!SafeRead(enemy + g_bhHealthOff, &health, 4)) return kDisarmReadFail;
    if (health <= 0) return kDisarmReadDead;
    uint32_t mesh = 0;
    UE3Array32 bases{};
    float l2w[16]{};
    if (!SafeU32(enemy + g_bhMesh3pOff, &mesh) || mesh < 0x10000 ||
        !ReadUE3Array(mesh, g_bhSpaceBasesOff, 512, &bases) || bases.count <= 6 ||
        !SafeRead(mesh + g_bhLocalToWorldOff, l2w, sizeof(l2w)))
        return kDisarmReadFail;
    static float mats[160 * 16];
    const int n = bases.count < 160 ? bases.count : 160;
    if (!SafeRead(bases.data, mats, (size_t)n * 64)) return kDisarmReadFail;
    auto bone = [&](int i) -> MEVR_Vec3 {
        const float* m = mats + i * 16;
        const float x = m[12], y = m[13], z = m[14];
        return { x * l2w[0] + y * l2w[4] + z * l2w[8] + l2w[12],
                 x * l2w[1] + y * l2w[5] + z * l2w[9] + l2w[13],
                 x * l2w[2] + y * l2w[6] + z * l2w[10] + l2w[14] };
    };
    MEVR_Vec3 head{}, weapon{};
    static int loggedCount = -1;
    if (n >= 86 && n <= 110) {
        // The standard enemy rig (checked on the 88-bone SK_TKY_Cop_SWAT_Sniper): 6 Head,
        // 55 RightWeapon, 54 RightHand.
        head = bone(6);
        weapon = bone(55);
        if (!FiniteVec(weapon)) weapon = bone(54);
        if (loggedCount != n) {
            loggedCount = n;
            Log("[disarm] enemy rig has %d bones: head = bone 6, gun = bone 55 (RightWeapon)", n);
        }
    } else {
        // Another rig: the highest bone is the head; the bone farthest in front of the enemy,
        // above its origin less a margin, is the gun or the hands on it.
        MEVR_Vec3 at{};
        int32_t rot[3]{};
        if (!SafeRead(enemy + g_offActorLocation, &at, sizeof(at)) ||
            !SafeRead(enemy + g_offActorRotation, rot, sizeof(rot))) return kDisarmReadFail;
        const float yaw = rot[1] * (3.14159265358979323846f / 32768.0f);
        const float fx = cosf(yaw), fy = sinf(yaw);
        float bestUp = -1e9f, bestFwd = -1e9f;
        for (int i = 1; i < n; ++i) {
            const MEVR_Vec3 w = bone(i);
            if (!FiniteVec(w)) continue;
            if (w.z > bestUp) { bestUp = w.z; head = w; }
            const float fwd = (w.x - at.x) * fx + (w.y - at.y) * fy;
            if (w.z > at.z - 20.0f && fwd > bestFwd) { bestFwd = fwd; weapon = w; }
        }
        if (loggedCount != n) {
            loggedCount = n;
            Log("[disarm] enemy rig has %d bones (not the standard rig): head = highest bone, gun = frontmost bone", n);
        }
        if (bestUp < -1e8f || bestFwd < -1e8f) return kDisarmReadFail;
    }
    if (!FiniteVec(head) || !FiniteVec(weapon)) return kDisarmReadFail;
    *outWeapon = weapon;
    *outHead = head;
    if (outMesh) *outMesh = mesh;
    if (outHealth) *outHealth = health;
    return kDisarmReadOk;
}

// ---------------------------------------------------------------- the finish
// The parameter each called function takes, checked once by name and offset.
static bool DisarmCallsValid()
{
    static int checked = -1;
    if (checked < 0) {
        const uintptr_t set = g_combatFunctions[CSetCurrentWeapon].fn, attach = g_combatFunctions[CAttachToHand].fn,
                        clear = g_combatFunctions[CRemoveInvuln].fn;
        const int a = set ? BhParamOffset(set, "DesiredWeapon") : -1;
        const int b = attach ? BhParamOffset(attach, "WeaponToAttach") : -1;
        const int c = clear ? BhParamOffset(clear, "Identifier") : -1;
        checked = g_disarmFnTakeWeapon && g_disarmMovePawnOff >= 0 && g_disarmMoveWepOff >= 0 &&
                  a == 0 && b == 0 && c == 0 && g_disarmBotMeleeNameOk ? 1 : 0;
        Log("[disarm] finish calls: SetCurrentWeapon(DesiredWeapon +%d) AttachWeaponToHand(WeaponToAttach +%d)"
            " RemoveAllInvulnerableTo(Identifier +%d) TakeWeapon %p 'botMelee' %s -> %s", a, b, c,
            (void*)g_disarmFnTakeWeapon, g_disarmBotMeleeNameOk ? "found" : "MISSING",
            checked ? "usable" : "UNUSABLE: the gun will come from the enemy's drop instead");
    }
    return checked == 1;
}

// TdMOVE_Disarm's own hand-over, done outside the move: TakeDisarmedPawnsWeapon creates the gun
// (with the game's disarm ammo, MainWeaponAmmo_Disarmed) and switches the arm animations; the
// move's StopMove would then equip it and attach it to the hand. StopMove skips the attach for the
// two shotguns only because the move's OnTimer already attached them mid-animation
// (TdMOVE_Disarm.OnTimer, 0.8 / 1.4 s); outside the move nothing else does, so every gun is attached.
// SetCurrentWeapon, then AttachWeaponToHand.
static bool DisarmEquip(uintptr_t pawn, uint32_t weapon, const char* cls, int hand, bool* equipped, bool* attached)
{
    *equipped = *attached = false;
    uint32_t inventory = 0;
    if (!CombatReadField(pawn, CInvManager, &inventory, 4) || inventory < 0x10000) return false;
    g_combatPendingPickupHand = hand;            // the gun lands in the hand that grabbed it
    g_combatPendingPickupFrame = g_frames;
    struct { uint32_t weapon; uint32_t pad[7]; } parms{ weapon, {} };
    *equipped = CombatInvoke(inventory, CSetCurrentWeapon, &parms);
    parms = { weapon, {} };
    *attached = CombatInvoke(pawn, CAttachToHand, &parms);
    uint32_t holding = 0;
    SafeU32(pawn + g_offWeapon, &holding);
    return holding == weapon;
}

// Called every frame: retries an equip the hand-over could not complete at once.
static void DisarmEquipRetryTick(uintptr_t pawn, uint32_t world, uint32_t holding)
{
    DisarmEquipRetry& r = g_disarmEquip;
    if (!r.weapon) return;
    char cls[64]{};
    const char* stop = nullptr;
    if (holding == r.weapon) stop = "now held";
    else if (holding) stop = "the player is holding another weapon";
    else if (pawn != r.pawn || world != r.world) stop = "the pawn or world changed";
    else if (!ReadClassName(r.weapon, cls, sizeof(cls)) || strcmp(cls, r.cls)) stop = "the gun object is gone";
    else if (r.framesLeft-- <= 0) stop = "GAVE UP - the gun is in the inventory but not in hand";
    if (stop) {
        Log("[disarm] equip retry for %s %p: %s", r.cls, (void*)(uintptr_t)r.weapon, stop);
        r = DisarmEquipRetry{};
        return;
    }
    bool equipped = false, attached = false;
    DisarmEquip(pawn, r.weapon, r.cls, r.hand, &equipped, &attached);
}

// Returns the gun TakeDisarmedPawnsWeapon created (0 if none); *held says whether the player has
// it in hand. *hadGun: the enemy held a real gun (not a taser), so a floor pickup makes sense.
static uint32_t DisarmHandOverWeapon(uintptr_t pawn, uint32_t world, uintptr_t enemy, int hand, bool* held,
                                     bool* hadGun, const char** why)
{
    *held = false;
    *hadGun = false;
    uint32_t enemyWeapon = 0;
    char enemyWeaponCls[64]{};
    if (g_offWeapon < 0 || !SafeU32(enemy + g_offWeapon, &enemyWeapon) || enemyWeapon < 0x10000 ||
        !ReadClassName(enemyWeapon, enemyWeaponCls, sizeof(enemyWeaponCls))) { *why = "the enemy holds no gun"; return 0; }
    if (strstr(enemyWeaponCls, "Taser")) { *why = "a taser (the game's own disarm gives none)"; return 0; }
    *hadGun = true;
    if (!DisarmCallsValid()) { *why = "the hand-over calls are unavailable"; return 0; }
    uintptr_t move = 0;
    char moveName[64]{};
    if (!ReadMoveClassName(pawn, 18, moveName, sizeof(moveName), &move) || !LooksLikeRigObject(move, "TdMOVE_Disarm")) {
        *why = "no TdMOVE_Disarm on the player"; return 0;
    }
    uint32_t previousPawn = 0, previousWeapon = 0;
    SafeU32(move + g_disarmMovePawnOff, &previousPawn);
    SafeU32(move + g_disarmMoveWepOff, &previousWeapon);
    const uint32_t target = (uint32_t)enemy;
    if (!WriteRigBytes(move + g_disarmMovePawnOff, &target, 4)) { *why = "could not set DisarmedPawn"; return 0; }
    uint8_t none[32]{};
    const bool called = CombatCall(move, g_disarmFnTakeWeapon, none);
    uint32_t created = 0;
    SafeU32(move + g_disarmMoveWepOff, &created);
    WriteRigBytes(move + g_disarmMoveWepOff, &previousWeapon, 4);
    WriteRigBytes(move + g_disarmMovePawnOff, &previousPawn, 4);
    if (!called || created < 0x10000 || created == previousWeapon) { *why = "TakeDisarmedPawnsWeapon made no gun"; return 0; }

    char cls[64]{};
    ReadClassName(created, cls, sizeof(cls));
    bool equipped = false, attached = false;
    *held = DisarmEquip(pawn, created, cls, hand, &equipped, &attached);
    uint32_t holding = 0;
    SafeU32(pawn + g_offWeapon, &holding);
    Log("[disarm] hand-over: %s %p created for the %s hand (SetCurrentWeapon %s, AttachWeaponToHand %s) - player now holds %p%s",
        cls, (void*)(uintptr_t)created, hand == 0 ? "LEFT" : "RIGHT", equipped ? "ok" : "FAILED",
        attached ? "ok" : "FAILED", (void*)(uintptr_t)holding,
        *held ? "" : " - not in hand yet, retrying for 10 frames");
    if (!*held) {
        g_disarmEquip = DisarmEquipRetry{};
        g_disarmEquip.weapon = created;
        strncpy_s(g_disarmEquip.cls, cls, _TRUNCATE);
        g_disarmEquip.pawn = pawn;
        g_disarmEquip.world = world;
        g_disarmEquip.hand = hand;
        g_disarmEquip.framesLeft = 10;
        *why = "created; equip pending";
    }
    return created;
}

static void DisarmFinish(uintptr_t pawn, uint32_t world, uintptr_t target, int gunHand, bool automatic,
                         MEVR_Vec3 head, MEVR_Vec3 pawnLoc, uint32_t mesh, int healthBefore)
{
    DisarmUnfreezeAll(pawn, world);
    // The enemy is mid-attack: its melee move made it immune to melee damage ('botMelee').
    bool cleared = false;
    if (DisarmCallsValid()) {
        struct { uint32_t name, number; uint32_t pad[6]; } parms{ g_disarmBotMeleeName, 0, {} };
        cleared = CombatInvoke(target, CRemoveInvuln, &parms);
    }
    bool held = false, hadGun = false;
    const char* why = "";
    const uint32_t created = DisarmHandOverWeapon(pawn, world, target, gunHand, &held, &hadGun, &why);
    const bool handed = created != 0;
    if (handed && g_dropAmmoOff >= 0) {
        // The gun exists in the player's inventory now (in hand or not yet): the enemy must not
        // drop another one when it goes down.
        const int32_t zero = 0;
        WriteRigBytes(target + g_dropAmmoOff, &zero, 4);
        g_disarmNoDropPawn = target;
        g_disarmNoDropUntilMs = NowMs() + 5000.0;
    }
    int after = healthBefore;
    bool delivered = false;
    const BhClassInfo* info = BhClassFor(target);
    if (info && info->ok) {
        BhEnemy e{};
        e.pawn = target; e.mesh = mesh; e.info = info; e.health = healthBefore;
        const MEVR_Vec3 dir{ head.x - pawnLoc.x, head.y - pawnLoc.y, 20.0f };
        delivered = BhDeliver(e, head, dir, g_bhDmgMelee, 300.0f, &after);
    }
    Log("*** [disarm] FINISH%s on %p: immunity cleared %s, gun %s%s%s, knockout %s, health %d -> %d",
        automatic ? " (automatic, time limit)" : "", (void*)target, cleared ? "yes" : "NO",
        held ? "taken" : handed ? "created (equip retrying" : "not taken (", held ? "" : handed ? "" : why,
        held ? "" : ")", delivered ? "delivered" : "CALL FAILED", healthBefore, after);
    if (after > 0) {
        // Should not happen: every known cause is filtered before Y is taken from the game.
        Log("*** [disarm] ENEMY SURVIVED THE KNOCKOUT (%p, health %d) - telling its AI it was disarmed", (void*)target, after);
        if (g_disarmFnOnDisarmed) { uint8_t none[32]{}; CombatCall(target, g_disarmFnOnDisarmed, none); }
    }
    if (!handed && hadGun) {
        // No gun was created: the enemy drops its real gun as usual; pick it up into the grabbing
        // hand. Not for a taser or an unarmed enemy - that would grab whatever lies nearby.
        g_disarmAutoPickupHand = gunHand;
        g_disarmAutoPickupUntilMs = NowMs() + 700.0;
    }
}

#include "disarm_takedown.inl"

// ---------------------------------------------------------------- per frame (game thread)
static void DisarmChoreoGameplayTick(uintptr_t pawn, uint32_t weapon)
{
    const double now = NowMs();
    float dtReal = (g_disarmLastTickMs > 0.0) ? (float)((now - g_disarmLastTickMs) * 0.001) : 0.011f;
    g_disarmLastTickMs = now;
    if (!std::isfinite(dtReal) || dtReal <= 0.0f || dtReal > 0.25f) dtReal = 0.011f;

    // Fallback after a finish that could not hand the gun over: pick up the enemy's dropped gun.
    if (g_disarmAutoPickupHand >= 0) {
        if (weapon || now > g_disarmAutoPickupUntilMs) {
            g_disarmAutoPickupHand = -1;
        } else {
            uint8_t st = 255; uintptr_t mv = 0;
            if (CombatCanUseY(pawn, &st, &mv)) CombatTryPickup(pawn, g_disarmAutoPickupHand, mv);
        }
    }

    const uint32_t world = DisarmWorldOf(pawn);
    DisarmEquipRetryTick(pawn, world, weapon);
    TakedownKoTick(pawn, world);
    TdSoundScanKick(world);
    // The VR takedown (disarm_takedown.inl) owns Y and the enemy while it runs.
    if (TakedownActive()) {
        InterlockedExchange(&g_disarmCanParry, 0);
        InterlockedExchange(&g_disarmStartRequest, 0);
        TakedownTick(pawn, weapon, world, dtReal);
        return;
    }
    const bool active = g_disarmChoreoState.phase != mevr::DisarmPhase::Idle;
    if (active) {
        int health = 1;
        const bool healthOk = g_bhHealthOff >= 0 && SafeRead(pawn + g_bhHealthOff, &health, 4);
        const char* why = nullptr;
        if (pawn != g_disarmSessionPawn) why = "the player pawn changed (death or reload)";
        else if (!world || world != g_disarmSessionWorld) why = "the world changed";
        else if (healthOk && health <= 0) why = "the player died";
        else if (!g_disarmChoreo || !g_motionHands || g_cutsceneActive || !CurrentViewTargetIsPawn(pawn))
            why = "the disarm became unavailable (setting, cutscene or view change)";
        if (why) {
            DisarmEndSession(pawn, world, why, true);
            InterlockedExchange(&g_disarmCanParry, 0);
            InterlockedExchange(&g_disarmStartRequest, 0);
            return;
        }
        // Headset out of focus (dashboard, proximity sensor): hold everything as it is.
        if (g_xrState != XR_SESSION_STATE_FOCUSED) { InterlockedExchange(&g_disarmStartRequest, 0); return; }
    }

    // 2026-12-02 headset test: twice his attack landed (the player stumbled, -50 health) and a Y
    // press from the end of the flash still started the takedown. Once he has hit the player, the
    // disarm is lost, as in flat: Y does nothing while the player stumbles or for 0.6 s after damage.
    static int s_lastHp = 0;
    static double s_hitMs = -1e9;
    bool playerHit = false;
    {
        int hp = 0;
        if (g_bhHealthOff >= 0 && SafeRead(pawn + g_bhHealthOff, &hp, 4)) {
            if (hp < s_lastHp) s_hitMs = now;
            s_lastHp = hp;
        }
        uint8_t mv = 0;
        playerHit = now - s_hitMs < 600.0 || (g_offMoveState >= 0 && SafeRead(pawn + g_offMoveState, &mv, 1) && mv == 35);
    }

    if (!active) {
        uintptr_t candidate = 0;
        bool late = false;
        const bool eligible = g_disarmChoreo && g_motionHands && !g_cutsceneActive &&
                              g_xrState == XR_SESSION_STATE_FOCUSED && CurrentViewTargetIsPawn(pawn);
        if (eligible && weapon == 0 && BhMetadataReady()) {
            uint8_t state = 0;
            const uintptr_t t = DisarmFindParryTarget(pawn, &state);
            const char* why = nullptr;
            char ctlState[64];
            if (t && !DisarmControllerWalking(ctlState, sizeof(ctlState))) {
                static char lastState[64] = "";
                if (strcmp(lastState, ctlState)) {
                    strncpy_s(lastState, ctlState, _TRUNCATE);
                    Log("[disarm] flashing disarm passed to the game: the player controller is in state %s,"
                        " not PlayerWalking", ctlState);
                }
            } else if (t && playerHit) {
                late = true;   // his attack landed first
            } else if (t && TdPlayerGrabbing(pawn)) {
                late = true;   // the game's own grab is already playing: no VR disarm on top of it
            } else if (t && TdRedFlashOver(pawn, t)) {
                late = true;
                static uintptr_t lastLate = 0;
                if (t != lastLate) {
                    lastLate = t;
                    Log("[disarm] %p: Y ignored until his next attack - its red flash is over (he is recovering)", (void*)t);
                }
            } else if (t && DisarmTargetKnockable(t, &why)) candidate = t;
            else if (t) {
                static uintptr_t lastRouted = 0;
                if (t != lastRouted) {
                    lastRouted = t;
                    Log("[disarm] %p: Y stays with the game's own disarm - %s", (void*)t, why);
                }
            }
        }
        // A press made on the flash's last frame reaches this tick after the candidate is gone:
        // it still belongs to the enemy that was flashing a moment ago.
        static uintptr_t s_recent = 0;
        static double s_recentMs = 0.0;
        if (candidate) { s_recent = candidate; s_recentMs = now; }
        if (playerHit) s_recent = 0;
        g_disarmParryCandidate = candidate ? candidate : (now - s_recentMs < 150.0 ? s_recent : 0);
        InterlockedExchange(&g_disarmCanParry, candidate ? 1 : late ? 2 : 0);
    } else {
        InterlockedExchange(&g_disarmCanParry, 0);
    }

    const bool startReq = InterlockedExchange(&g_disarmStartRequest, 0) != 0;
    if (!active && !startReq) return;
    if (!active && playerHit) {
        Log("[disarm] Y dropped: his attack hit the player first (the disarm is lost, as in flat)");
        return;
    }

    const uintptr_t target = active ? g_disarmChoreoState.targetPawn : g_disarmParryCandidate;
    MEVR_Vec3 wepWorld{}, headWorld{};
    uint32_t enemyMesh = 0;
    int enemyHp = 0;
    const int read = target ? DisarmReadEnemyTargets(target, &wepWorld, &headWorld, &enemyMesh, &enemyHp) : kDisarmReadFail;
    if (!active && read != kDisarmReadOk) {
        // 2026-12-02: dropped, not handed to the game, whose own grab is what the player must
        // never get from a press meant for the VR disarm.
        Log("[disarm] Y could not start the VR disarm (%s) - press dropped",
            !target ? "the window closed" : read == kDisarmReadDead ? "the enemy is down" : "the enemy could not be read");
        return;
    }
    if (!active && startReq && TakedownTryStart(pawn, world, target, dtReal)) return;
    // A failed read (an array reallocating, a stale frame) is not a reason to cancel: use the last
    // good positions for up to ~0.5 s. A dead enemy ends it at once.
    bool enemyOk = read == kDisarmReadOk;
    if (enemyOk) {
        g_disarmReadFailFrames = 0;
        g_disarmLastWep = wepWorld; g_disarmLastHead = headWorld; g_disarmLastMesh = enemyMesh; g_disarmLastHp = enemyHp;
    } else if (read == kDisarmReadFail && ++g_disarmReadFailFrames <= 45) {
        enemyOk = true;
        wepWorld = g_disarmLastWep; headWorld = g_disarmLastHead; enemyMesh = g_disarmLastMesh; enemyHp = g_disarmLastHp;
    }

    const float uuPerCm = (g_worldScale > 1.0f) ? (g_worldScale / 100.0f) : 1.0f;
    P13PoseSnapshot pose{};
    const bool poseOk = ReadP13PoseSnapshot(&pose) && pose.presentFrame > 0 &&
                        g_frames - pose.presentFrame >= 0 && g_frames - pose.presentFrame <= 3;
    if (poseOk) LateReanchorP13Pose(pawn, &pose);
    MEVR_Vec3 pawnLoc{};
    SafeRead(pawn + g_offActorLocation, &pawnLoc, sizeof(pawnLoc));

    mevr::DisarmChoreoInput in{};
    in.startRequest = !active && startReq;
    in.targetPawn = target;
    in.targetAlive = enemyOk;
    in.weaponPos = { wepWorld.x / uuPerCm, wepWorld.y / uuPerCm, wepWorld.z / uuPerCm };
    in.headPos   = { headWorld.x / uuPerCm, headWorld.y / uuPerCm, headWorld.z / uuPerCm };
    in.playerPos = { pawnLoc.x / uuPerCm, pawnLoc.y / uuPerCm, (pawnLoc.z + 70.0f * uuPerCm) / uuPerCm };
    in.hitSeq = g_bhHitSeq;
    in.lastHitHand = g_bhLastHitHand;
    in.lastHitOnTarget = g_bhLastHitPawn == target;
    in.dtReal = dtReal;
    if (poseOk) {
        const P13HandPoseSnapshot* hp[2] = { &pose.left, &pose.right };
        for (int h = 0; h < 2; ++h) {
            MEVR_Vec3 mh{}, mk{};
            if (CombatTraceReadMesh1pHand(h, &mh, &mk)) {
                in.handValid[h] = true;
                in.handPos[h] = { mh.x / uuPerCm, mh.y / uuPerCm, mh.z / uuPerCm };
            } else if (hp[h]->active && hp[h]->worldValid && FiniteVec(hp[h]->worldPosition)) {
                in.handValid[h] = true;
                in.handPos[h] = { hp[h]->worldPosition.x / uuPerCm, hp[h]->worldPosition.y / uuPerCm,
                                  hp[h]->worldPosition.z / uuPerCm };
            }
            in.handGrip[h] = g_gripValue[h];
            in.handSpeedMs[h] = g_disarmHandSpeed[h];
        }
    }

    const mevr::DisarmChoreoOutput out = g_disarmChoreoState.update(in, g_disarmChoreoCfg);
    if (out.controlTimeScale && !out.justEnded) SetWorldTimeDilation(out.timeScale, g_disarmChoreoCfg.waitScale);
    for (int h = 0; h < 2; ++h)
        if (out.haptic[h]) InterlockedExchange(&g_disarmHapticRequest[h], 1);

    if (out.justStarted) {
        g_disarmSessionPawn = pawn;
        g_disarmSessionWorld = world;
        g_disarmLastLogMs = now;
        InterlockedExchange(&g_disarmActive, 1);
        DisarmFreezeTarget(target, pawn, world);
        Log("*** [disarm] Beat 1: parry on %p (health %d) - world %.2fx, enemy pawn/AI/weapon frozen %d/%d/%d - grab the gun",
            (void*)target, enemyHp, (double)out.timeScale, g_disarmFrozen[0].obj ? 1 : 0,
            g_disarmFrozen[1].obj ? 1 : 0, g_disarmFrozen[2].obj ? 1 : 0);
    }
    if (out.justLatched)
        Log("*** [disarm] Beat 2: gun gripped with the %s hand - punch with the other hand, or pull the gun free",
            out.gunHand == 0 ? "LEFT" : "RIGHT");
    if (out.cueActive) {
        const bool handNear = out.handNearTarget[0] || out.handNearTarget[1];
        DisarmChoreoPublishCues(out.phase, wepWorld, headWorld, pawnLoc, uuPerCm, handNear);
    }
    if (out.justEnded) {
        if (out.triggerFinish)
            DisarmFinish(pawn, world, target, out.gunHand, out.autoFinished, headWorld, pawnLoc, enemyMesh, enemyHp);
        const char* why = out.triggerFinish ? nullptr
            : read == kDisarmReadDead ? "the enemy went down during the disarm"
            : !enemyOk ? "the enemy could not be read for 0.5 s"
            : "the player walked away";
        DisarmEndSession(pawn, world, why, true);
    } else if (out.phase != mevr::DisarmPhase::Idle && now - g_disarmLastLogMs >= 1000.0) {
        g_disarmLastLogMs = now;
        Log("[disarm] phase=%s world %.2fx gunHand=%d",
            out.phase == mevr::DisarmPhase::GrabGun ? "GrabGun" : "StrikeOrRip", (double)out.timeScale, out.gunHand);
    }
}
