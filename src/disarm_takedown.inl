// VR takedown, game layer (2026-12-02). The rules: disarm_takedown.h (tools/test-disarm-takedown.ps1,
// ported in tools/sim/takedown_sim.py); the design: docs/VR_DISARM_TAKEDOWN_2026-12-01.md.
// Included by disarm_choreo.inl before its per-frame tick, whose parry detection, hand-over and
// time helpers it reuses.
//
// Y on a flashing enemy starts the takedown instead of the shipped grab-and-punch disarm when all
// of these hold (otherwise the shipped VR disarm runs, as before):
//   - DisarmTakedown is on and every field and function below was found and validated;
//   - his move 36 is exactly TdMove_DisarmedBot (bosses, tutorial bots and scripted AI keep theirs);
//   - the animation the engine would play (the LAST anim set on his mesh that holds it, as
//     SkeletalMeshComponent's lookup does) has a table in kTdVariants;
//   - his bones resolve by name, and there is room behind him (the body gap may push him back).
//
// What it does: his controller enters CannedMove and his pawn move 36 (StartCannedMove(36)), he
// faces the player (SetLookAtDirection) and plays his half of the game's own disarm
// (PlayDisarmStart). The sequencer paces him through CustomTimeDilation (pawn, AI, weapon) while the
// world runs slowed; he is slid toward the player by writing his Location (move 36 turns his
// collision off; a world trace stops the slide at walls). At the hand-over marker the player gets
// the gun (TdMOVE_Disarm's own TakeDisarmedPawnsWeapon, as the shipped finish) and his is detached.
// At the end of his animation the game's own OnCustomAnimEnd kills him (TdDmgType_MeleeDisarm); if
// he is still alive 0.6 s later the shipped 300-damage knockout runs as a backup.
//
// Unverified until the headset test, and logged so the first run settles them:
//   - CustomTimeDilation above 1 (he runs at real speed while the world is at 0.25x, so his
//     dilation is about 4): the anim time he actually advances is measured against what was asked;
//     under 60% switches to pacing his animation node's Rate instead, for the rest of the session.
//   - his mesh following a direct Location write (ForceUpdateComponents is called after it).

#include "disarm_takedown.h"

// ---------------------------------------------------------------- metadata (background thread)
enum TdBone { TdHips, TdSpine, TdSpine1, TdSpine2, TdNeck, TdHead, TdLShoulder, TdRShoulder,
              TdLUpLeg, TdLLeg, TdLFoot, TdRUpLeg, TdRLeg, TdRFoot, TdRForeArm, TdRWeapon, TdBoneCount };
static const char* const kTdBoneNames[TdBoneCount] = {
    "Hips", "Spine", "Spine1", "Spine2", "Neck", "Head", "LeftShoulder", "RightShoulder",
    "LeftUpLeg", "LeftLeg", "LeftFoot", "RightUpLeg", "RightLeg", "RightFoot", "RightForeArm", "RightWeapon" };
// TdInput.nearPos: torso and head bones above 90 cm, leg bones above 110 cm (see the header).
static const int kTdNearBones[] = { TdHips, TdSpine, TdSpine1, TdSpine2, TdNeck, TdHead, TdLShoulder, TdRShoulder };
static const int kTdLegBones[]  = { TdLUpLeg, TdLLeg, TdLFoot, TdRUpLeg, TdRLeg, TdRFoot };
enum { TdAnimFwd, TdAnimFwd3, TdAnimBack, TdAnimCount };
static const char* const kTdAnimNames[TdAnimCount] = { "SnatchFwd", "SnatchFwd3", "SnatchBack" };

struct TdOffsets {
    int accel = -1, moveState = -1, curNode = -1, seqTime = -1, seqRate = -1, seqAnim = -1,
        animSets = -1, setSeqs = -1, seqName = -1, wepMesh3p = -1,
        meleeStage = -1, notifies = -1;   // optional: the red-flash gate, the flat disarm's sounds
};
static TdOffsets g_tdOff{};
static uintptr_t g_tdFnStartCanned = 0, g_tdFnPlayStart = 0, g_tdFnLookAt = 0, g_tdFnAbort = 0,
                 g_tdFnDetach = 0, g_tdFnMatchBone = 0, g_tdFnForceUpdate = 0;
static uint32_t g_tdBoneName[TdBoneCount]{}, g_tdAnimName[TdAnimCount]{};
static bool g_tdReady = false;
static char g_tdNotReady[160] = "metadata not run";

// A native function with an index (native(N)) is not run by this game's ProcessEvent
// (combat_native.inl); only script functions and unindexed natives can be called.
static bool TdCallable(uintptr_t fn, const char** why)
{
    if (!fn) { *why = "not found"; return false; }
    uint32_t flags = 0; uint16_t index = 0;
    if (g_funcOffsetCached != 0xAC || !SafeU32(fn + 0x90, &flags) || !SafeRead(fn + 0x94, &index, 2)) {
        *why = "function layout unknown"; return false;
    }
    if ((flags & 0x400) && index != 0) { *why = "an indexed native"; return false; }
    return true;
}

static void TakedownMetadata()
{
    DetachedPropRequest fields[] = {
        {"Actor", "Acceleration", "StructProperty", &g_tdOff.accel},
        {"TdPawn", "MovementState", "ByteProperty", &g_tdOff.moveState},
        {"TdMove", "CurrentCustomAnimNode", "ObjectProperty", &g_tdOff.curNode},
        {"AnimNodeSequence", "CurrentTime", "FloatProperty", &g_tdOff.seqTime},
        {"AnimNodeSequence", "Rate", "FloatProperty", &g_tdOff.seqRate},
        {"AnimNodeSequence", "AnimSeq", "ObjectProperty", &g_tdOff.seqAnim},
        {"SkeletalMeshComponent", "AnimSets", "ArrayProperty", &g_tdOff.animSets},
        {"AnimSet", "Sequences", "ArrayProperty", &g_tdOff.setSeqs},
        {"AnimSequence", "SequenceName", "NameProperty", &g_tdOff.seqName},
        {"TdWeapon", "Mesh3p", "ComponentProperty", &g_tdOff.wepMesh3p},
        {"TdMove_BotMelee", "MeleeStage", "ByteProperty", &g_tdOff.meleeStage},
        {"AnimSequence", "Notifies", "ArrayProperty", &g_tdOff.notifies},
    };
    LookupDetachedPropsBatch(fields, (int)(sizeof(fields) / sizeof(fields[0])));
    g_tdFnStartCanned = PkFindFunction("StartCannedMove", "TdAIController");
    g_tdFnPlayStart   = PkFindFunction("PlayDisarmStart", "TdMove_Disarmed");
    g_tdFnLookAt      = PkFindFunction("SetLookAtDirection", "TdMove_Disarmed");
    g_tdFnAbort       = PkFindFunction("AbortDisarm", "TdMove_Disarmed");
    g_tdFnDetach      = PkFindFunction("DetachWeaponFromHand", "TdPawn");
    g_tdFnMatchBone   = PkFindFunction("MatchRefBone", "SkeletalMeshComponent");
    g_tdFnForceUpdate = PkFindFunction("ForceUpdateComponents", "Actor");
    bool names = true;
    for (int i = 0; i < TdBoneCount; ++i) names = BhFindNameIndex(kTdBoneNames[i], &g_tdBoneName[i]) && names;
    for (int i = 0; i < TdAnimCount; ++i) names = BhFindNameIndex(kTdAnimNames[i], &g_tdAnimName[i]) && names;

    // Whether the two natives can be called is checked at the first Y (TdNativesCallable), once the
    // function layout is known for certain.
    const bool matchOk = CombatParameter(g_tdFnMatchBone, "BoneName", "NameProperty", 0) &&
        CombatParameter(g_tdFnMatchBone, "ReturnValue", "IntProperty", 8);
    const bool forceOk = CombatParameter(g_tdFnForceUpdate, "bCollisionUpdate", "BoolProperty", 0) &&
        CombatParameter(g_tdFnForceUpdate, "bTransformOnly", "BoolProperty", 4);
    const bool cannedOk = CombatParameter(g_tdFnStartCanned, "Move", "IntProperty", 0) &&
        CombatParameter(g_tdFnStartCanned, "ReturnValue", "BoolProperty", 4);
    const bool playOk = CombatParameter(g_tdFnPlayStart, "DisarmAnim", "NameProperty", 0) &&
        CombatParameter(g_tdFnPlayStart, "bUseRootMotion", "BoolProperty", 8) &&
        CombatParameter(g_tdFnPlayStart, "bUseRootRotation", "BoolProperty", 12);
    if (g_tdFnLookAt && !CombatParameter(g_tdFnLookAt, "LookAtDirection", "StructProperty", 0)) g_tdFnLookAt = 0;
    if (g_tdFnDetach && !CombatParameter(g_tdFnDetach, "WeaponToDetach", "ObjectProperty", 0)) g_tdFnDetach = 0;

    const char* missing = nullptr;
    if (g_tdOff.accel < 0 || g_tdOff.moveState < 0 || g_tdOff.curNode < 0 || g_tdOff.seqTime < 0 ||
        g_tdOff.seqAnim < 0 || g_tdOff.animSets < 0 || g_tdOff.setSeqs < 0 || g_tdOff.seqName < 0) missing = "a field";
    else if (g_bhCustomTimeDilOff < 0 || g_bhPawnCtlOff < 0) missing = "CustomTimeDilation / Controller";
    else if (!cannedOk) missing = "StartCannedMove(int Move)";
    else if (!playOk) missing = "PlayDisarmStart(name, bool, bool)";
    else if (!matchOk) missing = "MatchRefBone (bones by name)";
    else if (!forceOk) missing = "ForceUpdateComponents (moving him)";
    else if (!names) missing = "a bone or animation name";
    g_tdReady = missing == nullptr;
    snprintf(g_tdNotReady, sizeof(g_tdNotReady), "%s", missing ? missing : "");
    Log("[takedown] metadata: Acceleration=%d MovementState=%d CurrentCustomAnimNode=%d CurrentTime=%d Rate=%d AnimSeq=%d"
        " AnimSets=%d Sequences=%d SequenceName=%d TdWeapon.Mesh3p=%d | StartCannedMove %p %s, PlayDisarmStart %p %s,"
        " SetLookAtDirection %p, AbortDisarm %p, DetachWeaponFromHand %p, MatchRefBone %p %s, ForceUpdateComponents %p %s,"
        " names %s -> %s%s",
        g_tdOff.accel, g_tdOff.moveState, g_tdOff.curNode, g_tdOff.seqTime, g_tdOff.seqRate, g_tdOff.seqAnim,
        g_tdOff.animSets, g_tdOff.setSeqs, g_tdOff.seqName, g_tdOff.wepMesh3p,
        (void*)g_tdFnStartCanned, cannedOk ? "ok" : "BAD", (void*)g_tdFnPlayStart, playOk ? "ok" : "BAD",
        (void*)g_tdFnLookAt, (void*)g_tdFnAbort, (void*)g_tdFnDetach,
        (void*)g_tdFnMatchBone, matchOk ? "ok" : "BAD", (void*)g_tdFnForceUpdate, forceOk ? "ok" : "BAD",
        names ? "found" : "MISSING", g_tdReady ? "READY" : "DISABLED, missing ", g_tdNotReady);
    Log("[takedown] red-flash gate: TdMove_BotMelee.MeleeStage=%d%s | flat disarm sounds: AnimSequence.Notifies=%d,"
        " Weapon.WeaponPlaySound %p", g_tdOff.meleeStage, g_tdOff.meleeStage < 0 ? " (MISSING: Y works through his whole attack)" : "",
        g_tdOff.notifies, (void*)g_gunWeaponPlaySoundFn);
}

// Game thread, once: MatchRefBone and ForceUpdateComponents must be natives without an index.
static bool TdNativesCallable()
{
    static int ok = -1;
    if (ok < 0) {
        const char *a = "", *b = "";
        const bool m = TdCallable(g_tdFnMatchBone, &a), f = TdCallable(g_tdFnForceUpdate, &b);
        ok = m && f ? 1 : 0;
        if (!m) snprintf(g_tdNotReady, sizeof(g_tdNotReady), "MatchRefBone is %s", a);
        else if (!f) snprintf(g_tdNotReady, sizeof(g_tdNotReady), "ForceUpdateComponents is %s", b);
        Log("[takedown] MatchRefBone %s, ForceUpdateComponents %s -> %s", m ? "callable" : a, f ? "callable" : b,
            ok ? "the takedown can run" : "DISABLED");
    }
    return ok == 1;
}

// ---------------------------------------------------------------- Y gates (game thread)
// 2026-12-02 headset test: Y must count only while his weapon flashes red. The game's own check
// (TdAIController.QueryDisarmState) also says yes for the rest of his melee move, after the flash:
// the flash is WeaponLOINotifyON from TdMove_BotMelee.OnTimer (at DisarmWindow) for the time left
// of the FIRST attack animation; MeleeStage turns 1 when that animation ends and the recovery plays.
static bool TdRedFlashOver(uintptr_t player, uintptr_t enemy)
{
    if (g_tdOff.meleeStage < 0 || g_tdOff.moveState < 0) return false;
    uint8_t st = 0;
    if (!SafeRead(enemy + g_tdOff.moveState, &st, 1) || st != 17) return false;   // not his melee attack
    // From behind (QueryDisarmState: facing the same way, dot > 0.8) there is no flash to wait for.
    int32_t pr[3]{}, er[3]{};
    if (!SafeRead(player + g_offActorRotation, pr, sizeof(pr)) || !SafeRead(enemy + g_offActorRotation, er, sizeof(er)))
        return false;
    const float k = 3.14159265358979323846f / 32768.0f;
    const float dot = cosf(pr[0] * k) * cosf(er[0] * k) * cosf((pr[1] - er[1]) * k) + sinf(pr[0] * k) * sinf(er[0] * k);
    if (dot > 0.8f) return false;
    char cls[64]{};
    uintptr_t mv = 0;
    if (!ReadMoveClassName(enemy, 17, cls, sizeof(cls), &mv) || !mv || !strstr(cls, "BotMelee")) return false;
    uint8_t stage = 0;
    return SafeRead(mv + g_tdOff.meleeStage, &stage, 1) && stage != 0;
}

// The game's own grab (move 18, e.g. a miss from an early press) is playing on the player.
static bool TdPlayerGrabbing(uintptr_t player)
{
    uint8_t st = 0;
    return g_offMoveState >= 0 && SafeRead(player + g_offMoveState, &st, 1) && st == 18;
}

// ---------------------------------------------------------------- the flat disarm's sounds
// 2026-12-02 headset test: no grab or punch sounds. In flat they are anim notifies on Faith's half
// of the paired animation, which the player does not play in VR. A worker finds every Snatch*
// sequence, logs its notifies, and keeps the sound notifies of each of Faith's (non-AS_AI) sets;
// the takedown picks her set for the gun he holds (she has one per weapon: AS_C1P_TwoHanded_M95,
// _Remington, _FNMinimi, AS_C1P_OneHanded_Common...) and plays them when his animation crosses
// their times (both halves start together in flat: TdMOVE_Disarm.StartMove). His own sets'
// notifies are only logged: they play by themselves.
struct TdSound { float at; uint32_t cue; char name[48]; };
struct TdSoundSet { int count = 0; TdSound s[16]; char set[64]{}; };
enum { kTdSoundSets = 12 };
static TdSoundSet g_tdSounds[TdAnimCount][kTdSoundSets];
static int        g_tdSoundSetCount[TdAnimCount]{};
static volatile LONG g_tdSoundState = 0;      // 0 to scan, 1 scanning, 2 done
static uint32_t g_tdSoundScanWorld = 0;       // the world the published sounds belong to
static uint32_t g_tdSoundWorld = 0;           // game thread: the world it last saw
static double   g_tdSoundWorldMs = 0.0;
static uintptr_t g_tdSoundCueCls = 0;

static int TdNotifyStride(const UE3Array32& arr)
{
    for (int st : { 16, 20, 12 }) {
        bool ok = arr.count > 0;
        for (int i = 0; i < arr.count && i < 3 && ok; ++i) {
            uint32_t notify = 0, cls = 0;
            float t = -1.0f;
            char cName[64]{};
            ok = SafeRead(arr.data + i * st, &t, sizeof(t)) && std::isfinite(t) && t >= 0.0f && t < 60.0f &&
                 SafeU32(arr.data + i * st + 4, &notify) && notify >= 0x10000 &&
                 SafeU32(notify + kUObjectClassOff, &cls) && ReadObjName(cls, cName, sizeof(cName)) &&
                 strstr(cName, "AnimNotify") != nullptr;
        }
        if (ok) return st;
    }
    return 0;
}

static DWORD WINAPI TdSoundScanThread(LPVOID param)
{
    const uint32_t world = (uint32_t)(uintptr_t)param;
    const double t0 = NowMs();
    static TdSoundSet found[TdAnimCount][kTdSoundSets];   // worker only, while state is 1
    int nFound[TdAnimCount]{};
    const uintptr_t seqCls = FindClassByName("AnimSequence");
    if (!g_tdSoundCueCls) g_tdSoundCueCls = FindClassByName("SoundCue");
    uint32_t data = 0, count = 0;
    int seen = 0;
    if (seqCls && g_tdSoundCueCls && SafeU32(g_gobjAddr, &data) && SafeU32(g_gobjAddr + 4, &count) && count <= 2000000) {
        std::vector<uint32_t> objs(count);
        if (count && !SafeRead(data, objs.data(), count * 4))
            for (uint32_t i = 0; i < count; ++i) if (!SafeU32(data + i * 4, &objs[i])) objs[i] = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t obj = objs[i];
            uint32_t cls = 0, nameIdx = 0;
            if (obj < 0x10000 || !SafeU32(obj + kUObjectClassOff, &cls) || cls != seqCls) continue;
            if (!SafeU32(obj + g_tdOff.seqName, &nameIdx)) continue;
            int anim = -1;
            for (int k = 0; k < TdAnimCount; ++k) if (g_tdAnimName[k] && nameIdx == g_tdAnimName[k]) anim = k;
            if (anim < 0) continue;
            ++seen;
            uint32_t outer = 0;
            char setName[64]{};
            if (!SafeU32(obj + g_offOuter, &outer) || !ReadObjName(outer, setName, sizeof(setName))) continue;
            UE3Array32 arr{};
            const bool haveArr = ReadUE3Array(obj, g_tdOff.notifies, 64, &arr);
            const int stride = haveArr ? TdNotifyStride(arr) : 0;
            char line[900]{};
            int n = 0;
            TdSoundSet mine{};
            strncpy_s(mine.set, setName, _TRUNCATE);
            for (int j = 0; stride && j < arr.count && j < 24; ++j) {
                float at = 0.0f;
                uint32_t notify = 0, ncls = 0;
                char ncName[48]{}, cueName[48] = "";
                if (!SafeRead(arr.data + j * stride, &at, 4) || !SafeU32(arr.data + j * stride + 4, &notify) ||
                    notify < 0x10000 || !SafeU32(notify + kUObjectClassOff, &ncls)) continue;
                ReadObjName(ncls, ncName, sizeof(ncName));
                uint32_t cue = 0;
                for (uint32_t off = 0x30; off < 0x90 && !cue; off += 4) {
                    uint32_t ref = 0, rc = 0;
                    if (SafeU32(notify + off, &ref) && ref >= 0x10000 && SafeU32(ref + kUObjectClassOff, &rc) &&
                        rc == g_tdSoundCueCls && ReadObjName(ref, cueName, sizeof(cueName))) cue = ref;
                }
                if (n < (int)sizeof(line) - 120)
                    n += snprintf(line + n, sizeof(line) - n, "%s%.2f %s%s%s", n ? " | " : "", (double)at, ncName,
                                  cue ? " " : "", cue ? cueName : "");
                if (cue && mine.count < 16) {
                    TdSound& d = mine.s[mine.count++];
                    d.at = at; d.cue = cue;
                    strncpy_s(d.name, cueName, _TRUNCATE);
                }
            }
            const bool his = !strncmp(setName, "AS_AI", 5);
            Log("[takedown] sounds: %s.%s (%s): %d notifies%s %s", setName, kTdAnimNames[anim],
                his ? "an enemy's set, plays by itself" : "Faith's set", haveArr ? arr.count : -1,
                haveArr && arr.count && !stride ? " (layout not recognised)" : n ? ":" : "", line);
            if (!his && mine.count && nFound[anim] < kTdSoundSets) found[anim][nFound[anim]++] = mine;
        }
    }
    for (int k = 0; k < TdAnimCount; ++k) {
        g_tdSoundSetCount[k] = nFound[k];
        for (int j = 0; j < nFound[k]; ++j) g_tdSounds[k][j] = found[k][j];
    }
    g_tdSoundScanWorld = world;
    Log("[takedown] sounds: scan took %.0f ms on a worker (%u objects, %d Snatch sequences): Faith's sets with sounds"
        " %s %d, %s %d, %s %d", NowMs() - t0, count, seen,
        kTdAnimNames[0], nFound[0], kTdAnimNames[1], nFound[1], kTdAnimNames[2], nFound[2]);
    InterlockedExchange(&g_tdSoundState, 2);
    return 0;
}

// Each gameplay frame: scan once per world, a few seconds after it appears (anim sets loaded).
static void TdSoundScanKick(uint32_t world)
{
    if (!g_disarmTakedown || !g_tdReady || g_tdOff.notifies < 0 || g_offOuter < 0 || !world) return;
    const LONG state = InterlockedCompareExchange(&g_tdSoundState, 0, 0);
    if (world != g_tdSoundWorld) { g_tdSoundWorld = world; g_tdSoundWorldMs = NowMs(); }
    if (state == 1) return;
    if (state == 2 && g_tdSoundScanWorld == world) return;
    if (NowMs() - g_tdSoundWorldMs < 4000.0) return;
    InterlockedExchange(&g_tdSoundState, 1);
    HANDLE th = CreateThread(nullptr, 0, TdSoundScanThread, (LPVOID)(uintptr_t)world, 0, nullptr);
    if (th) { SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(th); }
    else { InterlockedExchange(&g_tdSoundState, 2); g_tdSoundScanWorld = world; Log("[takedown] sounds: scan thread failed (%lu)", GetLastError()); }
}

// ---------------------------------------------------------------- session state (game thread)
static mevr::TdState  g_tdState{};
static mevr::TdConfig g_tdCfg{};
enum TdPace { kTdPaceUnverified, kTdPaceDilation, kTdPaceRate };
static int g_tdPace = kTdPaceUnverified;   // for the whole run, once measured

struct TdSlow { uintptr_t obj = 0; float original = 1.0f; char cls[64]{}; };
struct TdSession {
    uintptr_t player = 0, enemy = 0, move36 = 0;
    uint32_t  world = 0, mesh = 0, hisWeapon = 0, created = 0;
    const mevr::TdVariant* v = nullptr;
    char animSet[64]{};
    TdSlow slow[3];                        // his pawn, AI controller, weapon
    int bone[TdBoneCount]{};
    MEVR_Vec3 start{};                     // his Location when it began (UU)
    float floorZ = 0.0f;                   // UU
    bool handedOver = false, wallLogged = false;
    int readFail = 0;
    MEVR_Vec3 lastBone[TdBoneCount]{};
    int lastHealth = 1;
    float prevAnim = -1.0f, lastDil = 1.0f, lastWorld = 1.0f, sumAsked = 0.0f, sumGot = 0.0f;
    MEVR_Vec3 prevButt{}; bool prevButtValid = false;
    int prevBeat = -1; bool prevWaiting = false;
    int anim = -1, soundSet = -1; float soundPos = -1.0f; int soundsPlayed = 0;
    double lastLogMs = 0.0, startMs = 0.0;
    float meshLagMax = 0.0f;
};
static TdSession g_td{};
struct TdKoCheck { uintptr_t enemy = 0, player = 0; uint32_t world = 0, mesh = 0; double at = 0.0; };
static TdKoCheck g_tdKo{};

static bool TakedownActive() { return g_tdState.phase != mevr::TdPhase::Idle && g_td.enemy != 0; }

// Faith's set for his gun: the set's weapon word (after AS_C1P_OneHanded_ / _TwoHanded_) in his
// weapon's class name, with aliases where the anim-set suffix differs from the weapon class
// (e.g. AS_C1P_TwoHanded_G36C vs TdWeapon_AssaultRifle_HKG36, MP5K vs HKMP5). One-handed guns
// fall back to AS_C1P_OneHanded_Common; two-handed guns fall back to any TwoHanded set so a
// rifle/shotgun takedown never goes silent.
static bool TdWeaponMatchesSetWord(const char* wepCls, const char* word)
{
    if (strstr(wepCls, word)) return true;
    if (!_stricmp(word, "G36C")      && strstr(wepCls, "G36"))    return true;
    if (!_stricmp(word, "MP5K")      && strstr(wepCls, "MP5"))    return true;
    if (!_stricmp(word, "FNSCARL")   && strstr(wepCls, "SCAR"))   return true;
    if (!_stricmp(word, "FNMinimi")  && (strstr(wepCls, "Minimi") || strstr(wepCls, "M249"))) return true;
    if (!_stricmp(word, "Remington") && strstr(wepCls, "870"))    return true;
    if (!_stricmp(word, "Neostead")  && strstr(wepCls, "Shotgun")) return true;
    return false;
}

static int TdPickSoundSet(int anim, const char* wepCls)
{
    if (anim < 0 || InterlockedCompareExchange(&g_tdSoundState, 0, 0) != 2) return -1;
    int common = -1, anyTwoHanded = -1;
    for (int j = 0; j < g_tdSoundSetCount[anim]; ++j) {
        const char* set = g_tdSounds[anim][j].set;
        const char* word = strrchr(set, '_');
        if (!word || !word[1]) continue;
        if (TdWeaponMatchesSetWord(wepCls, word + 1)) return j;
        if (!_stricmp(word + 1, "Common") && strstr(set, "OneHanded")) common = j;
        if (anyTwoHanded < 0 && strstr(set, "TwoHanded")) anyTwoHanded = j;
    }
    const bool oneHanded = strstr(wepCls, "Pistol") || strstr(wepCls, "Glock") || strstr(wepCls, "Colt") ||
                           strstr(wepCls, "Beretta") || strstr(wepCls, "Sig") || strstr(wepCls, "Steyr") || strstr(wepCls, "TMP");
    if (oneHanded) return common >= 0 ? common : anyTwoHanded;
    return anyTwoHanded >= 0 ? anyTwoHanded : common;
}

// His animation went from `from` to `to` (seconds): play Faith's sounds in between.
static void TdPlaySounds(float from, float to)
{
    if (g_td.anim < 0 || g_td.soundSet < 0 || InterlockedCompareExchange(&g_tdSoundState, 0, 0) != 2 ||
        g_tdSoundScanWorld != g_td.world) return;
    const TdSoundSet& set = g_tdSounds[g_td.anim][g_td.soundSet];
    // The playing function is found on use (game_sound.inl); a miss is retried on the next sound.
    for (int i = 0; i < set.count; ++i) {
        const TdSound& d = set.s[i];
        if (!(d.at > from && d.at <= to)) continue;
        // The cue must still be the object the scan saw.
        uint32_t cls = 0;
        char name[48]{};
        if (!SafeU32(d.cue + kUObjectClassOff, &cls) || cls != g_tdSoundCueCls || !ReadObjName(d.cue, name, sizeof(name)) ||
            strcmp(name, d.name)) {
            Log("[takedown] sound %s at %.2f s skipped: the cue object changed", d.name, (double)d.at);
            continue;
        }
        // Played by his gun, which sounds at him; once his copy is gone, by the player's.
        const uint32_t w = LooksLikeRigObject(g_td.hisWeapon, "Weapon") ? g_td.hisWeapon
                         : LooksLikeRigObject(g_td.created, "Weapon") ? g_td.created : 0;
        const int route = w ? GamePlayCue(w, d.cue) : SoundActorPlay(d.cue, nullptr) ? kSoundActor : kSoundNone;
        if (route != kSoundNone) ++g_td.soundsPlayed;
        Log("[takedown] sound %s (Faith's notify at %.2f s) at anim %.3f: %s%s", d.name, (double)d.at, (double)to,
            SoundRouteName(route), w ? "" : " (no gun to play it on)");
    }
}

static float TdUuPerCm() { return g_worldScale > 1.0f ? g_worldScale / 100.0f : 1.0f; }
static mevr::TdVec TdCm(const MEVR_Vec3& p, float uu) { return { p.x / uu, p.y / uu, p.z / uu }; }
static MEVR_Vec3 TdUu(const mevr::TdVec& p, float uu) { return { p.x * uu, p.y * uu, p.z * uu }; }

static bool TdFastTraceClear(uintptr_t pawn, const MEVR_Vec3& from, const MEVR_Vec3& to)
{
    struct Trace { MEVR_Vec3 end, start, extent; uint32_t bullet, result; } t{ to, from, {}, 0, 0 };
    return CombatInvoke(pawn, CFastTrace, &t) && t.result != 0;
}

// The anim set the engine plays `anim` from: the last one on his mesh that holds a sequence of that
// name (SkeletalMeshComponent::FindAnimSequence searches the array from the end).
static bool TdResolveAnimSet(uint32_t mesh, uint32_t anim, char* setName, size_t cap)
{
    UE3Array32 sets{};
    if (!ReadUE3Array(mesh, g_tdOff.animSets, 64, &sets)) return false;
    for (int i = sets.count - 1; i >= 0; --i) {
        uint32_t set = 0;
        UE3Array32 seqs{};
        if (!SafeU32(sets.data + i * 4, &set) || set < 0x10000 || !ReadUE3Array(set, g_tdOff.setSeqs, 4096, &seqs)) continue;
        for (int j = 0; j < seqs.count; ++j) {
            uint32_t seq = 0, nm[2]{};
            if (!SafeU32(seqs.data + j * 4, &seq) || seq < 0x10000 || !SafeRead(seq + g_tdOff.seqName, nm, 8)) continue;
            if (nm[0] == anim && nm[1] == 0) return ReadObjName(set, setName, cap);
        }
    }
    return false;
}

static const mevr::TdVariant* TdFindVariant(const char* set, const char* anim)
{
    for (const auto& e : mevr::kTdVariants)
        if (!strcmp(e.animSet, set) && !strcmp(e.v->anim, anim)) return e.v;
    return nullptr;
}

static bool TdMatchBones(uint32_t mesh, int* out, int boneCount)
{
    for (int i = 0; i < TdBoneCount; ++i) {
        struct { uint32_t name, number; int32_t result; uint32_t pad[5]; } p{ g_tdBoneName[i], 0, -1, {} };
        if (!CombatCall(mesh, g_tdFnMatchBone, &p) || p.result < 0 || p.result >= boneCount) {
            Log("[takedown] bone %s not found on his mesh (MatchRefBone -> %d of %d)", kTdBoneNames[i], p.result, boneCount);
            return false;
        }
        out[i] = p.result;
    }
    return true;
}

// His bones (world UU), by the indices MatchRefBone gave. kDisarmRead* results.
static int TdReadEnemy(uintptr_t enemy, const int* bone, MEVR_Vec3* out, int* health)
{
    if (!SafeRead(enemy + g_bhHealthOff, health, 4)) return kDisarmReadFail;
    if (*health <= 0) return kDisarmReadDead;
    uint32_t mesh = 0;
    UE3Array32 bases{};
    float l2w[16]{};
    if (!SafeU32(enemy + g_bhMesh3pOff, &mesh) || mesh < 0x10000 ||
        !ReadUE3Array(mesh, g_bhSpaceBasesOff, 512, &bases) || !SafeRead(mesh + g_bhLocalToWorldOff, l2w, sizeof(l2w)))
        return kDisarmReadFail;
    for (int i = 0; i < TdBoneCount; ++i) {
        float m[16];
        if (bone[i] >= bases.count || !SafeRead(bases.data + bone[i] * 64, m, sizeof(m))) return kDisarmReadFail;
        const float x = m[12], y = m[13], z = m[14];
        out[i] = { x * l2w[0] + y * l2w[4] + z * l2w[8] + l2w[12],
                   x * l2w[1] + y * l2w[5] + z * l2w[9] + l2w[13],
                   x * l2w[2] + y * l2w[6] + z * l2w[10] + l2w[14] };
        if (!FiniteVec(out[i])) return kDisarmReadFail;
    }
    return kDisarmReadOk;
}

// The far end of the gun line: the grip reflected through the centre of his weapon's 3P mesh
// bounds (the bounds sit around the middle of a rifle, at the grip of a pistol). Zero = left out.
static MEVR_Vec3 TdGunEnd(uint32_t weapon, const MEVR_Vec3& grip, float uu)
{
    uint32_t mesh = 0;
    MEVR_Vec3 origin{};
    const int bounds = g_combatFields[CPickBounds].offset;
    if (!weapon || g_tdOff.wepMesh3p < 0 || bounds < 0 || !SafeU32(weapon + g_tdOff.wepMesh3p, &mesh) ||
        mesh < 0x10000 || !SafeRead(mesh + bounds, &origin, sizeof(origin)) || !FiniteVec(origin)) return {};
    const MEVR_Vec3 end{ 2.0f * origin.x - grip.x, 2.0f * origin.y - grip.y, 2.0f * origin.z - grip.z };
    const float len = VecLength({ end.x - grip.x, end.y - grip.y, end.z - grip.z }) / uu;
    return len >= 8.0f && len <= 150.0f ? end : MEVR_Vec3{};
}

static uintptr_t TdAnimNode()
{
    uint32_t node = 0;
    return g_td.move36 && SafeU32(g_td.move36 + g_tdOff.curNode, &node) && node >= 0x10000 ? node : 0;
}

// ---------------------------------------------------------------- his time
static void TdSlowSaveTo(TdSlow& s, uintptr_t obj)
{
    s = TdSlow{};
    float original = 1.0f;
    if (obj < 0x10000 || !ReadClassName(obj, s.cls, sizeof(s.cls))) return;
    if (!SafeRead(obj + g_bhCustomTimeDilOff, &original, 4) || !std::isfinite(original) || original <= 0.0f || original > 10.0f)
        original = 1.0f;
    s.obj = obj; s.original = original;
}
static void TdSlowSave(int slot, uintptr_t obj) { TdSlowSaveTo(g_td.slow[slot], obj); }
static void TdSlowSet(float d)
{
    for (auto& s : g_td.slow) if (s.obj) WriteRigBytes(s.obj + g_bhCustomTimeDilOff, &d, sizeof(d));
}
// Written back only to the same objects in the same world (see DisarmUnfreezeAll).
static void TdSlowRestore(uintptr_t player, uint32_t world)
{
    const bool same = player && world && player == g_td.player && world == g_td.world;
    for (int i = 0; i < 3; ++i) {
        TdSlow& s = g_td.slow[i];
        char cls[64]{};
        if (s.obj && same && ReadClassName(s.obj, cls, sizeof(cls)) && !strcmp(cls, s.cls))
            WriteRigBytes(s.obj + g_bhCustomTimeDilOff, &s.original, sizeof(s.original));
        s = TdSlow{};
    }
}

// World slow-mo only. Do NOT multiply CustomTimeDilation on Faith's pawn/controller/camera to
// 1/worldScale (up to 50x): UE3's PlayerTick already compensates for WorldInfo.TimeDilation, so
// 50x fed ~0.55 s DeltaTime/frame into Faith's rotation/camera integrators and spun her pawn
// 70-180 deg/frame during 0.02x freezes. The VR view stays locked to the headset via DirectViewMatrix.
static void TdSetWorld(const mevr::TdOutput& out)
{
    if (!out.controlTime) return;
    SetWorldTimeDilation(out.worldScale, g_tdCfg.holdWorld);
}

static void TdApplyPace(const mevr::TdOutput& out)
{
    const uintptr_t node = TdAnimNode();
    if (g_tdPace == kTdPaceRate && node && g_tdOff.seqRate >= 0) {
        // His actors run at world speed (or stop), his animation node carries the rest.
        const float rate = out.enemyDilation > 0.0f ? out.enemyDilation : 1.0f;
        WriteRigBytes(node + g_tdOff.seqRate, &rate, sizeof(rate));
        TdSlowSet(out.enemyDilation > 0.0f ? 1.0f : 0.0f);
        g_td.lastDil = out.enemyDilation;
    } else {
        TdSlowSet(out.enemyDilation);
        g_td.lastDil = out.enemyDilation;
    }
    g_td.lastWorld = out.worldScale;
}

// Called each frame with his animation's actual time: compares it with what dilations above 1
// asked for. Settles the pacing method once for the run.
static void TdVerifyPace(float anim, float dtReal)
{
    if (g_td.prevAnim >= 0.0f && anim >= g_td.prevAnim && g_tdPace == kTdPaceUnverified && g_td.lastDil > 1.5f) {
        g_td.sumAsked += dtReal * g_td.lastWorld * g_td.lastDil;
        g_td.sumGot += anim - g_td.prevAnim;
        if (g_td.sumAsked >= 0.15f) {
            const float ratio = g_td.sumGot / g_td.sumAsked;
            if (ratio >= 0.6f) {
                g_tdPace = kTdPaceDilation;
                Log("[takedown] pacing: CustomTimeDilation above 1 works - his animation advanced %.3f s of %.3f s asked (%.0f%%)",
                    (double)g_td.sumGot, (double)g_td.sumAsked, (double)(ratio * 100.0f));
            } else if (g_tdOff.seqRate >= 0) {
                g_tdPace = kTdPaceRate;
                Log("*** [takedown] pacing: CustomTimeDilation above 1 does NOT speed him up (%.3f s of %.3f s asked, %.0f%%)"
                    " - pacing his animation node's Rate from now on", (double)g_td.sumGot, (double)g_td.sumAsked,
                    (double)(ratio * 100.0f));
            } else {
                g_tdPace = kTdPaceDilation;
                Log("*** [takedown] pacing: CustomTimeDilation above 1 gave %.0f%% and AnimNodeSequence.Rate is unavailable -"
                    " he will run slow", (double)(ratio * 100.0f));
            }
        }
    }
    g_td.prevAnim = anim;
}

// ---------------------------------------------------------------- moving him
// Location = start + shift, horizontally. A world trace (body radius ahead, at waist and chest
// height) stops him at a wall; then the sequencer is told where he really is, so its shift does
// not run on into the wall.
static void TdApplyShift(uintptr_t player, const mevr::TdVec& shiftCm, float uu)
{
    MEVR_Vec3 cur{};
    if (!SafeRead(g_td.enemy + g_offActorLocation, &cur, sizeof(cur)) || !FiniteVec(cur)) return;
    const MEVR_Vec3 want{ g_td.start.x + shiftCm.x * uu, g_td.start.y + shiftCm.y * uu, cur.z };
    const float dx = want.x - cur.x, dy = want.y - cur.y, d = sqrtf(dx * dx + dy * dy);
    if (d < 0.05f * uu) return;
    const float ux = dx / d, uy = dy / d, ahead = 35.0f * uu;
    bool clear = true;
    for (float up : { 0.0f, 50.0f }) {
        const MEVR_Vec3 a{ cur.x, cur.y, cur.z + up * uu }, b{ want.x + ux * ahead, want.y + uy * ahead, cur.z + up * uu };
        clear = clear && TdFastTraceClear(player, a, b);
    }
    if (!clear) {
        g_tdState.shift = { (cur.x - g_td.start.x) / uu, (cur.y - g_td.start.y) / uu, 0.0f };
        if (!g_td.wallLogged) {
            g_td.wallLogged = true;
            Log("[takedown] slide stopped by the world at %.0f cm from his start (asked %.0f cm)",
                (double)(sqrtf((cur.x - g_td.start.x) * (cur.x - g_td.start.x) + (cur.y - g_td.start.y) * (cur.y - g_td.start.y)) / uu),
                (double)sqrtf(shiftCm.x * shiftCm.x + shiftCm.y * shiftCm.y));
        }
        return;
    }
    WriteRigBytes(g_td.enemy + g_offActorLocation, &want, sizeof(want));
    struct { uint32_t collision, transformOnly; uint32_t pad[6]; } p{ 0, 1, {} };
    CombatCall(g_td.enemy, g_tdFnForceUpdate, &p);
}

static void TdZeroMotion()
{
    const MEVR_Vec3 zero{};
    if (g_combatFields[CActorVelocity].offset >= 0) WriteRigBytes(g_td.enemy + g_combatFields[CActorVelocity].offset, &zero, sizeof(zero));
    WriteRigBytes(g_td.enemy + g_tdOff.accel, &zero, sizeof(zero));
}

// ---------------------------------------------------------------- cues
static void TdPublishCue(const mevr::TdOutput& out, const mevr::TdInput& in, float uu)
{
    if (!out.cueActive || !g_td.v || out.beat < 0 || out.beat >= g_td.v->beatCount) { DisarmChoreoClearCue(); return; }
    const mevr::TdBeat& b = g_td.v->beats[out.beat];
    // The target point nearest the hand the cue is for (or the eye).
    const mevr::TdVec from = out.cueHand >= 0 && in.handValid[out.cueHand] ? in.handPos[out.cueHand] : in.playerPos;
    const mevr::TdVec tc = mevr::TdState::targetPos(in, b.target, from);
    const MEVR_Vec3 t = TdUu(tc, uu);
    bool close = false;
    for (int h = 0; h < 2; ++h)
        if (in.handValid[h] && (out.cueHand < 0 || out.cueHand == h) && mevr::TdState::dist(in.handPos[h], tc) < 25.0f) close = true;

    bool otherHandTakesGun = false;
    for (int bi = out.beat + 1; bi < g_td.v->beatCount; ++bi) {
        if (g_td.v->beats[bi].target == mevr::TdTarget::Gun &&
            g_td.v->beats[bi].hand == mevr::TdHand::Other) {
            otherHandTakesGun = true;
            break;
        }
    }
    const mevr::TdCuePrompt prompt = mevr::TdBuildCuePrompt(b.action, b.target, out.cueHand, otherHandTakesGun);
    const uint32_t targetRgb = close ? mevr::kTdColorReady : prompt.rgb;
    const uint32_t accentRgb = prompt.rgb;

    PkGhostSeg seg0[kPkGhostSegMax]{}, seg1[kPkGhostSegMax]{};
    int n0 = 0, n1 = 0;

    if (b.action == mevr::TdAction::Strike) {
        // Distinct PUNCH / STRIKE cue: bold 3D X-burst through the strike point + outer diamond.
        const float r = 12.0f * uu;
        const float d = r * 0.78f;
        seg0[n0++] = { { t.x - d, t.y - d, t.z - d }, { t.x + d, t.y + d, t.z + d } };
        seg0[n0++] = { { t.x - d, t.y + d, t.z - d }, { t.x + d, t.y - d, t.z + d } };
        seg0[n0++] = { { t.x - d, t.y - d, t.z + d }, { t.x + d, t.y + d, t.z - d } };
        seg0[n0++] = { { t.x - d, t.y + d, t.z + d }, { t.x + d, t.y - d, t.z - d } };
        // Outer target diamond on channel 1
        const MEVR_Vec3 px{ t.x + r, t.y, t.z }, nx{ t.x - r, t.y, t.z };
        const MEVR_Vec3 py{ t.x, t.y + r, t.z }, ny{ t.x, t.y - r, t.z };
        const MEVR_Vec3 pz{ t.x, t.y, t.z + r }, nz{ t.x, t.y, t.z - r };
        seg1[n1++] = { pz, px }; seg1[n1++] = { pz, nx }; seg1[n1++] = { pz, py }; seg1[n1++] = { pz, ny };
        seg1[n1++] = { nz, px }; seg1[n1++] = { nz, nx }; seg1[n1++] = { nz, py }; seg1[n1++] = { nz, ny };
    } else {
        // GRAB / PULL / PULL-DOWN cue: octahedron cage around the target.
        const float r = (b.action == mevr::TdAction::Grip ? 11.0f : 8.0f) * uu;
        const MEVR_Vec3 px{ t.x + r, t.y, t.z }, nx{ t.x - r, t.y, t.z }, py{ t.x, t.y + r, t.z }, ny{ t.x, t.y - r, t.z },
                        pz{ t.x, t.y, t.z + r }, nz{ t.x, t.y, t.z - r };
        seg0[n0++] = { nx, px }; seg0[n0++] = { ny, py }; seg0[n0++] = { nz, pz };
        seg0[n0++] = { pz, px }; seg0[n0++] = { pz, nx }; seg0[n0++] = { pz, py }; seg0[n0++] = { pz, ny };
        seg0[n0++] = { nz, px }; seg0[n0++] = { nz, nx }; seg0[n0++] = { nz, py }; seg0[n0++] = { nz, ny };
        if (b.action == mevr::TdAction::Pull || b.action == mevr::TdAction::PullDown) {
            // Arrow: toward the player (yank) or straight down (onto her knee).
            MEVR_Vec3 dir{ 0, 0, -1 };
            if (b.action == mevr::TdAction::Pull) {
                dir = { in.playerPos.x * uu - t.x, in.playerPos.y * uu - t.y, 0.0f };
                const float l = sqrtf(dir.x * dir.x + dir.y * dir.y);
                dir = l > 1e-3f ? MEVR_Vec3{ dir.x / l, dir.y / l, 0.0f } : MEVR_Vec3{ -1, 0, 0 };
            }
            const MEVR_Vec3 side = b.action == mevr::TdAction::Pull ? MEVR_Vec3{ -dir.y, dir.x, 0.0f } : MEVR_Vec3{ 1, 0, 0 };
            const float len = 24.0f * uu, head = 7.5f * uu, w = 5.5f * uu;
            const MEVR_Vec3 tip{ t.x + dir.x * len, t.y + dir.y * len, t.z + dir.z * len };
            const MEVR_Vec3 base{ tip.x - dir.x * head, tip.y - dir.y * head, tip.z - dir.z * head };
            seg1[n1++] = { t, tip };
            seg1[n1++] = { tip, { base.x + side.x * w, base.y + side.y * w, base.z + side.z * w } };
            seg1[n1++] = { tip, { base.x - side.x * w, base.y - side.y * w, base.z - side.z * w } };
        }
    }
    InterlockedExchange(&g_pkGhostSegs[0], 0);
    InterlockedExchange(&g_pkGhostSegs[1], 0);
    if (n0) memcpy(g_pkGhostSeg[0], seg0, sizeof(PkGhostSeg) * (size_t)n0);
    if (n1) memcpy(g_pkGhostSeg[1], seg1, sizeof(PkGhostSeg) * (size_t)n1);
    InterlockedExchange(&g_disarmGhostMatched[0], close ? 1 : 0);
    InterlockedExchange(&g_disarmGhostMatched[1], 1);
    InterlockedExchange(&g_disarmGhostRgb[0], (LONG)targetRgb);
    InterlockedExchange(&g_disarmGhostRgb[1], (LONG)accentRgb);
    InterlockedExchange(&g_pkGhostSegs[0], n0);
    InterlockedExchange(&g_pkGhostSegs[1], n1);
    InterlockedExchange(&g_disarmGhostActive, 1);
    DisarmSetHintBanner(prompt.text, prompt.rgb);
}

// ---------------------------------------------------------------- end
static void TdEnd(uintptr_t player, uint32_t world, const char* why, bool finished)
{
    // In Rate pacing his node goes back to 1 on every end: a reaction cut short (the player walked
    // away) plays out at its normal speed, and the slot's node is not left at 4x if he survives.
    const uintptr_t node = TdAnimNode();
    if (node && g_tdPace == kTdPaceRate && g_tdOff.seqRate >= 0 && player == g_td.player && world == g_td.world) {
        const float one = 1.0f;
        WriteRigBytes(node + g_tdOff.seqRate, &one, sizeof(one));
    }
    TdSlowRestore(player, world);
    DisarmChoreoClearCue();
    DisarmRestoreTime();
    if (finished && player == g_td.player && world == g_td.world)
        g_tdKo = { g_td.enemy, player, world, g_td.mesh, NowMs() + 600.0 };
    Log("*** [takedown] ended after %.1f s: %s (gun %s, %d sounds)", (NowMs() - g_td.startMs) * 0.001, why,
        g_td.handedOver ? "handed over" : "not handed over", g_td.soundsPlayed);
    // A second press right after the end would start the game's own grab on nobody.
    InterlockedExchange(&g_disarmYQuietUntil, (LONG)(GetTickCount64() + 1000));
    g_tdState.reset();
    g_td = TdSession{};
    g_takedownPawn = 0;
    InterlockedExchange(&g_disarmActive, 0);
}

// The game's own end kills him (OnCustomAnimEnd -> TakeDamage(Health, MeleeDisarm)). Should that be
// blocked, the shipped knockout follows.
static void TakedownKoTick(uintptr_t player, uint32_t world)
{
    if (!g_tdKo.enemy || NowMs() < g_tdKo.at) return;
    const TdKoCheck k = g_tdKo;
    g_tdKo = TdKoCheck{};
    int health = 0;
    if (player != k.player || world != k.world || !SafeRead(k.enemy + g_bhHealthOff, &health, 4)) return;
    if (health <= 0) { Log("[takedown] his own animation finished him (health %d)", health); return; }
    const BhClassInfo* info = BhClassFor(k.enemy);
    if (!LooksLikeRigObject(k.enemy, "TdBotPawn") || !info || !info->ok) {
        Log("[takedown] backup knockout skipped: %p is no longer a bot pawn", (void*)k.enemy);
        return;
    }
    bool cleared = false;
    if (DisarmCallsValid()) {
        struct { uint32_t name, number; uint32_t pad[6]; } parms{ g_disarmBotMeleeName, 0, {} };
        cleared = CombatInvoke(k.enemy, CRemoveInvuln, &parms);
    }
    int after = health;
    bool delivered = false;
    MEVR_Vec3 loc{};
    if (SafeRead(k.enemy + g_offActorLocation, &loc, sizeof(loc))) {
        BhEnemy e{};
        e.pawn = k.enemy; e.mesh = k.mesh; e.info = info; e.health = health;
        delivered = BhDeliver(e, { loc.x, loc.y, loc.z + 60.0f * TdUuPerCm() }, { 0, 0, 20.0f }, g_bhDmgMelee, 300.0f, &after);
    }
    Log("*** [takedown] he SURVIVED his own finish (health %d) - backup knockout: immunity cleared %s, %s, health -> %d",
        health, cleared ? "yes" : "no", delivered ? "delivered" : "CALL FAILED", after);
}

// ---------------------------------------------------------------- the hand-over
static void TdHandOver(uintptr_t player, uint32_t world, int hand)
{
    g_td.handedOver = true;
    bool held = false, hadGun = false;
    const char* why = "";
    g_td.created = DisarmHandOverWeapon(player, world, g_td.enemy, hand, &held, &hadGun, &why);
    if (g_td.created && g_dropAmmoOff >= 0) {
        const int32_t zero = 0;
        WriteRigBytes(g_td.enemy + g_dropAmmoOff, &zero, 4);
        g_disarmNoDropPawn = g_td.enemy;
        g_disarmNoDropUntilMs = NowMs() + 30000.0;
    }
    // His copy leaves his hand (the game does this itself for the shotguns, on a timer); the end
    // of his animation discards it without a drop.
    uint32_t his = 0;
    bool detached = false;
    if (g_td.created && g_tdFnDetach && g_offWeapon >= 0 && SafeU32(g_td.enemy + g_offWeapon, &his) && his >= 0x10000) {
        struct { uint32_t weapon; uint32_t pad[7]; } p{ his, {} };
        detached = CombatCall(g_td.enemy, g_tdFnDetach, &p);
    }
    Log("*** [takedown] hand-over to the %s hand: gun %s%s, his copy %s", hand == 0 ? "LEFT" : "RIGHT",
        held ? "in hand" : g_td.created ? "created (equip retrying)" : "NOT created - ", held || g_td.created ? "" : why,
        detached ? "detached" : "left in his hand");
}

// ---------------------------------------------------------------- start
// Y on a flashing enemy. True: the takedown runs (Y is taken). False: the shipped VR disarm.
static bool TakedownTryStart(uintptr_t player, uint32_t world, uintptr_t enemy, float dtReal)
{
    auto no = [&](const char* fmt, const char* a = "", const char* b = "") {
        char msg[200]; snprintf(msg, sizeof(msg), fmt, a, b);
        Log("[takedown] %p: shipped VR disarm instead - %s", (void*)enemy, msg);
        return false;
    };
    if (!g_disarmTakedown) return false;
    if (!g_tdReady || !TdNativesCallable()) return no("the takedown is unavailable (%s)", g_tdNotReady);
    char moveCls[64]{};
    uintptr_t move36 = 0;
    if (!ReadMoveClassName(enemy, 36, moveCls, sizeof(moveCls), &move36) || !move36 || strcmp(moveCls, "TdMove_DisarmedBot"))
        return no("his move 36 is %s, not TdMove_DisarmedBot", moveCls[0] ? moveCls : "missing");
    uint32_t ctl = 0, mesh = 0, weapon = 0;
    if (!SafeU32(enemy + g_bhPawnCtlOff, &ctl) || ctl < 0x10000) return no("he has no AI controller");
    if (!SafeU32(enemy + g_bhMesh3pOff, &mesh) || mesh < 0x10000) return no("his mesh could not be read");
    if (g_offWeapon >= 0) SafeU32(enemy + g_offWeapon, &weapon);
    char wepCls[64]{}, pawnCls[64]{};
    if (weapon >= 0x10000) ReadClassName(weapon, wepCls, sizeof(wepCls));
    ReadClassName(enemy, pawnCls, sizeof(pawnCls));

    const float uu = TdUuPerCm();
    MEVR_Vec3 loc{};
    int32_t rot[3]{};
    if (!SafeRead(enemy + g_offActorLocation, &loc, sizeof(loc)) || !SafeRead(enemy + g_offActorRotation, rot, sizeof(rot)))
        return no("his location could not be read");
    P13PoseSnapshot pose{};
    const bool poseOk = ReadP13PoseSnapshot(&pose) && pose.presentFrame > 0 && pose.sampledHeadValid &&
                        g_frames - pose.presentFrame >= 0 && g_frames - pose.presentFrame <= 3;
    if (!poseOk) return no("no head pose");
    LateReanchorP13Pose(player, &pose);
    const MEVR_Vec3 eye = pose.sampledHead.position;

    // Front or back, as TdMOVE_Disarm.ChooseDisarmType: facing the same way -> SnatchBack.
    const float yaw = rot[1] * (3.14159265358979323846f / 32768.0f);
    float fx = pose.sampledHead.forward.x, fy = pose.sampledHead.forward.y;
    const float fl = sqrtf(fx * fx + fy * fy);
    if (fl > 1e-3f) { fx /= fl; fy /= fl; }
    const bool back = fx * cosf(yaw) + fy * sinf(yaw) > 0.0f;
    // Front patrol cops pick at random between their tabled front animations (the game also has
    // SnatchFwd2, left out: see the header). With a Steyr TMP the game plays Fwd2/Fwd3 only.
    int order[2] = { TdAnimFwd, -1 };
    if (back) order[0] = TdAnimBack;
    else if (strstr(pawnCls, "PatrolCop")) {
        if (strstr(wepCls, "Steyr") || strstr(wepCls, "TMP")) order[0] = TdAnimFwd3;
        else if (GetTickCount64() & 1) { order[0] = TdAnimFwd3; order[1] = TdAnimFwd; }
        else order[1] = TdAnimFwd3;
    }
    const mevr::TdVariant* v = nullptr;
    char set[64]{};
    int anim = -1;
    for (int k : order) {
        if (k < 0) continue;
        char s[64]{};
        if (!TdResolveAnimSet(mesh, g_tdAnimName[k], s, sizeof(s))) continue;
        const mevr::TdVariant* f = TdFindVariant(s, kTdAnimNames[k]);
        if (!set[0]) strncpy_s(set, s, _TRUNCATE);
        if (f) { v = f; anim = k; strncpy_s(set, s, _TRUNCATE); break; }
    }
    if (!v) return no("no takedown table for %s from %s", kTdAnimNames[order[0]], set[0] ? set : "any of his anim sets");

    UE3Array32 bases{};
    if (!ReadUE3Array(mesh, g_bhSpaceBasesOff, 512, &bases)) return no("his skeleton could not be read");
    int bone[TdBoneCount]{};
    if (!TdMatchBones(mesh, bone, bases.count)) return no("a bone is missing on his mesh");
    MEVR_Vec3 b[TdBoneCount]{};
    int health = 0;
    if (TdReadEnemy(enemy, bone, b, &health) != kDisarmReadOk) return no("his bones could not be read");

    // Room behind him: the body gap pushes him away from the player, so a wall right behind him
    // would leave his torso in the player's face.
    float sx = b[TdHead].x - eye.x, sy = b[TdHead].y - eye.y;
    const float sl = sqrtf(sx * sx + sy * sy);
    if (sl < 1e-3f) return no("he is on top of the player");
    sx /= sl; sy /= sl;
    for (float up : { 0.0f, 50.0f }) {
        const MEVR_Vec3 a{ loc.x, loc.y, loc.z + up * uu }, e{ loc.x + sx * 60.0f * uu, loc.y + sy * 60.0f * uu, loc.z + up * uu };
        if (!TdFastTraceClear(player, a, e)) return no("no room behind him (a wall within 60 cm)");
    }

    // The sequencer first: it must accept the start before the game is touched.
    mevr::TdInput in{};
    in.start = true; in.variant = v; in.target = enemy; in.targetAlive = true;
    in.headPos = TdCm(b[TdHead], uu); in.playerPos = TdCm(eye, uu);
    in.armPos = TdCm(b[TdRForeArm], uu); in.gunPos = TdCm(b[TdRWeapon], uu);
    const MEVR_Vec3 gunEnd = TdGunEnd(weapon, b[TdRWeapon], uu);
    if (gunEnd.x != 0.0f || gunEnd.y != 0.0f || gunEnd.z != 0.0f) in.gunEnd = TdCm(gunEnd, uu);
    in.dtReal = dtReal;
    g_tdState.reset();
    const mevr::TdOutput first = g_tdState.update(in, g_tdCfg);
    if (!first.justStarted || !first.startReaction) { g_tdState.reset(); return no("the sequencer refused the start"); }

    // His controller into CannedMove, his pawn into move 36 (StartCannedMove does both).
    g_td = TdSession{};
    g_td.player = player; g_td.world = world; g_td.enemy = enemy; g_td.move36 = move36; g_td.mesh = mesh;
    g_td.hisWeapon = weapon; g_td.v = v;
    strncpy_s(g_td.animSet, set, _TRUNCATE);
    memcpy(g_td.bone, bone, sizeof(bone));
    TdZeroMotion();
    struct { int32_t move; uint32_t result; uint32_t pad[6]; } canned{ 36, 0, {} };
    uint8_t state = 0;
    if (!CombatCall(ctl, g_tdFnStartCanned, &canned) || !canned.result ||
        !SafeRead(enemy + g_tdOff.moveState, &state, 1) || state != 36) {
        g_tdState.reset(); g_td = TdSession{};
        Log("[takedown] %p: StartCannedMove(36) %s (move state %u) - shipped VR disarm instead", (void*)enemy,
            canned.result ? "returned true" : "FAILED", state);
        return false;
    }
    // Face the player (front) or away from him (back), as TdMOVE_Disarm aligns him.
    if (g_tdFnLookAt) {
        float ax = back ? sx : -sx, ay = back ? sy : -sy;
        const int32_t faceYaw = (int32_t)(atan2f(ay, ax) * (32768.0f / 3.14159265358979323846f));
        struct { int32_t pitch, yaw, roll; uint32_t pad[5]; } look{ 0, faceYaw, 0, {} };
        CombatCall(move36, g_tdFnLookAt, &look);
    }
    struct { uint32_t name, number, rootMotion, rootRotation; uint32_t pad[4]; } play{ g_tdAnimName[anim], 0, 0, 0, {} };
    CombatCall(move36, g_tdFnPlayStart, &play);
    const uintptr_t node = TdAnimNode();
    uint32_t seq = 0, seqOuter = 0;
    char seqSet[64]{};
    if (node) SafeU32(node + g_tdOff.seqAnim, &seq);
    if (seq >= 0x10000 && SafeU32(seq + g_offOuter, &seqOuter)) ReadObjName(seqOuter, seqSet, sizeof(seqSet));
    if (!node || seq < 0x10000) {
        // Never leave him in move 36 without its animation: nothing would ever end it.
        uint8_t none[32]{};
        if (g_tdFnAbort) CombatCall(move36, g_tdFnAbort, none);
        g_tdState.reset(); g_td = TdSession{};
        Log("*** [takedown] %p: %s did not start (node %p, sequence %p) - aborted his move, shipped VR disarm instead",
            (void*)enemy, kTdAnimNames[anim], (void*)node, (void*)(uintptr_t)seq);
        return false;
    }
    if (strcmp(seqSet, set))
        Log("*** [takedown] %s plays from %s, not %s as resolved - the beat timings may be off", kTdAnimNames[anim],
            seqSet, set);

    TdSlowSave(0, enemy);
    TdSlowSave(1, ctl);
    TdSlowSave(2, weapon);
    g_td.start = loc;
    g_td.floorZ = (b[TdLFoot].z < b[TdRFoot].z ? b[TdLFoot].z : b[TdRFoot].z) - 10.0f * uu;
    memcpy(g_td.lastBone, b, sizeof(b));
    g_td.lastHealth = health;
    g_td.prevBeat = first.beat;
    g_td.anim = anim;
    g_td.soundSet = g_tdSoundScanWorld == world ? TdPickSoundSet(anim, wepCls) : -1;
    if (g_td.soundSet >= 0)
        Log("[takedown] sounds: Faith's %s from %s, %d sounds", kTdAnimNames[anim], g_tdSounds[anim][g_td.soundSet].set,
            g_tdSounds[anim][g_td.soundSet].count);
    else
        Log("[takedown] sounds: none for %s with %s (%s)", kTdAnimNames[anim], wepCls[0] ? wepCls : "no gun",
            InterlockedCompareExchange(&g_tdSoundState, 0, 0) != 2 || g_tdSoundScanWorld != world
                ? "the level's scan has not finished" : "no set of Faith's matches his gun");
    g_td.startMs = NowMs();
    g_td.lastLogMs = g_td.startMs;
    g_takedownPawn = enemy;
    InterlockedExchange(&g_disarmActive, 1);
    TdSetWorld(first);
    TdApplyPace(first);
    const float dh = sqrtf((b[TdHead].x - eye.x) * (b[TdHead].x - eye.x) + (b[TdHead].y - eye.y) * (b[TdHead].y - eye.y)) / uu;
    Log("*** [takedown] START on %s %p (health %d, %s): %s from %s, %d beats, %.2f s | head %.0f cm from the eye,"
        " pacing %s | bones head #%d gun #%d arm #%d of %d", pawnCls, (void*)enemy, health, wepCls[0] ? wepCls : "no gun",
        kTdAnimNames[anim], set, v->beatCount, (double)v->length, (double)dh,
        g_tdPace == kTdPaceRate ? "animation Rate" : g_tdPace == kTdPaceDilation ? "dilation (verified)" : "dilation (measuring)",
        bone[TdHead], bone[TdRWeapon], bone[TdRForeArm], bases.count);
    return true;
}

// ---------------------------------------------------------------- per frame
static void TakedownTick(uintptr_t player, uint32_t weapon, uint32_t world, float dtReal)
{
    const double now = NowMs();
    {
        int health = 1;
        const bool healthOk = g_bhHealthOff >= 0 && SafeRead(player + g_bhHealthOff, &health, 4);
        const char* why = nullptr;
        if (player != g_td.player) why = "the player pawn changed (death or reload)";
        else if (!world || world != g_td.world) why = "the world changed";
        else if (healthOk && health <= 0) why = "the player died";
        else if (!g_disarmChoreo || !g_disarmTakedown || !g_motionHands || g_cutsceneActive || !CurrentViewTargetIsPawn(player))
            why = "the takedown became unavailable (setting, cutscene or view change)";
        if (why) { TdEnd(player, world, why, false); return; }
    }
    // Headset out of focus: everything holds as it is.
    if (g_xrState != XR_SESSION_STATE_FOCUSED) return;

    const float uu = TdUuPerCm();
    MEVR_Vec3 b[TdBoneCount]{};
    int health = 0;
    const int read = TdReadEnemy(g_td.enemy, g_td.bone, b, &health);
    bool alive = read == kDisarmReadOk;
    if (alive) { g_td.readFail = 0; memcpy(g_td.lastBone, b, sizeof(b)); g_td.lastHealth = health; }
    else if (read == kDisarmReadFail && ++g_td.readFail <= 45) { alive = true; memcpy(b, g_td.lastBone, sizeof(b)); }

    P13PoseSnapshot pose{};
    const bool poseOk = ReadP13PoseSnapshot(&pose) && pose.presentFrame > 0 &&
                        g_frames - pose.presentFrame >= 0 && g_frames - pose.presentFrame <= 3;
    if (poseOk) LateReanchorP13Pose(player, &pose);
    MEVR_Vec3 eye{};
    if (poseOk && pose.sampledHeadValid) eye = pose.sampledHead.position;
    else { SafeRead(player + g_offActorLocation, &eye, sizeof(eye)); eye.z += 70.0f * uu; }

    mevr::TdInput in{};
    in.variant = g_td.v;
    in.target = g_td.enemy;
    in.targetAlive = alive;
    in.playerPos = TdCm(eye, uu);
    in.headPos = TdCm(b[TdHead], uu);
    in.armPos = TdCm(b[TdRForeArm], uu);
    in.gunPos = TdCm(b[TdRWeapon], uu);
    uint32_t hisWeapon = 0;
    if (!g_td.handedOver && g_offWeapon >= 0) SafeU32(g_td.enemy + g_offWeapon, &hisWeapon);
    const MEVR_Vec3 end = TdGunEnd(hisWeapon, b[TdRWeapon], uu);
    if (FiniteVec(end) && (end.x != 0.0f || end.y != 0.0f || end.z != 0.0f)) in.gunEnd = TdCm(end, uu);
    // nearPos: his qualifying point horizontally nearest the eye.
    {
        float best = 1e9f;
        auto consider = [&](const MEVR_Vec3& p) {
            const float d = (p.x - eye.x) * (p.x - eye.x) + (p.y - eye.y) * (p.y - eye.y);
            if (d < best) { best = d; in.nearPos = TdCm(p, uu); in.nearValid = true; }
        };
        for (int i : kTdNearBones) if (b[i].z - g_td.floorZ > 90.0f * uu) consider(b[i]);
        for (int i : kTdLegBones) if (b[i].z - g_td.floorZ > 110.0f * uu) consider(b[i]);
        if (g_tdState.gunHand < 0 && !g_td.handedOver) {
            consider(b[TdRWeapon]);
            if (in.gunEnd.x != 0.0f || in.gunEnd.y != 0.0f) consider(end);
        }
    }
    if (poseOk) {
        const P13HandPoseSnapshot* hp[2] = { &pose.left, &pose.right };
        for (int h = 0; h < 2; ++h) {
            MEVR_Vec3 mh{}, mk{};
            if (CombatTraceReadMesh1pHand(h, &mh, &mk)) { in.handValid[h] = true; in.handPos[h] = TdCm(mh, uu); }
            else if (hp[h]->active && hp[h]->worldValid && FiniteVec(hp[h]->worldPosition)) {
                in.handValid[h] = true; in.handPos[h] = TdCm(hp[h]->worldPosition, uu);
            }
            in.handGrip[h] = g_gripValue[h];
            in.handSpeedMs[h] = g_disarmHandSpeed[h];
        }
    }
    // The butt of the long gun the player now holds (the rifle-butt strike).
    if (g_td.created && weapon == g_td.created && g_gun.weapon == weapon && g_gun.buttHand >= 0 &&
        g_frames - g_gun.buttFrame <= 2 && FiniteVec(g_gun.buttWorld)) {
        const int h = g_gun.buttHand;
        in.stockValid[h] = true;
        in.stockPos[h] = TdCm(g_gun.buttWorld, uu);
        if (g_td.prevButtValid && dtReal > 1e-4f)
            in.stockSpeedMs[h] = VecLength({ g_gun.buttWorld.x - g_td.prevButt.x, g_gun.buttWorld.y - g_td.prevButt.y,
                                             g_gun.buttWorld.z - g_td.prevButt.z }) / uu / 100.0f / dtReal;
        g_td.prevButt = g_gun.buttWorld; g_td.prevButtValid = true;
    } else g_td.prevButtValid = false;
    in.hitSeq = g_bhHitSeq;
    in.lastHitHand = g_bhLastHitHand;
    in.lastHitOnTarget = g_bhLastHitPawn == g_td.enemy;
    float anim = -1.0f;
    const uintptr_t node = TdAnimNode();
    if (node && SafeRead(node + g_tdOff.seqTime, &anim, 4) && std::isfinite(anim) && anim >= 0.0f) {
        in.animPosValid = true; in.animPos = anim;
        TdVerifyPace(anim, dtReal);
        if (anim > g_td.soundPos) { TdPlaySounds(g_td.soundPos, anim); g_td.soundPos = anim; }
    }
    in.dtReal = dtReal;

    const mevr::TdOutput out = g_tdState.update(in, g_tdCfg);
    for (int h = 0; h < 2; ++h) if (out.haptic[h]) InterlockedExchange(&g_disarmHapticRequest[h], 1);
    // Before the end check: a hitch can carry the hand-over and the finish into one update.
    if (out.markers & mevr::kTdHandover)
        TdHandOver(player, world, out.gunHand >= 0 ? out.gunHand : out.firstHand >= 0 ? out.firstHand : 1);

    if (out.justEnded) {
        const char* why = out.finished ? "his reaction played to the end"
                        : read == kDisarmReadDead ? "he went down before the end"
                        : !alive ? "he could not be read for 0.5 s"
                        : "cancelled before the first action (the player walked away)";
        TdEnd(player, world, why, out.finished);
        return;
    }
    TdSetWorld(out);
    TdApplyPace(out);
    TdZeroMotion();
    TdApplyShift(player, out.enemyShift, uu);
    TdPublishCue(out, in, uu);

    // The log: every beat done, every freeze reached, every marker, and a status line a second.
    static const char* const kAct[] = { "grip", "pull", "pull down", "strike" };
    static const char* const kTgt[] = { "gun", "head" };
    // 2026-12-02: "camera jitter ... after the first punch" (world-vs-head yaw wobble up to 1.6 deg
    // around the strike freeze). Each action starts a 2 s judder trace unless one is recording.
    if (out.actionDone && g_jtCount == 0) {
        g_jtNext = g_frames;
        Log("[takedown] judder trace started (beat %d done, world %.2fx, his rate %.2f)", g_td.prevBeat,
            (double)out.worldScale, (double)out.enemyRate);
    }
    if (out.actionDone)
        Log("[takedown] beat %d done%s by the %s hand at anim %.3f s", g_td.prevBeat, out.autoAdvanced ? " AUTOMATICALLY (beatAutoSec)" : "",
            out.haptic[0] && !out.haptic[1] ? "LEFT" : out.haptic[1] && !out.haptic[0] ? "RIGHT" : "?", (double)out.animPos);
    if (out.waiting && !g_td.prevWaiting && out.beat >= 0 && out.beat < g_td.v->beatCount) {
        const mevr::TdBeat& bt = g_td.v->beats[out.beat];
        const mevr::TdVec t = mevr::TdState::targetPos(in, bt.target, in.playerPos);
        const float h = sqrtf((t.x - in.playerPos.x) * (t.x - in.playerPos.x) + (t.y - in.playerPos.y) * (t.y - in.playerPos.y));
        Log("[takedown] freeze %d at anim %.3f s (hold %.2f): %s %s - %.0f cm from the eye (%.0f horizontal), shift %.0f cm",
            out.beat, (double)out.animPos, (double)bt.holdAt, kAct[(int)bt.action], kTgt[(int)bt.target],
            (double)mevr::TdState::dist(t, in.playerPos), (double)h,
            (double)sqrtf(out.enemyShift.x * out.enemyShift.x + out.enemyShift.y * out.enemyShift.y));
    }
    if (out.markers) {
        static const char* const kMk[] = { "knee", "stomp", "elbow", "hand-over", "collapse", "rifle-butt", "kick" };
        char list[96] = ""; size_t n = 0;
        for (int i = 0; i < 7; ++i)
            if (out.markers & (1u << i)) n += snprintf(list + n, sizeof(list) - n, "%s%s", n ? ", " : "", kMk[i]);
        Log("[takedown] anim %.3f s: %s", (double)out.animPos, list);
    }
    if (now - g_td.lastLogMs >= 1000.0) {
        g_td.lastLogMs = now;
        float l2w[16]{};
        float meshLag = 0.0f;
        uint32_t mesh = 0; MEVR_Vec3 cur{};
        // Does his mesh follow the Location writes? Mesh origin vs actor, horizontally.
        if (SafeU32(g_td.enemy + g_bhMesh3pOff, &mesh) && mesh >= 0x10000 &&
            SafeRead(mesh + g_bhLocalToWorldOff, l2w, sizeof(l2w)) &&
            SafeRead(g_td.enemy + g_offActorLocation, &cur, sizeof(cur))) {
            meshLag = sqrtf((l2w[12] - cur.x) * (l2w[12] - cur.x) + (l2w[13] - cur.y) * (l2w[13] - cur.y)) / uu;
        }
        Log("[takedown] beat %d%s anim %.3f (asked %.3f) world %.2fx his dilation %.2f shift %.0f cm, mesh origin %.0f cm from his"
            " Location, health %d", out.beat, out.waiting ? " FROZEN" : "", (double)anim, (double)out.animPos,
            (double)out.worldScale, (double)out.enemyDilation,
            (double)sqrtf(out.enemyShift.x * out.enemyShift.x + out.enemyShift.y * out.enemyShift.y), (double)meshLag, health);
    }
    g_td.prevBeat = out.beat;
    g_td.prevWaiting = out.waiting;
}
