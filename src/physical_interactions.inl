// Physical interactions: the game glue. Pure logic lives in physical_interactions.h.
//
// Two threads, one direction each:
//   * the GAME thread (Update1pArms, PhysGameTick) is the only place that calls into Unreal - it
//     asks the game's own barge test, reads the beam's balance factor, and keeps the landing-roll
//     request fresh. It publishes plain numbers.
//   * the PAD thread (PhysPadTick, inside the XInput packet build) reads the player's body and
//     those numbers, and decides which buttons to press. It never calls Unreal.
// Everything the two share sits in g_phys under g_padLock.

static bool SettingBool(const char* v, bool* out);

// ---------------------------------------------------------------- settings
static bool  g_physDoorBarge = true;     // DoorBarge: sprint into a door (or shove it) to barge
static mevr::phys::BalanceInput g_physBalanceInput = mevr::phys::BalanceInput::All;   // BalanceInput
static float g_physBalanceGain = 1.0f;   // BalanceGain, 0.5..2
static bool  g_physHapticBalance = true; // HapticBalance: buzz the hand on the side you are falling
static bool  g_physLandingRoll = true;   // LandingRoll: squat while falling to roll out of the landing
static bool  g_physReachToUse = true;    // ReachToUse: reach an open hand out to press buttons/valves
static bool  g_physDebug = false;        // PhysDebug: per-event and 10 Hz beam logging
// Debug only, never in the shipped ini: teleport the pawn once, to put a test where it is needed.
// PhysDebugTeleport = X Y Z YawDeg [AtSec] - repeatable, up to four hops. AtSec counts seconds of
// Walking with movement input NOT blocked (so a tutorial lock is waited out), default
// PhysDebugTeleportDelay. A hop only applies within 6000 UU of its target, so the front-end
// level's pawn is left alone.
struct PhysTeleportHop { float pos[3]; float yawDeg; float atSec; bool done; };
static PhysTeleportHop g_physHops[4];
static int   g_physHopCount = 0;
static bool  g_physTeleport = false;
static float g_physTeleportDelaySec = 3.0f;        // PhysDebugTeleportDelay
static bool  g_physCensus = false;                 // PhysDebugCensus: list interactable actors once

static bool PhysLoadSetting(const char* key, const char* val)
{
    bool b = false;
    struct { const char* name; bool* target; } switches[] = {
        { "DoorBarge", &g_physDoorBarge }, { "HapticBalance", &g_physHapticBalance },
        { "LandingRoll", &g_physLandingRoll }, { "ReachToUse", &g_physReachToUse },
        { "PhysDebug", &g_physDebug }, { "PhysDebugCensus", &g_physCensus },
        { "CrouchViewHold", &g_crouchViewHold }, { "JumpConfirm", &g_jumpConfirm },
        { "FreeGrip", &g_freeGripCfg.enabled } };
    for (auto& s : switches)
        if (!_stricmp(key, s.name)) { if (!SettingBool(val, &b)) return false; *s.target = b; return true; }
    {   // Free grip tunables: reach to an edge, fling scale, jump-gesture launch floor.
        struct { const char* name; float* target; float lo, hi; } nums[] = {
            { "FreeGripReach", &g_freeGripCfg.reachUU, 4.0f, 40.0f },
            { "FreeGripFlingGain", &g_freeGripCfg.flingGain, 0.5f, 4.0f },
            { "FreeGripBoost", &g_freeGripCfg.boostMinUU, 0.0f, 1200.0f } };
        for (auto& n : nums) {
            if (_stricmp(key, n.name)) continue;
            char* end = nullptr; const float v = strtof(val, &end);
            if (end == val || *end || !(v >= n.lo && v <= n.hi)) return false;
            *n.target = v; return true;
        }
    }
    if (!_stricmp(key, "BalanceInput")) return mevr::phys::parseBalanceInput(val, &g_physBalanceInput);
    if (!_stricmp(key, "BalanceGain")) {
        char* end = nullptr; const float v = strtof(val, &end);
        if (end == val || *end || !(v >= 0.5f && v <= 2.0f)) return false;
        g_physBalanceGain = v; return true;
    }
    if (!_stricmp(key, "PhysDebugTeleport")) {
        float p[5] = { 0, 0, 0, 0, -1.0f };
        if (g_physHopCount >= 4 || sscanf_s(val, "%f %f %f %f %f", &p[0], &p[1], &p[2], &p[3], &p[4]) < 3)
            return false;
        PhysTeleportHop& h = g_physHops[g_physHopCount++];
        for (int i = 0; i < 3; ++i) h.pos[i] = p[i];
        h.yawDeg = p[3]; h.atSec = p[4]; h.done = false;
        g_physTeleport = true;
        return true;
    }
    if (!_stricmp(key, "PhysDebugTeleportDelay")) {
        char* end = nullptr; const float v = strtof(val, &end);
        if (end == val || *end || !(v >= 0.0f && v <= 600.0f)) return false;
        g_physTeleportDelaySec = v; return true;
    }
    return false;
}

// ---------------------------------------------------------------- metadata (background thread)
enum PhysFieldId {
    PFBargeList, PFBargeActor, PFBalanceFactor, PFBalanceDanger, PFRollTrigger,
    PFWorldInfo, PFTimeSeconds, PFPhysics, PFInteractable, PFGame, PFActiveChallenge, PFHealth,
    PFAcceleration, PFCollisionRadius, PFCollisionHeight, PFAvoidLedges, PFAgainstWall, PFPawnAvoidLedges, PFConstrainLook,
    // hands on buttons and valves
    PFTrigType, PFTrigNumRevs, PFTrigCurRev, PFIntTrigger, PFIntEvent, PFIntReverse, PFIntReached,
    PFMoveAnimNode, PFEventSkelMesh, PFEventInteract, PFSkelMeshComp, PFPrimBounds, PFSeqRate, PFSeqTime, PFSeqAnim, PFSeqName,
    PFAnimLength, PFAnimNodeName, PFFieldCount
};
static struct PhysField {
    const char* owner; const char* name; const char* kind; const char* ownerKind;
    int offset; uint32_t mask;
} g_physFields[] = {
    { "TdMove_Barge",   "BargeActorList",  "ArrayProperty",  "Class",        -1, 0 },
    { "BargeHitInfo",   "BargeActor",      "ObjectProperty", "ScriptStruct", -1, 0 },
    { "TdMove_Balance", "BalanceFactor",   "FloatProperty",  "Class",        -1, 0 },
    { "TdMove_Balance", "bIsInDangerMode", "BoolProperty",   "Class",        -1, 0 },
    { "TdPawn",         "RollTriggerTime", "FloatProperty",  "Class",        -1, 0 },
    { "Actor",          "WorldInfo",       "ObjectProperty", "Class",        -1, 0 },
    { "WorldInfo",      "TimeSeconds",     "FloatProperty",  "Class",        -1, 0 },
    { "Actor",          "Physics",         "ByteProperty",   "Class",        -1, 0 },
    { "Actor",          "bInteractable",   "BoolProperty",   "Class",        -1, 0 },
    { "WorldInfo",      "Game",            "ObjectProperty", "Class",        -1, 0 },
    { "TdSPTutorialGame", "ActiveMovementChallenge", "ByteProperty", "Class", -1, 0 },
    { "Pawn",           "Health",          "IntProperty",    "Class",        -1, 0 },
    { "Actor",          "Acceleration",    "StructProperty", "Class",        -1, 0 },
    { "CylinderComponent", "CollisionRadius", "FloatProperty", "Class",      -1, 0 },
    { "CylinderComponent", "CollisionHeight", "FloatProperty", "Class",      -1, 0 },
    // "TdMove*": declared on the moves' common base, whatever it is called - any TdMove class.
    { "TdMove*",        "bAvoidLedges",    "BoolProperty",   "Class",        -1, 0 },
    { "TdMove*",        "bEnableAgainstWall", "BoolProperty", "Class",       -1, 0 },
    { "Pawn",           "bAvoidLedges",    "BoolProperty",   "Class",        -1, 0 },
    { "TdMove*",        "bConstrainLook",  "BoolProperty",   "Class",        -1, 0 },
    { "TdTrigger",      "TriggerType",     "ByteProperty",   "Class",        -1, 0 },
    { "TdTrigger",      "NumberOfRevs",    "IntProperty",    "Class",        -1, 0 },
    { "TdTrigger",      "CurrentRev",      "IntProperty",    "Class",        -1, 0 },
    { "TdMove_Interact", "CurrentTrigger", "ObjectProperty", "Class",        -1, 0 },
    { "TdMove_Interact", "CurrentEvent",   "ObjectProperty", "Class",        -1, 0 },
    { "TdMove_Interact", "bReverseRev",    "BoolProperty",   "Class",        -1, 0 },
    { "TdMove_Interact", "bReachedTrigger", "BoolProperty",  "Class",        -1, 0 },
    { "TdMove",         "CurrentCustomAnimNode", "ObjectProperty", "Class",  -1, 0 },
    { "SeqEvent_TdUsed", "InteractSkelMeshRef", "ObjectProperty", "Class",   -1, 0 },
    { "SeqEvent_TdUsed", "bInteract",      "BoolProperty",   "Class",        -1, 0 },
    { "SkeletalMeshActor", "SkeletalMeshComponent", "ComponentProperty", "Class", -1, 0 },
    { "PrimitiveComponent", "Bounds",      "StructProperty", "Class",        -1, 0 },
    { "AnimNodeSequence", "Rate",          "FloatProperty",  "Class",        -1, 0 },
    { "AnimNodeSequence", "CurrentTime",   "FloatProperty",  "Class",        -1, 0 },
    { "AnimNodeSequence", "AnimSeq",       "ObjectProperty", "Class",        -1, 0 },
    { "AnimNodeSequence", "AnimSeqName",   "NameProperty",   "Class",        -1, 0 },
    { "AnimSequence",   "SequenceLength",  "FloatProperty",  "Class",        -1, 0 },
    { "AnimNode",       "NodeName",        "NameProperty",   "Class",        -1, 0 },
};
static_assert(sizeof(g_physFields) / sizeof(g_physFields[0]) == PFFieldCount, "g_physFields order");
// Training "Turn 180" override: the tutorial game's own challenge-completed function
// (TdSPTutorialGame, state WalkThrough) and its Pawn/Controller parameter offsets.
static uintptr_t g_tutChallengeDoneFn = 0;
static int g_tutDoneArgPawn = -1;
static int g_tutDoneArgCtl = -1;
static bool g_tutShoveLaunched = false;   // set by the shove handshake, consumed by PhysGameTick
static const uint8_t kTutEmcTurn180 = 15; // TdSPTutorialGame.EMovementChallenge::EMC_Turn180
static uintptr_t g_physBargeCanDoMove = 0;
static int g_physBargeRetOffset = -1;
static uint32_t g_physBargeRetMask = 0;
static uintptr_t g_wcSetMoveFn = 0;
static int g_wcSetMoveArgOff = -1;
static int g_wcSetMoveRetOff = -1;
static uint32_t g_wcSetMoveRetMask = 0;
static bool g_wcSetMoveFault = false;
static volatile LONG g_physMetadataReady = 0;   // 1 ready, -1 unavailable
static volatile LONG g_physRetryInFlight = 0;
static volatile LONG g_physMetadataEpoch = 0;   // incremented on each completed PhysResolveMetadata
static bool g_physCallFault = false;
static uintptr_t g_physActivateLinkFn = 0;   // TdMove_Interact.ActivateOutputLink(int)
static int g_physActivateLinkArg = -1;
static uintptr_t g_physAddValveRollFn = 0;   // TdValveSkeletalMeshActor.AddValveRoll(int)
static int g_physAddValveRollArg = -1;

static void PhysResolveMetadata()
{
    const double started = NowMs();
    uint32_t data = 0, count = 0;
    if (g_offOuter < 0 || g_offPropOff < 0 || g_offBoolMask < 0 ||
        !SafeU32(g_gobjAddr, &data) || !SafeU32(g_gobjAddr + 4, &count) || count > 2000000) {
        InterlockedExchange(&g_physMetadataReady, -1);
        Log("[phys] metadata unavailable: object model not derived");
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t object = 0, outer = 0, cls = 0, ownerClass = 0;
        char name[80]{}, owner[80]{}, kind[48]{}, ownerKind[48]{};
        if (!SafeU32(data + i * 4, &object) || object < 0x10000 || !ReadObjName(object, name, sizeof(name)))
            continue;
        bool wanted = !strcmp(name, "CanDoMove") || !strcmp(name, "SetMove") ||
                      !strcmp(name, "ChallegeCompleted") ||   // sic: the game's own spelling
                      !strcmp(name, "ActivateOutputLink") || !strcmp(name, "AddValveRoll");
        for (const auto& f : g_physFields) if (!strcmp(f.name, name)) wanted = true;
        if (!wanted || !SafeU32(object + g_offOuter, &outer) || !ReadObjName(outer, owner, sizeof(owner)) ||
            !SafeU32(outer + kUObjectClassOff, &ownerClass) || !ReadObjName(ownerClass, ownerKind, sizeof(ownerKind)) ||
            !SafeU32(object + kUObjectClassOff, &cls) || !ReadObjName(cls, kind, sizeof(kind)))
            continue;
        if (!strcmp(name, "CanDoMove") && !strcmp(owner, "TdMove_Barge") && !strcmp(kind, "Function") &&
            !strcmp(ownerKind, "Class")) {
            g_physBargeCanDoMove = object;
            continue;
        }
        if (!strcmp(name, "SetMove") && !strcmp(owner, "TdPawn") && !strcmp(kind, "Function") &&
            !strcmp(ownerKind, "Class")) {
            g_wcSetMoveFn = object;
            continue;
        }
        if (!strcmp(name, "ActivateOutputLink") && !strcmp(owner, "TdMove_Interact") &&
            !strcmp(kind, "Function") && !strcmp(ownerKind, "Class")) {
            g_physActivateLinkFn = object;
            continue;
        }
        if (!strcmp(name, "AddValveRoll") && !strcmp(owner, "TdValveSkeletalMeshActor") &&
            !strcmp(kind, "Function") && !strcmp(ownerKind, "Class")) {
            g_physAddValveRollFn = object;
            continue;
        }
        if (!strcmp(name, "ChallegeCompleted") && !strcmp(owner, "WalkThrough") &&
            !strcmp(kind, "Function") && !strcmp(ownerKind, "State")) {
            uint32_t stateOuter = 0;
            if (SafeU32(outer + g_offOuter, &stateOuter) && ObjNameIs(stateOuter, "TdSPTutorialGame"))
                g_tutChallengeDoneFn = object;
            continue;
        }
        for (auto& f : g_physFields) {
            const size_t ol = strlen(f.owner);
            const bool ownerOk = (ol && f.owner[ol - 1] == '*') ? !strncmp(f.owner, owner, ol - 1)
                                                                 : !strcmp(f.owner, owner);
            if (strcmp(f.name, name) || !ownerOk || strcmp(f.kind, kind) || strcmp(f.ownerKind, ownerKind))
                continue;
            if (f.offset >= 0) continue;   // first match wins (a wildcard owner can match twice)
            uint32_t offset = 0, mask = 0;
            if (!SafeU32(object + g_offPropOff, &offset) || offset >= 0x8000) continue;
            if (!strcmp(kind, "BoolProperty") &&
                (!SafeU32(object + g_offBoolMask, &mask) || !mask || (mask & (mask - 1)))) continue;
            f.offset = (int)offset; f.mask = mask;
        }
    }
    // CanDoMove takes no arguments; its ReturnValue is a bitfield bool whose offset and mask are
    // read from the function's own property chain rather than assumed.
    if (g_physBargeCanDoMove) {
        uint32_t flags = 0;
        SafeU32(g_physBargeCanDoMove + 0x90, &flags);
        for (int head : { 0x4C, 0x70 }) {
            uint32_t cur = 0;
            if (g_physBargeRetOffset >= 0 || !SafeU32(g_physBargeCanDoMove + head, &cur)) continue;
            for (int n = 0; cur >= 0x10000 && n < 32; ++n) {
                uint32_t owner = 0, cls = 0, off = 0, mask = 0, next = 0;
                if (!SafeU32(cur + g_offOuter, &owner) || owner != g_physBargeCanDoMove) break;
                if (ObjNameIs(cur, "ReturnValue") && SafeU32(cur + kUObjectClassOff, &cls) &&
                    ObjNameIs(cls, "BoolProperty") && SafeU32(cur + g_offPropOff, &off) && off < 256 &&
                    SafeU32(cur + g_offBoolMask, &mask) && mask && !(mask & (mask - 1))) {
                    g_physBargeRetOffset = (int)off; g_physBargeRetMask = mask; break;
                }
                if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
                cur = next;
            }
        }
        Log("[phys] TdMove_Barge.CanDoMove %p flags %08X: ReturnValue +%d mask %08X%s",
            (void*)g_physBargeCanDoMove, flags, g_physBargeRetOffset, g_physBargeRetMask,
            (flags & 0x400) ? "  (NATIVE - not expected)" : "");
        if (flags & 0x400) g_physBargeCanDoMove = 0;
    }
    if (g_wcSetMoveFn) {
        uint32_t flags = 0;
        SafeU32(g_wcSetMoveFn + 0x90, &flags);
        for (int head : { 0x4C, 0x70 }) {
            uint32_t cur = 0;
            if (g_wcSetMoveArgOff >= 0 || !SafeU32(g_wcSetMoveFn + head, &cur)) continue;
            for (int n = 0; cur >= 0x10000 && n < 32; ++n) {
                uint32_t owner = 0, cls = 0, off = 0, mask = 0, next = 0;
                if (!SafeU32(cur + g_offOuter, &owner) || owner != g_wcSetMoveFn) break;
                if (SafeU32(cur + kUObjectClassOff, &cls) && SafeU32(cur + g_offPropOff, &off) && off < 256) {
                    if (g_wcSetMoveArgOff < 0 && ObjNameIs(cls, "ByteProperty")) {
                        g_wcSetMoveArgOff = (int)off;
                    } else if (ObjNameIs(cur, "ReturnValue") && ObjNameIs(cls, "BoolProperty") &&
                               SafeU32(cur + g_offBoolMask, &mask) && mask && !(mask & (mask - 1))) {
                        g_wcSetMoveRetOff = (int)off; g_wcSetMoveRetMask = mask;
                    }
                }
                if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
                cur = next;
            }
        }
        Log("[wallclimb] TdPawn.SetMove %p flags %08X: NewMove +%d ReturnValue +%d mask %08X",
            (void*)g_wcSetMoveFn, flags, g_wcSetMoveArgOff, g_wcSetMoveRetOff, g_wcSetMoveRetMask);
    }
    if (g_tutChallengeDoneFn) {
        uint32_t flags = 0;
        SafeU32(g_tutChallengeDoneFn + 0x90, &flags);
        for (int head : { 0x4C, 0x70 }) {
            uint32_t cur = 0;
            if ((g_tutDoneArgPawn >= 0 && g_tutDoneArgCtl >= 0) || !SafeU32(g_tutChallengeDoneFn + head, &cur))
                continue;
            for (int n = 0; cur >= 0x10000 && n < 32; ++n) {
                uint32_t owner = 0, cls = 0, off = 0, next = 0;
                if (!SafeU32(cur + g_offOuter, &owner) || owner != g_tutChallengeDoneFn) break;
                if (SafeU32(cur + kUObjectClassOff, &cls) && ObjNameIs(cls, "ObjectProperty") &&
                    SafeU32(cur + g_offPropOff, &off) && off < 256) {
                    if (ObjNameIs(cur, "Pawn")) g_tutDoneArgPawn = (int)off;
                    else if (ObjNameIs(cur, "Controller")) g_tutDoneArgCtl = (int)off;
                }
                if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
                cur = next;
            }
        }
        Log("[tutorial] TdSPTutorialGame.WalkThrough.ChallegeCompleted %p flags %08X: Pawn +%d Controller +%d%s",
            (void*)g_tutChallengeDoneFn, flags, g_tutDoneArgPawn, g_tutDoneArgCtl,
            (flags & 0x400) ? "  (NATIVE - not expected)" : "");
        if ((flags & 0x400) || g_tutDoneArgPawn < 0 || g_tutDoneArgCtl < 0) g_tutChallengeDoneFn = 0;
    } else {
        Log("[tutorial] TdSPTutorialGame.WalkThrough.ChallegeCompleted not found; Turn180 override off");
    }
    if (g_physActivateLinkFn) {
        for (int head : { 0x4C, 0x70 }) {
            uint32_t cur = 0;
            if (g_physActivateLinkArg >= 0 || !SafeU32(g_physActivateLinkFn + head, &cur)) continue;
            for (int n = 0; cur >= 0x10000 && n < 32; ++n) {
                uint32_t owner = 0, cls = 0, off = 0, next = 0;
                if (!SafeU32(cur + g_offOuter, &owner) || owner != g_physActivateLinkFn) break;
                if (SafeU32(cur + kUObjectClassOff, &cls) && ObjNameIs(cls, "IntProperty") &&
                    SafeU32(cur + g_offPropOff, &off) && off < 256) { g_physActivateLinkArg = (int)off; break; }
                if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
                cur = next;
            }
        }
        Log("[phys-button] TdMove_Interact.ActivateOutputLink %p: OutputLinkNumber +%d",
            (void*)g_physActivateLinkFn, g_physActivateLinkArg);
        if (g_physActivateLinkArg < 0) g_physActivateLinkFn = 0;
    } else {
        Log("*** [phys-button] TdMove_Interact.ActivateOutputLink not found - buttons play the game's own press");
    }
    if (g_physAddValveRollFn) {
        for (int head : { 0x4C, 0x70 }) {
            uint32_t cur = 0;
            if (g_physAddValveRollArg >= 0 || !SafeU32(g_physAddValveRollFn + head, &cur)) continue;
            for (int n = 0; cur >= 0x10000 && n < 32; ++n) {
                uint32_t owner = 0, cls = 0, off = 0, next = 0;
                if (!SafeU32(cur + g_offOuter, &owner) || owner != g_physAddValveRollFn) break;
                if (SafeU32(cur + kUObjectClassOff, &cls) && ObjNameIs(cls, "IntProperty") &&
                    SafeU32(cur + g_offPropOff, &off) && off < 256) { g_physAddValveRollArg = (int)off; break; }
                if (!SafeU32(cur + g_offNext, &next) || next == cur) break;
                cur = next;
            }
        }
        Log("[phys-valve] TdValveSkeletalMeshActor.AddValveRoll %p: RollValue +%d",
            (void*)g_physAddValveRollFn, g_physAddValveRollArg);
        if (g_physAddValveRollArg < 0) g_physAddValveRollFn = 0;
    } else {
        Log("*** [phys-valve] TdValveSkeletalMeshActor.AddValveRoll not found - valves use Interact anim");
    }
    for (const auto& f : g_physFields)
        Log("[phys] %s::%s offset=%d mask=%08X", f.owner, f.name, f.offset, f.mask);
    InterlockedIncrement(&g_physMetadataEpoch);
    InterlockedExchange(&g_physMetadataReady, 1);
    Log("[perf] physical-interaction metadata took %.1f ms (background thread)", NowMs() - started);
}

static DWORD WINAPI PhysRetryMetadataThread(LPVOID)
{
    PhysResolveMetadata();
    InterlockedExchange(&g_physRetryInFlight, 0);
    return 0;
}

static bool PhysRead(uintptr_t object, int field, void* value, size_t bytes)
{
    return object && g_physFields[field].offset >= 0 && SafeRead(object + g_physFields[field].offset, value, bytes);
}
static bool PhysBool(uintptr_t object, int field, bool* value)
{
    uint32_t bits = 0;
    if (!g_physFields[field].mask || !PhysRead(object, field, &bits, 4)) return false;
    *value = (bits & g_physFields[field].mask) != 0;
    return true;
}
// Two of the game's flags, turned off for the player (2026-11-28; checked against the game's
// own script, TdMove_Crouch / TdMove_Walking / TdPawn):
//  * Vents. "its literally ANY vent exit, it wont let me walk past it, feels like a wall is in
//    place". While crouched the game sets the PAWN's bAvoidLedges (stop at any drop) to "the
//    crouch button is held". On a pad you let go inside a vent - Faith stays down for lack of
//    headroom - and can then drop out of the exit. Head-height crouching holds the button for as
//    long as the head is low, which is the whole vent, so every exit was a wall. While in Crouch
//    the pawn's flag is kept off (PhysCrouchLedgesTick), as it is after letting go of the button.
//    The crouch move's own default flag is cleared too.
//  * Walls. "when i get close to a wall faith automatically places her hand against it and that
//    takes control of my hands, please disable that". Walking, Crouch and LedgeWalk set
//    bEnableAgainstWall, which lets the game raise AgainstWallState and IK the hands onto the
//    wall. Cleared on every move.
// Re-checked every 2 s: a move the game re-creates or re-defaults gets it again.
static void PhysCrouchLedgesTick(uintptr_t pawn, int moveState)
{
    static long s_cleared = 0;
    if (moveState != mevr::phys::move::Crouch) return;
    const PhysField& f = g_physFields[PFPawnAvoidLedges];
    if (f.offset < 0 || !f.mask) return;
    uint32_t bits = 0;
    if (!SafeU32(pawn + f.offset, &bits) || !(bits & f.mask)) return;
    __try { *(volatile uint32_t*)(pawn + f.offset) = bits & ~f.mask; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (++s_cleared <= 3 || s_cleared % 500 == 0)
        Log("[moves] crouched with the pawn's bAvoidLedges set (crouch held) - cleared (#%ld): a vent exit is"
            " not a wall", s_cleared);
}

// Look clamps. "i dont ever want the users view to be controlled other than in certain situations
// such as in cutscenes, heck even ledge walking doesnt let me look around freely" (2026-11-28).
// Many moves set bConstrainLook, and TdMove.UpdateViewRotation then clamps the controller's view
// to a window around the body: LedgeWalk yaw +-55 deg, Slide +-55 deg yaw and pitch, Crouch
// pitch +-77, Balance, Barge, Grab, Climb, ZipLine, Melee and more. The headset still shows the
// head (the rotation locks correct the matrix), but the game's own view - the body, the arms, the
// aim and what it decides is on screen - stopped at the clamp, which is the wonky gap the player
// saw. Cleared on every move every 2 s (PhysMoveFlagsTick) and on the current move every tick,
// because TdMove_Grab switches its own flag on and off while it runs. Not during a cutscene.
static void PhysLookFreeTick(uintptr_t pawn, int moveState)
{
    static long s_cleared = 0;
    const PhysField& f = g_physFields[PFConstrainLook];
    if (f.offset < 0 || !f.mask || g_cutsceneActive || moveState == 93) return;
    uintptr_t move = 0;
    char kind[64] = "";
    if (!ReadMoveClassName(pawn, moveState, kind, sizeof(kind), &move) || !move) return;
    uint32_t bits = 0;
    if (!SafeU32(move + f.offset, &bits) || !(bits & f.mask)) return;
    __try { *(volatile uint32_t*)(move + f.offset) = bits & ~f.mask; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (++s_cleared <= 5 || s_cleared % 500 == 0)
        Log("[moves] %s turned its look clamp on - cleared (#%ld): the head stays free", kind, s_cleared);
}

static void PhysMoveFlagsTick(uintptr_t pawn)
{
    static uintptr_t s_pawn = 0;
    static LONG s_epoch = -1;
    static double s_last = 0.0;
    static double s_lastRetry = 0.0;
    static int s_retries = 0;
    static bool s_missingSaid = false;
    const double now = NowMs();
    const LONG curEpoch = InterlockedCompareExchange(&g_physMetadataEpoch, 0, 0);
    // If initial background PhysResolveMetadata ran mid-level-load and missed core fields,
    // retry on a background thread once a live pawn is present so balance haptics, wall-hand
    // suppression, vent lips, and look clamps recover automatically.
    const bool coreMissing = g_physFields[PFBalanceFactor].offset < 0 ||
                             g_physFields[PFAgainstWall].offset < 0 ||
                             g_physFields[PFConstrainLook].offset < 0;
    if (coreMissing && s_retries < 3 && now - s_lastRetry >= 2000.0 &&
        InterlockedCompareExchange(&g_physRetryInFlight, 1, 0) == 0) {
        s_lastRetry = now;
        ++s_retries;
        Log("[phys] core metadata missing (BalanceFactor=%d bEnableAgainstWall=%d bConstrainLook=%d)"
            " - scheduling background retry #%d",
            g_physFields[PFBalanceFactor].offset, g_physFields[PFAgainstWall].offset,
            g_physFields[PFConstrainLook].offset, s_retries);
        HANDLE th = CreateThread(nullptr, 0, PhysRetryMetadataThread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
        else InterlockedExchange(&g_physRetryInFlight, 0);
    }
    const bool fresh = (pawn != s_pawn) || (curEpoch != s_epoch);
    if (!fresh && now - s_last < 2000.0) return;
    const PhysField& av = g_physFields[PFAvoidLedges];
    const PhysField& aw = g_physFields[PFAgainstWall];
    const PhysField& pa = g_physFields[PFPawnAvoidLedges];
    const PhysField& cl = g_physFields[PFConstrainLook];
    if (fresh)
        Log("[moves] fields: move bAvoidLedges +%d/%08X, move bEnableAgainstWall +%d/%08X, pawn bAvoidLedges +%d/%08X,"
            " move bConstrainLook +%d/%08X",
            av.offset, av.mask, aw.offset, aw.mask, pa.offset, pa.mask, cl.offset, cl.mask);
    if ((av.offset < 0 || !av.mask) && (aw.offset < 0 || !aw.mask)) {
        s_pawn = pawn;
        s_epoch = curEpoch;
        s_last = now;
        if (!s_missingSaid) {
            s_missingSaid = true;
            Log("*** [moves] bAvoidLedges / bEnableAgainstWall not found - vent lips and wall hands left as the game has them");
        }
        return;
    }
    s_pawn = pawn;
    s_epoch = curEpoch;
    s_last = now;
    char avList[400] = "", awList[600] = "", clList[1200] = "";
    int avN = 0, awN = 0, clN = 0;
    for (int st = 0; st < 128; ++st) {
        uintptr_t move = 0;
        char kind[64] = "";
        if (!ReadMoveClassName(pawn, st, kind, sizeof(kind), &move) || !move) continue;
        auto clearBit = [&](const PhysField& f, bool want, char* list, size_t cap, int* count) {
            if (!want || f.offset < 0 || !f.mask) return;
            uint32_t bits = 0;
            if (!SafeU32(move + f.offset, &bits) || !(bits & f.mask)) return;
            __try { *(volatile uint32_t*)(move + f.offset) = bits & ~f.mask; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return; }
            ++*count;
            const size_t l = strlen(list);
            if (l + strlen(kind) + 3 < cap) _snprintf(list + l, cap - l, "%s%s", l ? ", " : "", kind);
        };
        clearBit(av, st == mevr::phys::move::Crouch, avList, sizeof(avList), &avN);
        clearBit(aw, true, awList, sizeof(awList), &awN);
        clearBit(cl, !g_cutsceneActive && st != 93, clList, sizeof(clList), &clN);
    }
    if (fresh || avN || awN)
        Log("*** [moves] %s: bAvoidLedges off on %d (%s) - a crouched body can step out of a vent;"
            " bEnableAgainstWall off on %d (%s) - no automatic hand on walls",
            fresh ? "new pawn" : "re-applied", avN, avN ? avList : "already off", awN, awN ? awList : "already off");
    if (fresh || clN)
        Log("*** [moves] %s: bConstrainLook off on %d (%s) - no move clamps where the head can look",
            fresh ? "new pawn" : "re-applied", clN, clN ? clList : "already off");
}

// ---------------------------------------------------------------- shared state
struct PhysShared {
    // game thread -> pad thread
    double bargeAskedAt = -1.0;   // seconds (NowMs/1000) of the last answer
    bool   bargeYes = false;
    int    bargeYesRun = 0;
    float  speed2D = 0.0f, forwardDot = 0.0f;
    bool   armed = false;
    bool   balanceValid = false;
    float  balanceFactor = 0.0f;
    bool   balanceDanger = false;
    bool   falling = false;       // Physics == PHYS_Falling
    long   useRequests = 0;       // a hand pressed a button or grabbed a valve: tap Use
    bool   physicalTargets = false;   // this level's buttons/valves are known: no reach gesture
    // pad thread -> game thread
    bool   shoveRecent = false;
    bool   rollArmed = false;
};
static PhysShared g_phys;

static PhysShared PhysSnapshot()
{
    PhysShared s;
    if (!g_padLockReady) return s;
    EnterCriticalSection(&g_padLock); s = g_phys; LeaveCriticalSection(&g_padLock);
    return s;
}

// ---------------------------------------------------------------- game thread
static void PhysCensus(uintptr_t pawn)
{
    uint32_t data = 0, count = 0;
    if (g_physFields[PFInteractable].mask == 0 || g_offActorLocation < 0 ||
        !SafeU32(g_gobjAddr, &data) || !SafeU32(g_gobjAddr + 4, &count)) return;
    float me[3] = {};
    SafeRead(pawn + g_offActorLocation, me, 12);
    const double started = NowMs();
    int listed = 0, total = 0;
    Log("[phys-census] interactable actors (barge/kick candidates), pawn at (%.0f %.0f %.0f):", me[0], me[1], me[2]);
    for (uint32_t i = 0; i < count && listed < 80; ++i) {
        uint32_t obj = 0, vt = 0;
        if (!SafeU32(data + i * 4, &obj) || obj < 0x10000 || !SafeU32(obj, &vt) || !InModule(vt)) continue;
        if (!IsAOfClass(obj, "Actor")) continue;
        bool interactable = false;
        if (!PhysBool(obj, PFInteractable, &interactable) || !interactable) continue;
        char name[96] = "?", cls[96] = "?";
        if (!ReadObjName(obj, name, sizeof(name)) || strncmp(name, "Default__", 9) == 0) continue;
        ReadClassName(obj, cls, sizeof(cls));
        ++total;
        if (IsAOfClass(obj, "Pawn")) continue;
        float p[3] = {}; int32_t r[3] = {};
        if (!SafeRead(obj + g_offActorLocation, p, 12)) continue;
        if (g_offActorRotation >= 0) SafeRead(obj + g_offActorRotation, r, 12);
        const float dx = p[0] - me[0], dy = p[1] - me[1], dz = p[2] - me[2];
        Log("[phys-census]   %-24s %-24s at (%8.0f %8.0f %8.0f) yaw %6.1f  %6.0f UU away", cls, name, p[0], p[1],
            p[2], (float)(r[1] & 0xFFFF) * 360.0f / 65536.0f, sqrtf(dx * dx + dy * dy + dz * dz));
        ++listed;
    }
    Log("[phys-census] %d interactable actors, %d non-pawn listed, %.0f ms (debug only)", total, listed,
        NowMs() - started);
}

static void PhysDebugTeleportTick(uintptr_t pawn, int moveState)
{
    static uintptr_t lastPawn = 0;
    static double freeSince = -1.0, lastHop = -1.0;
    if (!g_physTeleport || g_offActorLocation < 0) return;
    const double now = NowMs() / 1000.0;
    if (pawn != lastPawn) { lastPawn = pawn; freeSince = -1.0; }
    // The first hop waits for movement to have been allowed CONTINUOUSLY for its time: a tutorial
    // releases and re-locks movement between its steps, and moving the pawn in the middle of one
    // strands the tutorial. Later hops count from the previous hop and only need the pawn to be
    // walking freely at that moment (a hop that comes due on a beam waits).
    const bool free = moveState == mevr::phys::move::Walking && !g_moveInputBlocked;
    if (!free) { freeSince = -1.0; return; }
    if (freeSince < 0.0) freeSince = now;
    float before[3] = {};
    if (!SafeRead(pawn + g_offActorLocation, before, 12)) return;
    for (int i = 0; i < g_physHopCount; ++i) {
        PhysTeleportHop& h = g_physHops[i];
        if (h.done) continue;
        const float at = h.atSec >= 0.0f ? h.atSec : g_physTeleportDelaySec;
        const double waited = lastHop < 0.0 ? now - freeSince : now - lastHop;
        if (waited < at) return;                     // hops run in order
        const float dx = before[0] - h.pos[0], dy = before[1] - h.pos[1], dz = before[2] - h.pos[2];
        if (dx * dx + dy * dy + dz * dz > 6000.0f * 6000.0f) return;
        h.done = true;
        lastHop = now;
        __try {
            memcpy((void*)(pawn + g_offActorLocation), h.pos, 12);
            if (g_offVelocity >= 0) { const float zero[3] = { 0, 0, 0 }; memcpy((void*)(pawn + g_offVelocity), zero, 12); }
            if (g_offActorRotation >= 0) {
                const int32_t yaw = (int32_t)(h.yawDeg * 65536.0f / 360.0f);
                *(int32_t*)(pawn + g_offActorRotation + 4) = yaw;
                if (g_playerCtl) *(int32_t*)(g_playerCtl + g_offActorRotation + 4) = yaw;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log("*** [phys] debug teleport FAULTED");
            return;
        }
        Log("*** [phys] DEBUG TELEPORT %d (%.0f %.0f %.0f) -> (%.0f %.0f %.0f) yaw %.0f deg after %.1f s",
            i + 1, before[0], before[1], before[2], h.pos[0], h.pos[1], h.pos[2], h.yawDeg, waited);
        return;
    }
}

static bool PhysAskBarge(uintptr_t pawn, uintptr_t* hitActor)
{
    *hitActor = 0;
    uintptr_t move = 0; char kind[64] = "";
    if (!ReadMoveClassName(pawn, mevr::phys::move::Barge, kind, sizeof(kind), &move) || !move ||
        strcmp(kind, "TdMove_Barge")) return false;
    if (g_peSlot == -1) DumpVtableSlots(pawn, "phys pawn", move, "phys barge move", 120);
    uint32_t vt = 0, pe = 0;
    if (g_physCallFault || g_peSlot < 0 || !g_physBargeCanDoMove || g_physBargeRetOffset < 0 ||
        !SafeU32(move, &vt) || !SafeU32(vt + g_peSlot * 4, &pe) || pe < g_textLo || pe >= g_textHi) return false;
    // Poisoned, so "did not answer" is distinguishable from "answered no".
    alignas(16) unsigned char parms[256];
    memset(parms, 0xCD, sizeof(parms));
    __try {
        ((PkProcessEventFn)pe)((void*)move, (void*)g_physBargeCanDoMove, parms, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_physCallFault = true;
        Log("*** [phys] barge test faulted; door barge disabled for this run");
        return false;
    }
    const uint32_t r = *(const uint32_t*)(parms + g_physBargeRetOffset);
    if (r == 0xCDCDCDCDu) return false;
    if (!(r & g_physBargeRetMask)) return false;
    // Yes - and the game has just filled its list of what it would hit. Read the first entry: a
    // barge at a PERSON is a melee attack, and that stays the player's decision (motion punch).
    struct { uint32_t data; int32_t count; int32_t max; } list{};
    uint32_t actor = 0;
    if (!PhysRead(move, PFBargeList, &list, sizeof(list)) || list.count <= 0 || list.count > 64 ||
        g_physFields[PFBargeActor].offset < 0 ||
        !SafeU32(list.data + g_physFields[PFBargeActor].offset, &actor) || actor < 0x10000) return false;
    *hitActor = actor;
    return !IsAOfClass(actor, "Pawn");
}

// ---------------------------------------------------------------- hands on buttons and valves
//
// The design is written up in physical_interactions.h. Here:
//   * a background GObjects walk lists the level's TdTriggers (buttons and valves) and, for each
//     TdValveSkeletalMeshActor, the AnimNodeSequence that turns its wheel;
//   * every game tick, the player's hand points are tested against the buttons near the pawn
//     and a gripping hand against the valve wheels. A press or a grab asks the pad thread for a
//     Use tap (g_phys.useRequests); the game then validates it and starts TdMove_Interact;
//   * a BUTTON's Interact is cut short on the first tick: its outputs 0 (the press) and 3 (done)
//     are fired through the move's own ActivateOutputLink, the move ends, and the pawn and view
//     go back to where the player was standing - no walk-up, no canned press;
//   * a VALVE's Interact runs, but its animation clock (Faith's node and the wheel's node) only
//     moves as far as the player's hands have turned the wheel, and Faith's arms are left on the
//     controllers. The game still counts the revolutions and fires the level's outputs.
static const int kPhysMaxTriggers = 256, kPhysMaxValves = 32;
static uintptr_t      g_physScanTrig[kPhysMaxTriggers];         // written by the scan thread
static uintptr_t      g_physScanValve[kPhysMaxValves][2];        // actor, wheel anim node
static volatile LONG  g_physScanTrigCount = 0, g_physScanValveCount = 0;
static volatile LONG  g_physTrigScan = 0;                        // 0 idle, 1 running, 2 published
static uintptr_t      g_physTrig[kPhysMaxTriggers];              // game thread copies
static int            g_physTrigCount = 0;
static uintptr_t      g_physValve[kPhysMaxValves][2];
static int            g_physValveCount = 0;
static bool           g_physInteractFault = false;

static DWORD WINAPI PhysTriggerScanThread(LPVOID)
{
    const double started = NowMs();
    uint32_t data = 0, count = 0;
    LONG nt = 0, nv = 0;
    uintptr_t comp[kPhysMaxValves] = {};
    int types[4] = { 0, 0, 0, 0 }, nodes = 0;
    const int compOff = g_physFields[PFSkelMeshComp].offset;
    if (g_gobjAddr && SafeU32(g_gobjAddr, &data) && SafeU32(g_gobjAddr + 4, &count) && count < 2000000) {
        // 2026-12-04: the slot array in chunks, and each distinct class's name read once (it was read
        // up to three times per object, a character per call - 3.9-4.4 s a scan).
        std::vector<uint32_t> objects;
        ObjIndexReadArray(data, count, objects);
        std::unordered_map<uint32_t, uint8_t> kindOf;   // class -> 0 other, 1 trigger, 2 valve
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t obj = objects[i], cls = 0;
            if (obj < 0x10000 || !SafeU32(obj + kUObjectClassOff, &cls) || cls < 0x10000) continue;
            auto known = kindOf.find(cls);
            if (known == kindOf.end())
                known = kindOf.emplace(cls, (uint8_t)(ObjNameIs(cls, "TdTrigger") || ObjNameIs(cls, "TdTrigger_Dynamic") ? 1 :
                                                     ObjNameIs(cls, "TdValveSkeletalMeshActor") ? 2 : 0)).first;
            const bool isTrig = known->second == 1;
            const bool isValve = known->second == 2;
            if (!isTrig && !isValve) continue;
            char name[64] = "";
            if (ReadObjName(obj, name, sizeof(name)) && !strncmp(name, "Default__", 9)) continue;
            if (isTrig && nt < kPhysMaxTriggers) {
                uint8_t ty = 0xFF;
                if (PhysRead(obj, PFTrigType, &ty, 1)) ++types[ty < 3 ? ty : 3];
                g_physScanTrig[nt++] = obj;
            }
            uint32_t c = 0;
            if (isValve && nv < kPhysMaxValves && compOff >= 0 && SafeU32(obj + compOff, &c) && c >= 0x10000) {
                g_physScanValve[nv][0] = obj; g_physScanValve[nv][1] = 0; comp[nv] = c; ++nv;
            }
        }
        // The wheel's 'ValveAnimation' node: an AnimNodeSequence the mesh component instanced from
        // AT_Valve, so the component is its Outer.
        for (uint32_t i = 0; nv && i < count; ++i) {
            uint32_t obj = objects[i], outer = 0, cls = 0;
            if (obj < 0x10000 || !SafeU32(obj + g_offOuter, &outer) || outer < 0x10000) continue;
            int k = -1;
            for (LONG j = 0; j < nv; ++j) if (comp[j] == outer && !g_physScanValve[j][1]) { k = (int)j; break; }
            if (k < 0 || !SafeU32(obj + kUObjectClassOff, &cls) ||
                !(ObjNameIs(cls, "TdAnimNodeSequence") || ObjNameIs(cls, "AnimNodeSequence"))) continue;
            uint32_t nodeName = 0;
            char nn[64] = "";
            if (PhysRead(obj, PFAnimNodeName, &nodeName, 4) && NameOf(nodeName, nn, sizeof(nn)) &&
                strcmp(nn, "ValveAnimation")) continue;
            g_physScanValve[k][1] = obj;
            ++nodes;
        }
    }
    InterlockedExchange(&g_physScanTrigCount, nt);
    InterlockedExchange(&g_physScanValveCount, nv);
    InterlockedExchange(&g_physTrigScan, 2);
    Log("[phys-button] scan: %ld triggers (%d buttons, %d valves, %d high buttons, %d unknown), %ld valve wheels"
        " (%d with their anim node), %.0f ms (background thread)", (long)nt, types[0], types[1], types[2],
        types[3], (long)nv, nodes, NowMs() - started);
    return 0;
}

static bool PhysCallOn(uintptr_t obj, uintptr_t fn, void* parms, const char* what)
{
    uint32_t vt = 0, pe = 0;
    if (g_physInteractFault || g_peSlot < 0 || !obj || !fn || !SafeU32(obj, &vt) ||
        !SafeU32(vt + g_peSlot * 4, &pe) || pe < g_textLo || pe >= g_textHi) return false;
    __try {
        ((PkProcessEventFn)pe)((void*)obj, (void*)fn, parms, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_physInteractFault = true;
        Log("*** [phys-button] %s FAULTED; physical buttons and valves off for this run", what);
        return false;
    }
    return true;
}

static bool PhysActivateLink(uintptr_t move, int link)
{
    if (!g_physActivateLinkFn || g_physActivateLinkArg < 0) return false;
    alignas(16) unsigned char parms[64];
    memset(parms, 0, sizeof(parms));
    *(int32_t*)(parms + g_physActivateLinkArg) = link;
    return PhysCallOn(move, g_physActivateLinkFn, parms, "ActivateOutputLink");
}

static bool PhysValveAddRoll(uintptr_t valveActor, int32_t rollDelta)
{
    if (!valveActor || !g_physAddValveRollFn || g_physAddValveRollArg < 0) return false;
    alignas(16) unsigned char parms[64];
    memset(parms, 0, sizeof(parms));
    *(int32_t*)(parms + g_physAddValveRollArg) = rollDelta;
    return PhysCallOn(valveActor, g_physAddValveRollFn, parms, "AddValveRoll");
}

static bool PhysValveFireLink(uintptr_t move, uintptr_t savedEvent, int link)
{
    const int evOff = g_physFields[PFIntEvent].offset;
    if (!move || !savedEvent || evOff < 0 || !g_physActivateLinkFn) return false;
    uint32_t prev = 0;
    SafeU32(move + evOff, &prev);
    bool wrote = false;
    __try {
        *(uint32_t*)(move + evOff) = (uint32_t)savedEvent;
        wrote = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_physInteractFault = true;
        Log("*** [phys-valve] writing CurrentEvent faulted");
        return false;
    }
    const bool ok = wrote && PhysActivateLink(move, link);
    __try { *(uint32_t*)(move + evOff) = prev; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return ok;
}

static void PhysValveWriteCurRev(uintptr_t trig, int32_t rev)
{
    const int off = g_physFields[PFTrigCurRev].offset;
    if (!trig || off < 0) return;
    __try { *(int32_t*)(trig + off) = rev; }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_physInteractFault = true; Log("*** [phys-valve] CurrentRev write faulted"); }
}

static bool PhysValveSetEventInteract(uintptr_t ev, bool on)
{
    const int off = g_physFields[PFEventInteract].offset;
    const uint32_t mask = g_physFields[PFEventInteract].mask;
    if (!ev || off < 0 || !mask) return false;
    __try {
        uint32_t bits = *(volatile uint32_t*)(ev + off);
        if (on) bits |= mask; else bits &= ~mask;
        *(volatile uint32_t*)(ev + off) = bits;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_physInteractFault = true;
        Log("*** [phys-valve] bInteract write faulted");
        return false;
    }
}

// Read the valve wheel's actual SkeletalMeshComponent world bounds (center, rim radius, thickness)
// so grab detection and rim attachment use the game's real 3D wheel volume.
static bool PhysValveMeshVolume(uintptr_t valveActor, const mevr::phys::TriggerFrame& base,
                                mevr::phys::TriggerFrame* outFrame, float* outRimR, float* outHalfThick)
{
    *outFrame = base;
    *outRimR = mevr::phys::kPhysValveRadius;
    *outHalfThick = 6.0f;
    if (!valveActor) return false;
    uint32_t comp = 0;
    if (g_physFields[PFSkelMeshComp].offset >= 0) PhysRead(valveActor, PFSkelMeshComp, &comp, 4);
    if (comp < 0x10000 && g_offActorCollisionComp >= 0) SafeU32(valveActor + g_offActorCollisionComp, &comp);
    struct PrimBounds { float origin[3], extent[3], radius; } b{};
    if (comp < 0x10000 || !PhysRead(comp, PFPrimBounds, &b, sizeof(b))) return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(b.origin[i]) || !std::isfinite(b.extent[i]) || b.extent[i] < 0.0f) return false;
    if (!std::isfinite(b.radius) || b.radius < 8.0f || b.radius > 120.0f) return false;
    const float dx = b.origin[0] - base.centre.x, dy = b.origin[1] - base.centre.y, dz = b.origin[2] - base.centre.z;
    if (dx * dx + dy * dy + dz * dz > 60.0f * 60.0f) return false;
    outFrame->centre = { b.origin[0], b.origin[1], b.origin[2] };
    const float rRight = std::fabs(base.right.x) * b.extent[0] + std::fabs(base.right.y) * b.extent[1];
    const float rUp = b.extent[2];
    const float rEst = 0.5f * (rRight + rUp);
    // Mesh bounds can include the pipe stem/flange, so never exceed the measured rim radius.
    if (rEst >= 12.0f && rEst <= mevr::phys::kPhysValveRadius) *outRimR = rEst;
    const float ax = std::fabs(base.out.x) * b.extent[0] + std::fabs(base.out.y) * b.extent[1];
    if (ax >= 2.0f && ax <= 12.0f) *outHalfThick = ax;
    return true;
}

static uintptr_t PhysNearestValveActor(const mevr::phys::HV3& centre)
{
    uintptr_t best = 0;
    float bestD2 = 60.0f * 60.0f;
    for (int i = 0; i < g_physValveCount; ++i) {
        uintptr_t a = g_physValve[i][0];
        float loc[3] = { 0, 0, 0 };
        if (!a || g_offActorLocation < 0 || !SafeRead(a + g_offActorLocation, loc, 12)) continue;
        const float dx = loc[0] - centre.x, dy = loc[1] - centre.y, dz = loc[2] - centre.z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < bestD2) { bestD2 = d2; best = a; }
    }
    return best;
}

static int PhysSetMove(uintptr_t pawn, unsigned char target)
{
    if (!g_wcSetMoveFn || g_wcSetMoveArgOff < 0) return -1;
    alignas(16) unsigned char parms[256];
    memset(parms, 0, sizeof(parms));
    parms[g_wcSetMoveArgOff] = target;
    if (!PhysCallOn(pawn, g_wcSetMoveFn, parms, "SetMove")) return -2;
    if (g_wcSetMoveRetOff >= 0 && g_wcSetMoveRetMask)
        return ((*(const uint32_t*)(parms + g_wcSetMoveRetOff)) & g_wcSetMoveRetMask) ? 1 : 0;
    return 1;
}

// A bone of Faith's rendered 1P mesh, in world space.
static bool PhysMeshBone(int idx, mevr::phys::HV3* out)
{
    if (!g_probeMesh1p || g_offMeshSpaceBases < 0 || g_offPrimitiveLocalToWorld < 0) return false;
    UE3Array32 bases{};
    float l2w[16]{}, m[16]{};
    if (!ReadUE3Array(g_probeMesh1p, g_offMeshSpaceBases, 512, &bases) || bases.count <= idx ||
        !SafeRead(g_probeMesh1p + g_offPrimitiveLocalToWorld, l2w, sizeof(l2w)) ||
        !SafeRead(bases.data + (uint32_t)idx * 64, m, sizeof(m))) return false;
    const float x = m[12], y = m[13], z = m[14];
    out->x = x * l2w[0] + y * l2w[4] + z * l2w[8]  + l2w[12];
    out->y = x * l2w[1] + y * l2w[5] + z * l2w[9]  + l2w[13];
    out->z = x * l2w[2] + y * l2w[6] + z * l2w[10] + l2w[14];
    return std::isfinite(out->x) && std::isfinite(out->y) && std::isfinite(out->z);
}

struct PhysHand {
    bool tracked = false;
    float grip = 0.0f;
    mevr::phys::HV3 palm;          // the controller's grip point
    mevr::phys::HV3 pts[4];        // palm, two points towards the fingertips, the rendered index tip
    int n = 0;
};

static bool PhysTriggerPose(uintptr_t trig, mevr::phys::TriggerFrame* f, int* type)
{
    float loc[3];
    int32_t rot[3] = { 0, 0, 0 };
    uint8_t ty = 0xFF;
    if (g_offActorLocation < 0 || g_offActorRotation < 0 || !SafeRead(trig + g_offActorLocation, loc, 12) ||
        !SafeRead(trig + g_offActorRotation, rot, 12) || !PhysRead(trig, PFTrigType, &ty, 1) || ty > 2 ||
        !std::isfinite(loc[0]) || !std::isfinite(loc[1]) || !std::isfinite(loc[2])) return false;
    *f = mevr::phys::triggerFrame({ loc[0], loc[1], loc[2] }, rot[1]);
    *type = ty;
    return true;
}

static const char* PhysTrigName(uintptr_t trig, char* buf, size_t cap)
{
    if (!ReadObjName(trig, buf, cap)) _snprintf(buf, cap, "%p", (void*)trig);
    return buf;
}

struct PhysPending {
    int kind = 0;                  // 0 none, 1 button, 2 valve
    uintptr_t trig = 0;
    int hand = 0;
    double at = 0.0;
    float loc[3] = { 0, 0, 0 };
    int32_t pawnRot[3] = { 0, 0, 0 }, ctlRot[3] = { 0, 0, 0 };
    bool haveLoc = false, haveRot = false, haveCtl = false;
    mevr::phys::HV3 touch;         // where the hand was, in the trigger frame (out, right, up)
};
static PhysPending g_physPend;

struct PhysValveSession {
    bool active = false, released = false, wrongWaySaid = false, freeMode = false, reverse = false;
    uintptr_t trig = 0, valveNode = 0, faithNode = 0;
    uintptr_t moveObj = 0, eventObj = 0, valveActor = 0, pawn = 0;
    int nRevs = 0, curRev = 0, segments = 0;
    double startedAt = 0.0, lastHeld = 0.0, finishAt = 0.0;
    mevr::phys::ValveSeg seg = mevr::phys::ValveSeg::None;
    uint32_t segName = 0;
    float lastTime = 0.0f, hapticAt = 0.0f, turned = 0.0f;
    float lastLoc[3] = { 0, 0, 0 };
    int32_t lastYaw = 0;
    bool haveLast = false;
    bool holding[2] = { false, false };
    mevr::phys::TriggerFrame frame{};
    float rimRadius = mevr::phys::kPhysValveRadius, halfThick = 6.0f;
    float wheelAngleDeg = 0.0f, revDeg = 0.0f, rollAccum = 0.0f, wrongWayDeg = 0.0f;
    float grabOffsetDeg[2] = { 0.0f, 0.0f };
    float grabRadius[2] = { mevr::phys::kPhysValveRadius, mevr::phys::kPhysValveRadius };
    float grabAxial[2] = { 2.0f, 2.0f };
    mevr::phys::HV3 pinned[2] = {};
    mevr::phys::WheelTurn turn;
    mevr::phys::ValveProgress prog;
};
static PhysValveSession g_physValveS;

static bool PhysValveHandTarget(int hand, MEVR_Vec3* target)
{
    const PhysValveSession& v = g_physValveS;
    if (hand < 0 || hand > 1 || !target || !v.active || !v.freeMode || !v.holding[hand]) return false;
    target->x = v.pinned[hand].x;
    target->y = v.pinned[hand].y;
    target->z = v.pinned[hand].z;
    return true;
}

static mevr::phys::ButtonPresser g_physPresser;
static long g_physUseRequests = 0;        // game thread's count, published in g_phys

static uintptr_t PhysInteractMove(uintptr_t pawn, uintptr_t* trig)
{
    uintptr_t move = 0;
    char kind[64] = "";
    uint32_t t = 0;
    *trig = 0;
    if (!ReadMoveClassName(pawn, 39, kind, sizeof(kind), &move) || !move || strcmp(kind, "TdMove_Interact"))
        return 0;
    if (PhysRead(move, PFIntTrigger, &t, 4) && t >= 0x10000) *trig = t;
    return move;
}

static void PhysValveSetRate(uintptr_t node, float rate)
{
    const int off = g_physFields[PFSeqRate].offset;
    if (!node || off < 0) return;
    __try { *(volatile float*)(node + off) = rate; }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_physInteractFault = true; Log("*** [phys-valve] rate write faulted"); }
}

static void PhysValveEnd(const char* why, int moveState)
{
    PhysValveSession& v = g_physValveS;
    if (!v.active) return;
    if (v.freeMode && v.eventObj) PhysValveSetEventInteract(v.eventObj, false);
    int rev = -1;
    PhysRead(v.trig, PFTrigCurRev, &rev, 4);
    Log("*** [phys-valve] done (%s): move %d, %d segment(s), turned %.0f deg by hand in %.1f s, valve rev %d of %d%s",
        why, moveState, v.segments, v.turned, NowMs() / 1000.0 - v.startedAt, rev, v.nRevs,
        v.released ? " (the game finished it after the hands let go)" : "");
    v = PhysValveSession{};
    g_physInteractHandsOurs = false;
}

// A hand-turned (free mode) valve the player let go of part-way. The game never leaves a valve
// half-turned, so once its latent Kismet event is running it refuses a second Use on it: ending
// the session there left the wheel stuck (2026-12-06: free-grip caught the top of the wheel,
// the body left Walking, "player stepped away" at rev 2 of 3, and every later grab was refused).
// Instead the session is parked with its Kismet event kept alive, and closing a hand on that
// wheel again picks it up where it stopped, without asking the game.
static PhysValveSession g_physValveParked;
static LONG g_physValveParkedGen = -1;   // g_pawnGeneration when parked: a new level frees the event

static void PhysValvePark(const char* why, int moveState)
{
    PhysValveSession& v = g_physValveS;
    if (!v.active) return;
    if (!v.freeMode) { PhysValveEnd(why, moveState); return; }
    v.holding[0] = v.holding[1] = false;
    v.wrongWaySaid = false; v.wrongWayDeg = 0.0f;
    g_physValveParked = v;
    g_physValveParkedGen = InterlockedCompareExchange(&g_pawnGeneration, 0, 0);
    Log("*** [phys-valve] parked (%s): move %d, rev %d of %d, %.0f deg into this rev - grab the wheel again to carry on",
        why, moveState, v.curRev, v.nRevs, v.revDeg);
    v = PhysValveSession{};
    g_physInteractHandsOurs = false;
}

static void PhysValveDropParked(const char* why, bool objectsLive = true)
{
    PhysValveSession& v = g_physValveParked;
    if (!v.active) return;
    // After a level change the Kismet event may be freed (and its memory reused): no write then.
    if (objectsLive && v.eventObj) PhysValveSetEventInteract(v.eventObj, false);
    Log("*** [phys-valve] parked valve dropped (%s) at rev %d of %d", why, v.curRev, v.nRevs);
    v = PhysValveSession{};
}

// Where a world point is relative to the nearest valve wheel within 200 UU: along the wheel's
// axis (out of the wall, + towards the player), and across its face (right, up), plus the wheel's
// rim radius and half thickness from its mesh bounds. False when no valve is that close.
struct PhysValveRel { float axial, right, up, radial, rimR, halfThick; mevr::phys::HV3 centre; };
static bool PhysValveRelOf(const float pt[3], PhysValveRel* out)
{
    using namespace mevr::phys;
    const HV3 q = { pt[0], pt[1], pt[2] };
    float best = 200.0f * 200.0f;
    bool found = false;
    for (int i = 0; i < g_physTrigCount; ++i) {
        TriggerFrame f; int type = 0;
        if (!PhysTriggerPose(g_physTrig[i], &f, &type) || type != 1) continue;
        const HV3 d0 = hsub(q, f.centre);
        if (hdot(d0, d0) > best) continue;
        TriggerFrame vf = f; float rimR = kPhysValveRadius, halfThick = 6.0f;
        const uintptr_t va = PhysNearestValveActor(f.centre);
        if (va) PhysValveMeshVolume(va, f, &vf, &rimR, &halfThick);
        const HV3 d = hsub(q, vf.centre);
        best = hdot(d0, d0);
        out->axial = hdot(d, vf.out); out->right = hdot(d, vf.right); out->up = hdot(d, vf.up);
        out->radial = sqrtf(out->right * out->right + out->up * out->up);
        out->rimR = rimR; out->halfThick = halfThick; out->centre = vf.centre;
        found = true;
    }
    return found;
}

// Is a world point in the space a valve wheel occupies - the wheel, its hub and stem back to the
// wall, and a margin around it? Free grip must not take any of that for a ledge: 2026-12-06,
// "there was a point right above it i could grab and lift myself off of" / "an invisible area
// under the visible red valve" - the catch was 20 UU from where the hand turned the wheel.
static bool PhysPointOnValveWheel(const float pt[3], float margin)
{
    PhysValveRel r;
    if (!PhysValveRelOf(pt, &r)) return false;
    return r.radial <= r.rimR + margin &&
           r.axial >= -(r.halfThick + margin + 30.0f) &&   // behind the wheel: hub, stem, wall plate
           r.axial <= r.halfThick + margin;
}

static void PhysButtonFinish(uintptr_t pawn, uintptr_t move, const PhysPending& p)
{
    char nm[64];
    g_physButtonInteractFrame = g_frames;
    const bool l0 = PhysActivateLink(move, 0);
    const bool l3 = PhysActivateLink(move, 3);
    const int r = PhysSetMove(pawn, (unsigned char)mevr::phys::move::Walking);
    float now[3] = { 0, 0, 0 };
    float moved = 0.0f;
    if (g_offActorLocation >= 0 && SafeRead(pawn + g_offActorLocation, now, 12) && p.haveLoc) {
        const float dx = now[0] - p.loc[0], dy = now[1] - p.loc[1], dz = now[2] - p.loc[2];
        moved = sqrtf(dx * dx + dy * dy + dz * dz);
    }
    int32_t yawNow = 0;
    if (g_offActorRotation >= 0) SafeRead(pawn + g_offActorRotation + 4, &yawNow, 4);
    // Put the player back: only undo the small 1-tick stand-point slide TdMove_Interact may have
    // started, without snapping back 40+ UU of the player's own real walking or fighting VR yaw.
    __try {
        if (p.haveLoc && moved > 0.05f && moved < 20.0f) memcpy((void*)(pawn + g_offActorLocation), p.loc, 12);
        if (p.haveRot) memcpy((void*)(pawn + g_offActorRotation), p.pawnRot, 12);
        if (p.haveCtl && g_playerCtl && !g_directViewMatrix) memcpy((void*)(g_playerCtl + g_offActorRotation), p.ctlRot, 12);
        if (g_offVelocity >= 0) { const float zero[3] = { 0, 0, 0 }; memcpy((void*)(pawn + g_offVelocity), zero, 12); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("*** [phys-button] restoring the pawn faulted");
    }
    uint8_t after = 0xFF;
    SafeRead(pawn + g_offMoveState, &after, 1);
    Log("*** [phys-button] PRESSED %s by the %s hand - output 0 %s, output 3 %s, SetMove(Walking) ret %d -> move %d;"
        " pawn put back (had moved %.1f UU, yaw %.1f deg) %.2f s after the touch", PhysTrigName(p.trig, nm, sizeof(nm)),
        p.hand ? "right" : "left", l0 ? "fired" : "FAILED", l3 ? "fired" : "FAILED", r, (int)after, moved,
        (float)(int16_t)(uint16_t)((yawNow - p.pawnRot[1]) & 0xFFFF) * (360.0f / 65536.0f),
        NowMs() / 1000.0 - p.at);
}

static void PhysValveTick(uintptr_t pawn, uintptr_t move, const PhysHand hands[2], double now)
{
    using namespace mevr::phys;
    PhysValveSession& v = g_physValveS;
    TriggerFrame f;
    int type = 0;
    if (!PhysTriggerPose(v.trig, &f, &type)) return;

    // Did the body move this tick (the game's walk to the stand point, its turn to face the wheel)?
    // The hands are tracked relative to the body, so such a tick is not a turn of the wheel.
    float loc[3] = { 0, 0, 0 };
    int32_t yaw = 0;
    bool bodyMoved = true;
    if (SafeRead(pawn + g_offActorLocation, loc, 12) && SafeRead(pawn + g_offActorRotation + 4, &yaw, 4)) {
        if (v.haveLast) {
            const float dx = loc[0] - v.lastLoc[0], dy = loc[1] - v.lastLoc[1], dz = loc[2] - v.lastLoc[2];
            bodyMoved = dx * dx + dy * dy + dz * dz > 0.25f ||
                        std::abs((int)(int16_t)(uint16_t)((yaw - v.lastYaw) & 0xFFFF)) > 16;
        }
        memcpy(v.lastLoc, loc, 12); v.lastYaw = yaw; v.haveLast = true;
    }

    WheelHand wh[2];
    const ValveGrabZone z;
    bool anyHeld = false;
    for (int h = 0; h < 2; ++h) {
        wh[h] = hands[h].tracked ? wheelHand(hands[h].palm, f) : WheelHand{};
        // Once holding, a little more slack: the hand rides the rim, it is not placed on it.
        const bool on = wh[h].valid && std::fabs(wh[h].axial) <= z.maxAxial + (v.holding[h] ? 6.0f : 0.0f) &&
                        wh[h].radial <= z.maxRadial + (v.holding[h] ? 8.0f : 0.0f);
        v.holding[h] = hands[h].tracked && on && hands[h].grip > (v.holding[h] ? 0.35f : 0.5f);
        anyHeld = anyHeld || v.holding[h];
    }
    const float d = v.turn.update(v.holding, wh, bodyMoved);
    if (anyHeld) v.lastHeld = now;

    bool reached = false, reverse = false;
    PhysBool(move, PFIntReached, &reached);
    PhysBool(move, PFIntReverse, &reverse);
    uint32_t node = 0;
    PhysRead(move, PFMoveAnimNode, &node, 4);

    if (!v.released && reached && now - v.lastHeld > 2.5) {
        v.released = true;
        const float dir = (v.seg == ValveSeg::Loop && reverse) ? -1.0f : 1.0f;
        PhysValveSetRate(v.faithNode, dir);
        PhysValveSetRate(v.valveNode, dir);
        Log("*** [phys-valve] no hand on the wheel for 2.5 s - the game finishes this valve by itself");
    }
    g_physInteractHandsOurs = !v.released;
    if (v.released || !reached || node < 0x10000) return;

    uint32_t nameIdx = 0, seq = 0;
    char name[64] = "";
    float len = 0.0f, t = 0.0f;
    if (!PhysRead(node, PFSeqName, &nameIdx, 4) || !NameOf(nameIdx, name, sizeof(name)) ||
        !PhysRead(node, PFSeqTime, &t, 4) || !PhysRead(node, PFSeqAnim, &seq, 4) || seq < 0x10000 ||
        !PhysRead(seq, PFAnimLength, &len, 4) || !(len > 0.05f) || !std::isfinite(t)) return;
    const ValveSeg seg = valveSegFromName(name);
    if (seg == ValveSeg::None) return;
    const float dir = (seg == ValveSeg::Loop && reverse) ? -1.0f : 1.0f;

    // A new segment: the game played the next animation (OnCustomAnimEnd), or replayed the loop -
    // the same node and name, with its clock back at the start.
    const bool restarted = node == v.faithNode && nameIdx == v.segName &&
                           (dir > 0.0f ? t < v.lastTime - 0.25f : t > v.lastTime + 0.25f);
    if (node != v.faithNode || nameIdx != v.segName || restarted) {
        if (v.seg != ValveSeg::None) {
            v.prog.complete();
            v.prog.nextSegment();
            for (int h = 0; h < 2; ++h) if (v.holding[h]) HapticSend(h, 0.55f * g_hapticStrength, 0.05f);
        }
        ++v.segments;
        int rev = -1;
        PhysRead(v.trig, PFTrigCurRev, &rev, 4);
        Log("*** [phys-valve] segment %d: '%s' %.2f s, %s, rev %d of %d, %.0f deg carried in", v.segments, name, len,
            reverse ? "closing (turn anticlockwise)" : "opening (turn clockwise)", rev, v.nRevs, v.prog.progress());
        v.faithNode = node; v.segName = nameIdx; v.seg = seg;
        v.hapticAt = 0.0f;
    }
    v.lastTime = t;

    const float before = v.prog.progress();
    const float p = v.prog.add(d, reverse);
    if (p > before) v.turned += p - before;
    if (!v.wrongWaySaid && v.prog.wrongWay() > 30.0f) {
        v.wrongWaySaid = true;
        Log("*** [phys-valve] turning the wrong way (%.0f deg) - this valve %s", v.prog.wrongWay(),
            reverse ? "closes anticlockwise" : "opens clockwise");
        for (int h = 0; h < 2; ++h) if (v.holding[h]) HapticSend(h, 0.8f * g_hapticStrength, 0.12f);
    }
    // A click every 15 degrees, felt in the holding hands.
    if (p >= v.hapticAt + 15.0f) {
        v.hapticAt = 15.0f * floorf(p / 15.0f);
        for (int h = 0; h < 2; ++h) if (v.holding[h]) HapticSend(h, 0.22f * g_hapticStrength, 0.015f);
    }

    // Turned all the way: let the clip run to its end, so the game's OnCustomAnimEnd counts the
    // revolution, fires the outputs and plays the next segment.
    const float target = p >= 90.0f ? (dir > 0.0f ? len + 0.2f : -0.2f) : valveTargetTime(seg, dir < 0.0f, p, len);
    const float rate = servoRate(t, target, dir);
    PhysValveSetRate(node, rate);
    float vt = 0.0f;
    if (v.valveNode && PhysRead(v.valveNode, PFSeqTime, &vt, 4) && std::isfinite(vt))
        PhysValveSetRate(v.valveNode, servoRate(vt, target, dir));

    static double nextLog = 0.0;
    if (g_physDebug && now >= nextLog) {
        nextLog = now + 0.2;
        Log("[phys-valve] %s t %.2f/%.2f -> %.2f rate %+.2f | turned %.0f deg (this tick %+.1f)%s | hands %s%s"
            " L ang %.0f r %.0f ax %.0f  R ang %.0f r %.0f ax %.0f", name, t, len, target, rate, p, d,
            bodyMoved ? " body moved" : "", v.holding[0] ? "L" : "-", v.holding[1] ? "R" : "-", wh[0].angleDeg,
            wh[0].radial, wh[0].axial, wh[1].angleDeg, wh[1].radial, wh[1].axial);
    }
}

// Free-VR valve turning: cuts TdMove_Interact short on tick 0 (same as buttons: no walk-up, no
// camera snap, no interaction cutscene), pins grabbing hand(s) onto the actual wheel rim volume,
// rotates TdValveSkeletalMeshActor directly via AddValveRoll, and fires the exact Kismet outputs.
static void PhysValveUpdatePinned(PhysValveSession& v, int h)
{
    const float a = (v.wheelAngleDeg + v.grabOffsetDeg[h]) * (3.14159265f / 180.0f);
    const float s = sinf(a), c = cosf(a);
    v.pinned[h] = {
        v.frame.centre.x + v.frame.out.x * v.grabAxial[h] + v.frame.right.x * (s * v.grabRadius[h]) + v.frame.up.x * (c * v.grabRadius[h]),
        v.frame.centre.y + v.frame.out.y * v.grabAxial[h] + v.frame.right.y * (s * v.grabRadius[h]) + v.frame.up.y * (c * v.grabRadius[h]),
        v.frame.centre.z + v.frame.out.z * v.grabAxial[h] + v.frame.right.z * (s * v.grabRadius[h]) + v.frame.up.z * (c * v.grabRadius[h])
    };
}

static void PhysValveFreeStart(uintptr_t pawn, uintptr_t interact, uintptr_t ev, uintptr_t valveActor,
                               const PhysPending& p, const PhysHand hands[2], double now)
{
    using namespace mevr::phys;
    PhysValveSession& v = g_physValveS;
    v = PhysValveSession{};
    v.active = true;
    v.freeMode = true;
    v.trig = p.trig;
    v.moveObj = interact;
    v.eventObj = ev;
    v.valveActor = valveActor;
    v.pawn = pawn;
    v.startedAt = now;
    v.lastHeld = now;
    PhysRead(p.trig, PFTrigNumRevs, &v.nRevs, 4);
    PhysRead(p.trig, PFTrigCurRev, &v.curRev, 4);
    PhysBool(interact, PFIntReverse, &v.reverse);
    if (v.nRevs < 1) v.nRevs = 1;

    TriggerFrame base{}; int type = 0;
    PhysTriggerPose(p.trig, &base, &type);
    const bool fromMesh = PhysValveMeshVolume(valveActor, base, &v.frame, &v.rimRadius, &v.halfThick);

    // Fire the opening/starting Kismet link, then exit TdMove_Interact immediately so the player
    // stays in Walking(1) with full VR movement/look and zero cutscene. Re-arm SeqEvent_TdUsed's
    // bInteract right after StopMove() clears it, so Kismet keeps the latent event alive and
    // dispatches OutputLinks[1..3] (doors + sounds) as each revolution completes.
    const int startLink = (v.reverse && v.curRev == 1) ? 2 : 0;
    const bool started = PhysActivateLink(interact, startLink);
    const int r = PhysSetMove(pawn, (unsigned char)move::Walking);
    const bool keptLatent = PhysValveSetEventInteract(ev, true);
    __try {
        if (p.haveLoc) memcpy((void*)(pawn + g_offActorLocation), p.loc, 12);
        if (p.haveRot) memcpy((void*)(pawn + g_offActorRotation), p.pawnRot, 12);
        if (p.haveCtl && g_playerCtl) memcpy((void*)(g_playerCtl + g_offActorRotation), p.ctlRot, 12);
        if (g_offVelocity >= 0) { const float zero[3] = { 0, 0, 0 }; memcpy((void*)(pawn + g_offVelocity), zero, 12); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("*** [phys-valve] restoring pawn after free-grab handshake faulted");
    }

    // Attach the grabbing hand right onto the wheel rim immediately.
    for (int h = 0; h < 2; ++h) {
        if (!hands[h].tracked || hands[h].grip <= 0.5f) continue;
        const WheelHand wh = wheelHand(hands[h].palm, v.frame);
        if (!wh.valid || std::fabs(wh.axial) > v.halfThick + 12.0f || wh.radial > v.rimRadius + 14.0f) continue;
        v.holding[h] = true;
        v.grabOffsetDeg[h] = wrapDeg(wh.angleDeg - v.wheelAngleDeg);
        v.grabRadius[h] = v.rimRadius;
        v.grabAxial[h] = 3.0f;
        PhysValveUpdatePinned(v, h);
    }

    char nm[64], nm2[64];
    Log("*** [phys-valve] FREE-GRABBED %s (%s): rev %d/%d, %s, rim %.1f UU (halfThick %.1f, %s), link %d %s, bInteract %s, SetMove(Walking) %d",
        PhysTrigName(p.trig, nm, sizeof(nm)), PhysTrigName(valveActor, nm2, sizeof(nm2)),
        v.curRev, v.nRevs, v.reverse ? "closing (anticlockwise)" : "opening (clockwise)",
        v.rimRadius, v.halfThick, fromMesh ? "mesh bounds" : "trigger fallback",
        startLink, started ? "fired" : "FAILED", keptLatent ? "kept" : "MISSING", r);
}

static void PhysValveFreeTick(uintptr_t pawn, int moveState, const float pawnLoc[3], const PhysHand hands[2], double now)
{
    using namespace mevr::phys;
    PhysValveSession& v = g_physValveS;
    if (pawn != v.pawn) { PhysValveEnd("pawn changed", moveState); return; }
    // Waiting 0.3 s after firing OutputLinks[3] before clearing bInteract (matches TdMove_Interact's
    // SetTimer(0.3) so Kismet dispatches the final door-open link before dropping the latent event).
    if (v.finishAt > 0.0) {
        v.holding[0] = v.holding[1] = false;
        if (now >= v.finishAt) PhysValveEnd("completed by hand", moveState);
        return;
    }
    // Allow Walking(1), Falling(2) micro-hops, and Crouch(15); walking away ends the session.
    const float pdx = v.frame.centre.x - pawnLoc[0], pdy = v.frame.centre.y - pawnLoc[1], pdz = v.frame.centre.z - pawnLoc[2];
    if (pdx * pdx + pdy * pdy > 160.0f * 160.0f || std::fabs(pdz) > 150.0f ||
        (moveState != move::Walking && moveState != move::Falling && moveState != 15)) {
        PhysValvePark("player stepped away", moveState);
        return;
    }

    WheelHand wh[2];
    bool anyHeld = false;
    for (int h = 0; h < 2; ++h) {
        wh[h] = hands[h].tracked ? wheelHand(hands[h].palm, v.frame) : WheelHand{};
        if (v.holding[h]) {
            const HV3 pull = hsub(hands[h].palm, v.pinned[h]);
            const float pullDist2 = hdot(pull, pull);
            if (!hands[h].tracked || hands[h].grip < 0.35f || pullDist2 > 42.0f * 42.0f) {
                v.holding[h] = false;
            }
        } else if (hands[h].tracked && hands[h].grip > 0.5f && wh[h].valid &&
                   std::fabs(wh[h].axial) <= v.halfThick + 10.0f && wh[h].radial <= v.rimRadius + 10.0f) {
            v.holding[h] = true;
            v.grabOffsetDeg[h] = wrapDeg(wh[h].angleDeg - v.wheelAngleDeg);
            v.grabRadius[h] = v.rimRadius;
            v.grabAxial[h] = 3.0f;
            PhysValveUpdatePinned(v, h);
            HapticSend(h, 0.35f * g_hapticStrength, 0.025f);
        }
        anyHeld = anyHeld || v.holding[h];
    }
    if (anyHeld) v.lastHeld = now;

    // Update wheel angle directly from holding hands (clockwise-positive as player sees the wheel).
    const float d = v.turn.update(v.holding, wh, false);
    const float delta = v.reverse ? -d : d;
    const float prevRevDeg = v.revDeg;
    if (delta > 0.0f) {
        v.revDeg += delta;
        v.wrongWayDeg = 0.0f;
    } else if (delta < 0.0f) {
        if (v.revDeg > 0.0f) {
            v.revDeg = (std::max)(0.0f, v.revDeg + delta);
        } else {
            v.wrongWayDeg += -delta;
            if (!v.wrongWaySaid && v.wrongWayDeg > 25.0f) {
                v.wrongWaySaid = true;
                Log("*** [phys-valve] turning the wrong way (%.0f deg) - this valve %s", v.wrongWayDeg,
                    v.reverse ? "closes anticlockwise" : "opens clockwise");
                for (int h = 0; h < 2; ++h) if (v.holding[h]) HapticSend(h, 0.75f * g_hapticStrength, 0.10f);
            }
        }
    }
    const float actualStep = v.revDeg - prevRevDeg;
    if (actualStep != 0.0f) {
        if (actualStep > 0.0f) v.turned += actualStep;
        const float signedDeg = v.reverse ? -actualStep : actualStep;
        v.wheelAngleDeg += signedDeg;
        v.rollAccum += signedDeg * (65536.0f / 360.0f);
        const int32_t rollStep = (int32_t)std::lroundf(v.rollAccum);
        if (rollStep != 0) {
            v.rollAccum -= (float)rollStep;
            PhysValveAddRoll(v.valveActor, rollStep);
        }
    }

    // Haptic click every 15 degrees of forward turn.
    if (v.revDeg >= v.hapticAt + 15.0f) {
        v.hapticAt = 15.0f * floorf(v.revDeg / 15.0f);
        for (int h = 0; h < 2; ++h) if (v.holding[h]) HapticSend(h, 0.22f * g_hapticStrength, 0.015f);
    }

    // Update pinned hand targets on the rotated wheel rim.
    for (int h = 0; h < 2; ++h) if (v.holding[h]) PhysValveUpdatePinned(v, h);

    // Revolution completed every 90 degrees (matches TdMove_Interact's 16384 UU roll per rev).
    while (v.revDeg >= 90.0f) {
        v.revDeg -= 90.0f;
        v.hapticAt = 0.0f;
        ++v.segments;
        v.curRev = v.reverse ? (std::max)(0, v.curRev - 1) : (std::min)(v.nRevs, v.curRev + 1);
        PhysValveWriteCurRev(v.trig, v.curRev);
        for (int h = 0; h < 2; ++h) if (v.holding[h]) HapticSend(h, 0.6f * g_hapticStrength, 0.055f);

        const bool done = v.reverse ? (v.curRev <= 0) : (v.curRev >= v.nRevs);
        const int link = done ? 3 :
                         (v.reverse ? (v.curRev == 1 ? 2 : 1) : (v.curRev == v.nRevs - 1 ? 2 : 1));
        const bool fired = PhysValveFireLink(v.moveObj, v.eventObj, link);
        Log("*** [phys-valve] rev %d of %d complete -> output link %d %s", v.curRev, v.nRevs, link,
            fired ? "fired" : "FAILED");
        if (done) {
            v.holding[0] = v.holding[1] = false;
            v.finishAt = now + 0.30;
            return;
        }
    }
}

static void PhysInteractTick(uintptr_t pawn, int moveState)
{
    using namespace mevr::phys;
    const double now = NowMs() / 1000.0;
    const bool on = g_physReachToUse && g_motionHands && !g_standardControllerActive && !g_physInteractFault &&
                    g_physFields[PFTrigType].offset >= 0 && g_physFields[PFIntTrigger].offset >= 0;
    if (!on) {
        if (g_physValveS.active) {
            PhysValveSetRate(g_physValveS.faithNode, 1.0f);
            PhysValveSetRate(g_physValveS.valveNode, 1.0f);
            PhysValveEnd("switched off", moveState);
        }
        PhysValveDropParked("switched off");
        g_physInteractHandsOurs = false;
        g_physTrigCount = 0;
        return;
    }

    // The trigger list: per level (pawn / generation) and refreshed every 30 s for streamed sections.
    static uintptr_t s_scannedPawn = 0;
    static LONG s_scannedGen = -1;
    static double s_scanAt = -1e9;
    const LONG pawnGen = InterlockedCompareExchange(&g_pawnGeneration, 0, 0);
    if (g_physTrigScan == 2) {
        g_physTrigCount = (int)(std::min)((LONG)kPhysMaxTriggers, (LONG)g_physScanTrigCount);
        memcpy(g_physTrig, g_physScanTrig, sizeof(uintptr_t) * g_physTrigCount);
        g_physValveCount = (int)(std::min)((LONG)kPhysMaxValves, (LONG)g_physScanValveCount);
        memcpy(g_physValve, g_physScanValve, sizeof(g_physValve[0]) * g_physValveCount);
        InterlockedExchange(&g_physTrigScan, 0);
    }
    if (g_physTrigScan == 0 && (pawn != s_scannedPawn || pawnGen != s_scannedGen || now - s_scanAt > 30.0) &&
        InterlockedCompareExchange(&g_physTrigScan, 1, 0) == 0) {
        s_scannedPawn = pawn;
        s_scannedGen = pawnGen;
        s_scanAt = now;
        HANDLE th = CreateThread(nullptr, 0, PhysTriggerScanThread, nullptr, 0, nullptr);
        if (th) CloseHandle(th); else InterlockedExchange(&g_physTrigScan, 0);
    }
    if (g_peSlot == -1) {
        uintptr_t mv = 0; char kind[64] = "";
        if (ReadMoveClassName(pawn, move::Walking, kind, sizeof(kind), &mv) && mv)
            DumpVtableSlots(pawn, "interact pawn", mv, "interact move", 120);
    }

    // The hands, in world UU: the controller's grip point, two points along the hand towards the
    // fingertips, and the index fingertip of Faith's rendered hand (what the player sees touch).
    PhysHand hands[2];
    P13PoseSnapshot pose{};
    const bool poseOk = ReadP13PoseSnapshot(&pose);
    for (int h = 0; h < 2; ++h) {
        const P13HandPoseSnapshot& hp = h ? pose.right : pose.left;
        PhysHand& o = hands[h];
        o.grip = g_gripValue[h];
        o.tracked = poseOk && hp.active && hp.worldValid && FiniteVec(hp.worldPosition);
        if (!o.tracked) continue;
        const MEVR_Vec3 fw = RotateByQuaternion(hp.worldOrientation, MEVR_Vec3{ 1.0f, 0.0f, 0.0f });
        o.palm = { hp.worldPosition.x, hp.worldPosition.y, hp.worldPosition.z };
        o.pts[o.n++] = o.palm;
        for (float k : { 6.0f, 11.0f })
            o.pts[o.n++] = { o.palm.x + fw.x * k, o.palm.y + fw.y * k, o.palm.z + fw.z * k };
        HV3 tip;
        if (PhysMeshBone(h ? 65 : 36, &tip)) {     // RightHandIndex3 / LeftHandIndex3
            const HV3 dd = hsub(tip, o.palm);
            if (hdot(dd, dd) < 40.0f * 40.0f) o.pts[o.n++] = tip;   // only a hand that is where the controller is
        }
    }

    float pawnLoc[3] = { 0, 0, 0 };
    if (g_offActorLocation < 0 || !SafeRead(pawn + g_offActorLocation, pawnLoc, 12)) return;

    // ---- a request in flight: did the game take it? ----
    uintptr_t curTrig = 0;
    const uintptr_t interact = moveState == 39 ? PhysInteractMove(pawn, &curTrig) : 0;
    if (g_physPend.kind) {
        char nm[64], nm2[64];
        if (interact) {
            const PhysPending p = g_physPend;
            g_physPend.kind = 0;
            if (curTrig != p.trig) {
                Log("*** [phys-button] the game took %s, not the %s the hand touched (%s) - left to the game",
                    curTrig ? PhysTrigName(curTrig, nm, sizeof(nm)) : "no trigger", p.kind == 1 ? "button" : "valve",
                    PhysTrigName(p.trig, nm2, sizeof(nm2)));
            } else if (p.kind == 1) {
                PhysButtonFinish(pawn, interact, p);
            } else {
                uint32_t ev = 0, actor = 0;
                PhysRead(interact, PFIntEvent, &ev, 4);
                if (ev >= 0x10000) PhysRead(ev, PFEventSkelMesh, &actor, 4);
                if (g_physAddValveRollFn && g_physActivateLinkFn && ev >= 0x10000 && actor >= 0x10000) {
                    PhysValveFreeStart(pawn, interact, ev, actor, p, hands, now);
                    return;   // SetMove(Walking) just ran; moveState local is still 39 on this tick
                } else {
                    PhysValveSession& v = g_physValveS;
                    v = PhysValveSession{};
                    v.active = true;
                    v.trig = p.trig;
                    v.startedAt = now;
                    v.lastHeld = now;
                    PhysRead(p.trig, PFTrigNumRevs, &v.nRevs, 4);
                    if (actor >= 0x10000)
                        for (int i = 0; i < g_physValveCount; ++i)
                            if (g_physValve[i][0] == actor) v.valveNode = g_physValve[i][1];
                    g_physInteractHandsOurs = true;
                    bool reverse = false;
                    PhysBool(interact, PFIntReverse, &reverse);
                    Log("*** [phys-valve] GRABBED %s with the %s hand: %d rev(s), %s; wheel %s node %p",
                        PhysTrigName(p.trig, nm, sizeof(nm)), p.hand ? "right" : "left", v.nRevs,
                        reverse ? "closing - turn it anticlockwise" : "opening - turn it clockwise",
                        actor ? PhysTrigName(actor, nm2, sizeof(nm2)) : "(none)", (void*)v.valveNode);
                    if (!v.valveNode)
                        Log("*** [phys-valve] the wheel's anim node was not found - the wheel mesh turns at the game's own pace");
                }
            }
        } else if (now - g_physPend.at > 0.8) {
            // Refused. The game's own conditions: Walking, facing within AngleLimit/2 of the
            // trigger, and a clear path to its stand point.
            TriggerFrame f; int type = 0;
            int32_t yaw = 0;
            float facing = -1.0f;
            if (PhysTriggerPose(g_physPend.trig, &f, &type) && SafeRead(pawn + g_offActorRotation + 4, &yaw, 4)) {
                const float a = (float)yaw * (6.2831853f / 65536.0f);
                facing = acosf(clampf(-(cosf(a) * f.out.x + sinf(a) * f.out.y), -1.0f, 1.0f)) * 57.29578f;
            }
            Log("*** [phys-button] the game did not take the %s %s (move now %d, body facing %.0f deg off it) - Use"
                " needs Walking, facing it (most allow 87 deg) and a clear spot in front",
                g_physPend.kind == 1 ? "press of" : "grab of", PhysTrigName(g_physPend.trig, nm, sizeof(nm)),
                moveState, facing);
            g_physPend.kind = 0;
        }
    }

    if (g_physValveParked.active && (g_physValveParked.pawn != pawn || pawnGen != g_physValveParkedGen))
        PhysValveDropParked("new pawn or level", false);

    // ---- a valve being turned ----
    if (g_physValveS.active) {
        if (g_physValveS.freeMode) {
            PhysValveFreeTick(pawn, moveState, pawnLoc, hands, now);
        } else {
            if (!interact || curTrig != g_physValveS.trig) PhysValveEnd("the Interact move ended", moveState);
            else PhysValveTick(pawn, interact, hands, now);
        }
        return;
    }
    g_physInteractHandsOurs = false;

    // ---- buttons and wheels near the pawn ----
    const ButtonZone bz;
    bool inside[2] = { false, false }, nearZone[2] = { false, false };
    uintptr_t hitTrig[2] = { 0, 0 };
    HV3 hitAt[2];
    static bool s_onWheel[2] = { false, false };
    bool onWheelNow[2] = { false, false };
    uintptr_t wheelTrig[2] = { 0, 0 };
    static uintptr_t s_nearest = 0;
    uintptr_t nearest = 0;
    float nearestD2 = 150.0f * 150.0f;
    for (int i = 0; i < g_physTrigCount; ++i) {
        TriggerFrame f; int type = 0;
        if (!PhysTriggerPose(g_physTrig[i], &f, &type)) continue;
        const float dx = f.centre.x - pawnLoc[0], dy = f.centre.y - pawnLoc[1], dz = f.centre.z - pawnLoc[2];
        if (dx * dx + dy * dy > 200.0f * 200.0f || std::fabs(dz) > 200.0f) continue;
        if (dx * dx + dy * dy < nearestD2) { nearestD2 = dx * dx + dy * dy; nearest = g_physTrig[i]; }
        for (int h = 0; h < 2; ++h) {
            if (!hands[h].tracked) continue;
            if (type == 1) {
                TriggerFrame vf = f; float rimR = kPhysValveRadius, halfThick = 6.0f;
                const uintptr_t va = PhysNearestValveActor(f.centre);
                if (va) PhysValveMeshVolume(va, f, &vf, &rimR, &halfThick);
                ValveGrabZone z; z.maxAxial = halfThick + 10.0f; z.maxRadial = rimR + 10.0f;
                if (onWheel(wheelHand(hands[h].palm, vf), z)) { onWheelNow[h] = true; wheelTrig[h] = g_physTrig[i]; }
                continue;
            }
            TriggerFrame bf = f;
            // Some levels place a standard wall-button TdTrigger ~20 UU below the visible wall
            // switch (~105 UU above feet instead of the usual ~125 UU / 134 UU press height).
            // Lift its touch centre up toward the visible button so the press lands on the switch
            // itself rather than 5-10 cm below it in empty air.
            if (type == 0 || type == 2) {
                const float feet = pawnLoc[2] - 90.0f;
                const float trigH = f.centre.z - feet;
                const float nominalH = (type == 2) ? 133.0f : 125.0f;
                if (trigH >= 85.0f && trigH < nominalH - 10.0f) {
                    const float lift = (std::min)(nominalH - trigH, 18.0f);
                    bf.centre.z += lift;
                }
            }
            for (int k = 0; k < hands[h].n; ++k) {
                if (inButtonZone(hands[h].pts[k], bf, bz)) {
                    inside[h] = true;
                    hitTrig[h] = g_physTrig[i];
                    const HV3 d = hsub(hands[h].pts[k], bf.centre);
                    hitAt[h] = { hdot(d, bf.out), hdot(d, bf.right), hdot(d, bf.up) };
                }
                if (inButtonZone(hands[h].pts[k], bf, bz, bz.rearm)) nearZone[h] = true;
            }
        }
    }
    // Where the nearest trigger is, against where the game's own animation puts the hand: the
    // numbers a misplaced zone would be tuned from.
    if (nearest != s_nearest) {
        s_nearest = nearest;
        TriggerFrame f; int type = 0;
        char nm[64];
        if (nearest && PhysTriggerPose(nearest, &f, &type)) {
            const float feet = pawnLoc[2] - 90.0f;
            const float standDist = type == 1 ? 40.0f : 48.0f;
            const float gx = f.centre.x + f.out.x * standDist - pawnLoc[0];
            const float gy = f.centre.y + f.out.y * standDist - pawnLoc[1];
            const float animUp = type == 1 ? kPhysValveUp : type == 2 ? kPhysButtonHighUp : kPhysButtonUp;
            Log("[phys-button] near %s (%s): %.0f UU above the feet (the game's own %s is at %.0f), its stand point"
                " %.0f UU away", PhysTrigName(nearest, nm, sizeof(nm)),
                type == 1 ? "valve" : type == 2 ? "high button" : "button", f.centre.z - feet,
                type == 1 ? "wheel centre" : "press", animUp, sqrtf(gx * gx + gy * gy));
        }
    }

    for (int h = 0; h < 2; ++h) {
        // Buttons: one press per push into the button.
        if (g_physPresser.update(h, now, hands[h].tracked, inside[h], nearZone[h])) {
            char nm[64];
            HapticSend(h, 0.5f * g_hapticStrength, 0.03f);
            if (moveState != move::Walking || g_physPend.kind) {
                Log("[phys-button] %s hand touched %s in move %d - not pressed (the game takes Use only while walking)",
                    h ? "right" : "left", PhysTrigName(hitTrig[h], nm, sizeof(nm)), moveState);
            } else {
                PhysPending& p = g_physPend;
                p = PhysPending{};
                p.kind = 1; p.trig = hitTrig[h]; p.hand = h; p.at = now; p.touch = hitAt[h];
                memcpy(p.loc, pawnLoc, 12); p.haveLoc = true;
                p.haveRot = SafeRead(pawn + g_offActorRotation, p.pawnRot, 12);
                p.haveCtl = g_playerCtl && SafeRead(g_playerCtl + g_offActorRotation, p.ctlRot, 12);
                ++g_physUseRequests;
                Log("*** [phys-button] %s hand pushed %s (%.0f UU %s it, %.0f right, %.0f up) - asking the game to"
                    " press it", h ? "right" : "left", PhysTrigName(hitTrig[h], nm, sizeof(nm)), std::fabs(p.touch.x),
                    p.touch.x < 0.0f ? "into" : "in front of", p.touch.y, p.touch.z);
            }
        }
        // Valves: closing a hand on the wheel grabs it.
        const bool grabbing = onWheelNow[h] && hands[h].grip > 0.6f;
        if (grabbing && !s_onWheel[h] && g_physValveParked.active && wheelTrig[h] == g_physValveParked.trig &&
            (moveState == move::Walking || moveState == 15)) {
            uint32_t weapon = 0;
            if (!(g_offWeapon >= 0 && SafeU32(pawn + g_offWeapon, &weapon) && weapon >= 0x10000)) {
                PhysValveSession& v = g_physValveS;
                v = g_physValveParked;
                g_physValveParked = PhysValveSession{};
                v.lastHeld = now;
                const WheelHand wh = wheelHand(hands[h].palm, v.frame);
                if (wh.valid) {
                    v.holding[h] = true;
                    v.grabOffsetDeg[h] = wrapDeg(wh.angleDeg - v.wheelAngleDeg);
                    v.grabRadius[h] = v.rimRadius;
                    v.grabAxial[h] = 3.0f;
                    PhysValveUpdatePinned(v, h);
                }
                HapticSend(h, 0.45f * g_hapticStrength, 0.04f);
                Log("*** [phys-valve] %s hand took the parked wheel back: rev %d of %d, %.0f deg into this rev",
                    h ? "right" : "left", v.curRev, v.nRevs, v.revDeg);
                s_onWheel[h] = grabbing;
                continue;
            }
        }
        if (grabbing && !s_onWheel[h] && !g_physPend.kind && moveState == move::Walking) {
            char nm[64];
            uint32_t weapon = 0;
            if (g_offWeapon >= 0 && SafeU32(pawn + g_offWeapon, &weapon) && weapon >= 0x10000) {
                Log("[phys-valve] %s hand gripped %s while holding a gun - not grabbed", h ? "right" : "left",
                    PhysTrigName(wheelTrig[h], nm, sizeof(nm)));
            } else {
                PhysPending& p = g_physPend;
                p = PhysPending{};
                p.kind = 2; p.trig = wheelTrig[h]; p.hand = h; p.at = now;
                memcpy(p.loc, pawnLoc, 12); p.haveLoc = true;
                p.haveRot = SafeRead(pawn + g_offActorRotation, p.pawnRot, 12);
                p.haveCtl = g_playerCtl && SafeRead(g_playerCtl + g_offActorRotation, p.ctlRot, 12);
                ++g_physUseRequests;
                HapticSend(h, 0.45f * g_hapticStrength, 0.04f);
                Log("*** [phys-valve] %s hand closed on %s - asking the game to start turning it", h ? "right" : "left",
                    PhysTrigName(wheelTrig[h], nm, sizeof(nm)));
            }
        }
        s_onWheel[h] = grabbing;
    }
}

static void PhysGameTick(uintptr_t pawn)
{
    using namespace mevr::phys;
    if (pawn != g_playerPawn || g_offMoveState < 0 ||
        InterlockedCompareExchange(&g_physMetadataReady, 0, 0) != 1) return;
    uint8_t st = 0xFF;
    if (!SafeRead(pawn + g_offMoveState, &st, 1)) return;
    const int moveState = st;

    PhysDebugTeleportTick(pawn, moveState);
    PhysMoveFlagsTick(pawn);
    PhysCrouchLedgesTick(pawn, moveState);
    PhysLookFreeTick(pawn, moveState);

    // Zipline hands-below-head disengage (crouch to disengage still functions untouched).
    {
        static bool   s_onZip = false;
        static double s_zipEnterAt = 0.0;
        static double s_zipLowSince = 0.0;
        if (moveState == 28 /* ZipLine */ && g_motionHands && !g_standardControllerActive && !g_menuBlocksGameplay) {
            const double nowS = NowMs() * 0.001;
            if (!s_onZip) {
                s_onZip = true;
                s_zipEnterAt = nowS;
                s_zipLowSince = 0.0;
            }
            if (nowS - s_zipEnterAt >= 0.35) {
                const bool lTr = g_swingL.tracked, rTr = g_swingR.tracked;
                const bool lLow = lTr && g_swingL.rel.y < -0.15f;
                const bool rLow = rTr && g_swingR.rel.y < -0.15f;
                const bool lowered = (lTr && rTr) ? (lLow && rLow) : (lLow || rLow);
                if (lowered) {
                    if (s_zipLowSince <= 0.0) s_zipLowSince = nowS;
                    if (nowS - s_zipLowSince >= 0.08) {
                        const int r = PhysSetMove(pawn, (unsigned char)mevr::phys::move::Falling);
                        Log("*** [zipline] hands lowered below head (L %+.2f R %+.2f m) -> disengaged (SetMove Falling %d)",
                            g_swingL.rel.y, g_swingR.rel.y, r);
                        s_onZip = false;
                        s_zipLowSince = 0.0;
                    }
                } else {
                    s_zipLowSince = 0.0;
                }
            }
        } else {
            s_onZip = false;
            s_zipLowSince = 0.0;
        }
    }

    // Damage trace: "the camera jumps up when I'm hit". Nothing named it in the log, so for
    // ~0.75 s after the health drops this records, per tick, every channel that could move the
    // view: camera position against the pawn's, the pawn camera rotation against the
    // controller's (the authored camera animation), the move state, and the render-side
    // pitch/yaw trace (g_camBurst). One report is enough to see which channel jumps.
    {
        static int32_t s_hp = -1; static int s_traceLeft = 0; static float s_camZ0 = 0, s_pawnZ0 = 0;
        int32_t hp = 0;
        if (PhysRead(pawn, PFHealth, &hp, 4)) {
            if (s_hp >= 0 && hp < s_hp && hp >= 0) {
                float cl[3], cf[3], pl[3];
                const bool camOk = GetCameraPose(cl, cf);
                const bool pawnOk = g_offActorLocation >= 0 && SafeRead(pawn + g_offActorLocation, pl, sizeof(pl));
                s_camZ0 = camOk ? cl[2] : 0.0f; s_pawnZ0 = pawnOk ? pl[2] : 0.0f;
                Log("*** [damage] health %d -> %d (move %d) - tracing the view for 45 ticks", s_hp, hp, moveState);
                s_traceLeft = 45;
                if (hp > 0) g_damageHoldUntil = g_frames + 70;   // ~0.8 s: hold the view still
                if (g_camBurst < 60) g_camBurst = 60;
            }
            s_hp = hp;
        }
        if (s_traceLeft > 0) {
            --s_traceLeft;
            float cl[3] = {0,0,0}, cf[3] = {0,0,0}, pl[3] = {0,0,0};
            GetCameraPose(cl, cf);
            if (g_offActorLocation >= 0) SafeRead(pawn + g_offActorLocation, pl, sizeof(pl));
            int32_t camRot[3] = {0,0,0}, ctlRot[3] = {0,0,0};
            if (g_offCamRot >= 0) SafeRead(pawn + g_offCamRot, camRot, sizeof(camRot));
            if (g_playerCtl && g_offActorRotation >= 0) SafeRead(g_playerCtl + g_offActorRotation, ctlRot, sizeof(ctlRot));
            const float k = 360.0f / 65536.0f;
            Log("[damage] t-%02d move %d hp %d | camZ %+.1f pawnZ %+.1f (from the hit) | camPitch %.1f ctlPitch %.1f"
                " camYaw-ctlYaw %.1f | anim P %.1f Y %.1f R %.1f",
                44 - s_traceLeft, moveState, s_hp, cl[2] - s_camZ0, pl[2] - s_pawnZ0,
                (int16_t)(camRot[0] & 0xFFFF) * k, (int16_t)(ctlRot[0] & 0xFFFF) * k,
                YawDelta(camRot[1], ctlRot[1]) * k, g_animNow[0], g_animNow[1], g_animNow[2]);
        }
    }

    FreeGripGameTick(pawn, moveState);
    PhysInteractTick(pawn, moveState);

    // Execute queued Double-Hand Shove 1-frame handshake on the game thread:
    //   Stage 1: TdPawn::SetMove(WallClimb180TurnJump = 50) for 1 single tick (~11 ms) so UE3's
    //            StartMove() fires the tutorial's completion trigger, sound, and stats.
    //   Stage 2 (next tick): TdPawn::SetMove(Falling = 2) + restore pre-shove yaw + apply
    //            22 UU outward nudge & launch velocity -> zero visible auto-rotation and zero
    //            IntoGrab lockout on the opposite ledge.
    {
        static int32_t s_wcSavedPawnYaw = 0;
        static int32_t s_wcSavedCtlYaw  = 0;
        static bool    s_wcHaveSavedYaw = false;
        const LONG stage = InterlockedCompareExchange(&g_wcPendingSetFalling, 0, 0);
        if (stage == 1 || stage == 2) {
            if (g_peSlot == -1) {
                uintptr_t mv = 0; char kind[64] = "";
                if (ReadMoveClassName(pawn, move::Walking, kind, sizeof(kind), &mv) && mv)
                    DumpVtableSlots(pawn, "wc pawn", mv, "wc move", 120);
            }
            auto callSetMove = [&](unsigned char targetMove) -> int {
                uint32_t vt = 0, pe = 0;
                if (g_wcSetMoveFault || g_peSlot < 0 || !g_wcSetMoveFn || g_wcSetMoveArgOff < 0 ||
                    !SafeU32(pawn, &vt) || !SafeU32(vt + g_peSlot * 4, &pe) || pe < g_textLo || pe >= g_textHi)
                    return -1;
                alignas(16) unsigned char parms[256];
                memset(parms, 0, sizeof(parms));
                parms[g_wcSetMoveArgOff] = targetMove;
                __try {
                    ((PkProcessEventFn)pe)((void*)pawn, (void*)g_wcSetMoveFn, parms, nullptr);
                    if (g_wcSetMoveRetOff >= 0 && g_wcSetMoveRetMask)
                        return ((*(const uint32_t*)(parms + g_wcSetMoveRetOff)) & g_wcSetMoveRetMask) ? 1 : 0;
                    return 1;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    g_wcSetMoveFault = true;
                    Log("*** [wallclimb] TdPawn::SetMove(%u) FAULTED", (unsigned)targetMove);
                    return -2;
                }
            };

            bool runStage2Now = (stage == 2);
            if (stage == 1) {
                s_wcHaveSavedYaw = false;
                if (g_offActorRotation >= 0) {
                    if (SafeRead(pawn + g_offActorRotation + 4, &s_wcSavedPawnYaw, 4)) {
                        s_wcSavedCtlYaw = s_wcSavedPawnYaw;
                        if (g_playerCtl) SafeRead(g_playerCtl + g_offActorRotation + 4, &s_wcSavedCtlYaw, 4);
                        s_wcHaveSavedYaw = true;
                    }
                }
                const int r50 = callSetMove(50); // MOVE_WallClimb180TurnJump
                uint8_t st50 = 0xFF;
                SafeRead(pawn + g_offMoveState, &st50, 1);
                if (r50 == 1 && st50 == 50) {
                    // Restore yaw on tick 0 too so even the single handshake frame has zero visual snap.
                    if (s_wcHaveSavedYaw && g_offActorRotation >= 0) {
                        __try {
                            *(int32_t*)(pawn + g_offActorRotation + 4) = s_wcSavedPawnYaw;
                            if (g_playerCtl) *(int32_t*)(g_playerCtl + g_offActorRotation + 4) = s_wcSavedCtlYaw;
                        } __except (EXCEPTION_EXECUTE_HANDLER) {}
                    }
                    InterlockedExchange(&g_wcPendingSetFalling, 2);
                    Log("*** [wallclimb] Handshake stage1: SetMove(WallClimb180Jump=50) -> ret=1 moveAfter=50 (1-tick tutorial pass)");
                } else {
                    Log("*** [wallclimb] Handshake stage1: SetMove(50) -> ret=%d moveAfter=%d; falling back to SetMove(Falling)", r50, (int)st50);
                    runStage2Now = true;
                }
            }

            if (runStage2Now) {
                InterlockedExchange(&g_wcPendingSetFalling, 0);
                const int r2 = callSetMove((unsigned char)move::Falling); // MOVE_Falling = 2
                // Erase any yaw change from the 1-tick WallClimb180TurnJump frame.
                if (s_wcHaveSavedYaw && g_offActorRotation >= 0) {
                    __try {
                        *(int32_t*)(pawn + g_offActorRotation + 4) = s_wcSavedPawnYaw;
                        if (g_playerCtl) *(int32_t*)(g_playerCtl + g_offActorRotation + 4) = s_wcSavedCtlYaw;
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
                // Apply 22 UU outward nudge away from Wall A + full launch velocity.
                if (g_offActorLocation >= 0 && (g_wcLaunchOutDir[0] != 0.0f || g_wcLaunchOutDir[1] != 0.0f)) {
                    float pl[3];
                    if (SafeRead(pawn + g_offActorLocation, pl, sizeof(pl))) {
                        pl[0] += g_wcLaunchOutDir[0] * 22.0f;
                        pl[1] += g_wcLaunchOutDir[1] * 22.0f;
                        SIZE_T wrote = 0;
                        WriteProcessMemory(GetCurrentProcess(), (LPVOID)(pawn + g_offActorLocation),
                                           pl, sizeof(pl), &wrote);
                    }
                }
                if (g_offVelocity >= 0) {
                    const float v[3] = { g_wallClimbLaunchVel.x, g_wallClimbLaunchVel.y, g_wallClimbLaunchVel.z };
                    SIZE_T wrote = 0;
                    WriteProcessMemory(GetCurrentProcess(), (LPVOID)(pawn + g_offVelocity),
                                       v, sizeof(v), &wrote);
                }
                g_wallClimbVelHold = 4;
                g_tutShoveLaunched = true;
                uint8_t stAfter = 0xFF;
                SafeRead(pawn + g_offMoveState, &stAfter, 1);
                Log("*** [wallclimb] Handshake stage2: SetMove(Falling) -> ret=%d moveAfter=%d | vel (%.0f %.0f %.0f)",
                    r2, (int)stAfter, g_wallClimbLaunchVel.x, g_wallClimbLaunchVel.y, g_wallClimbLaunchVel.z);
            }
        }
    }

    // LedgeWalk(30) trace, 4 Hz: "goes into the animation, but the stick doesn't move me". The pad
    // report shows full stick deflection reaching the game, so this records what the game does
    // with it - position, velocity, pawn vs controller yaw - to tell a stalled entry alignment
    // (yaw fight) from input that the move discards.
    {
        static double s_lwNext = 0.0;
        static double s_lwStart = 0.0;
        static int    s_lwPrev = -1;
        const double now = NowMs() / 1000.0;
        if (moveState == 30 && s_lwPrev != 30) { s_lwStart = now; s_lwNext = 0.0; }
        if (moveState != 30 && s_lwPrev == 30)
            Log("[ledgewalk] left after %.2f s -> move %d", now - s_lwStart, moveState);
        s_lwPrev = moveState;
        if (moveState == 30 && now >= s_lwNext) {
            s_lwNext = now + 0.25;
            float loc[3] = { 0, 0, 0 }, vel[3] = { 0, 0, 0 };
            int32_t pawnYaw = 0, ctlYaw = 0;
            if (g_offActorLocation >= 0) SafeRead(pawn + g_offActorLocation, loc, sizeof(loc));
            if (g_offVelocity >= 0) SafeRead(pawn + g_offVelocity, vel, sizeof(vel));
            if (g_offActorRotation >= 0) {
                SafeRead(pawn + g_offActorRotation + 4, &pawnYaw, 4);
                if (g_playerCtl) SafeRead(g_playerCtl + g_offActorRotation + 4, &ctlYaw, 4);
            }
            EnterCriticalSection(&g_padLock);
            const SHORT lx = g_pad.Gamepad.sThumbLX, ly = g_pad.Gamepad.sThumbLY;
            LeaveCriticalSection(&g_padLock);
            const float toDeg = 360.0f / 65536.0f;
            Log("[ledgewalk] t+%.2f stick sent (%+.2f %+.2f) | loc (%.0f %.0f %.0f) vel (%.0f %.0f %.0f) | "
                "pawn yaw %.1f ctl yaw %.1f (diff %.1f) | moveInputBlocked %d",
                now - s_lwStart, lx / 32767.0f, ly / 32767.0f, loc[0], loc[1], loc[2],
                vel[0], vel[1], vel[2], (float)(pawnYaw & 0xFFFF) * toDeg, (float)(ctlYaw & 0xFFFF) * toDeg,
                (float)(int16_t)(uint16_t)((ctlYaw - pawnYaw) & 0xFFFF) * toDeg, (int)g_moveInputBlocked);
        }
    }

    // Training "Turn 180" override (tutorial only). The map's own check wants a ledge grab inside
    // one particular volume and resets the player in others; the VR shove doesn't satisfy it. So
    // once the player has shoved off a wall during that challenge, the end of that airtime -
    // whatever it is: landing, grab, vault, another wall run, or the tutorial's own reset -
    // passes the challenge through the tutorial's own completion function.
    {
        static bool   s_tutArmed = false;
        static double s_tutArmedAt = 0.0;
        const bool launched = g_tutShoveLaunched;
        g_tutShoveLaunched = false;
        if ((launched || s_tutArmed) && g_tutChallengeDoneFn) {
            uint32_t world = 0, game = 0;
            uint8_t challenge = 0;
            const bool inTurn180 =
                PhysRead(pawn, PFWorldInfo, &world, 4) && world >= 0x10000 &&
                PhysRead(world, PFGame, &game, 4) && game >= 0x10000 &&
                IsAOfClass(game, "TdSPTutorialGame") &&
                PhysRead(game, PFActiveChallenge, &challenge, 1) && challenge == kTutEmcTurn180;
            const double now = NowMs() / 1000.0;
            if (launched) {
                if (!inTurn180)
                    Log("[tutorial] wall shove outside Turn180 (game %p, active challenge %u)",
                        (void*)(uintptr_t)game, (unsigned)challenge);
                if (inTurn180 && !s_tutArmed) {
                    s_tutArmed = true; s_tutArmedAt = now;
                    Log("*** [tutorial] Turn180: wall shove registered; challenge passes when this airtime ends");
                }
            } else if (!inTurn180) {
                s_tutArmed = false;
                Log("[tutorial] Turn180: challenge no longer active (challenge=%u); override disarmed",
                    (unsigned)challenge);
            } else if (now - s_tutArmedAt > 15.0) {
                s_tutArmed = false;
                Log("[tutorial] Turn180: no landing/grab within 15 s of the shove; override disarmed");
            } else if (moveState != move::Falling && moveState != 50) {
                s_tutArmed = false;
                uint32_t vt = 0, pe = 0;
                if (g_physCallFault || g_peSlot < 0 || !g_playerCtl || !SafeU32(game, &vt) ||
                    !SafeU32(vt + g_peSlot * 4, &pe) || pe < g_textLo || pe >= g_textHi) {
                    Log("*** [tutorial] Turn180: cannot call ChallegeCompleted (ctl=%p peSlot=%d)",
                        (void*)g_playerCtl, g_peSlot);
                } else {
                    alignas(16) unsigned char parms[256];
                    memset(parms, 0, sizeof(parms));
                    *(uint32_t*)(parms + g_tutDoneArgPawn) = (uint32_t)pawn;
                    *(uint32_t*)(parms + g_tutDoneArgCtl) = (uint32_t)g_playerCtl;
                    __try {
                        ((PkProcessEventFn)pe)((void*)game, (void*)g_tutChallengeDoneFn, parms, nullptr);
                        uint8_t after = 0xFF;
                        PhysRead(game, PFActiveChallenge, &after, 1);
                        Log("*** [tutorial] Turn180: airtime ended in move %d %.2f s after the shove -> "
                            "challenge PASSED (active challenge now %u)", moveState, now - s_tutArmedAt,
                            (unsigned)after);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {
                        g_physCallFault = true;
                        Log("*** [tutorial] Turn180: ChallegeCompleted FAULTED");
                    }
                }
            }
        }
    }
    if (g_physCensus) {
        static uintptr_t censusPawn = 0;
        static double seen = -1.0;
        const double now = NowMs() / 1000.0;
        if (censusPawn != pawn) { censusPawn = pawn; seen = now; }
        static uintptr_t donePawn = 0;
        // After the debug teleport when there is one, so the distances are from the test site.
        bool hopped = !g_physTeleport;
        for (int i = 0; i < g_physHopCount; ++i) hopped = hopped || g_physHops[i].done;
        static double hopSeen = -1.0;
        if (hopped && hopSeen < 0.0) hopSeen = now;
        if (donePawn != pawn && moveState == move::Walking && hopped && now - hopSeen > 2.0 && now - seen > 8.0) {
            donePawn = pawn; PhysCensus(pawn);
        }
    }

    // Velocity and facing, the same quantities the game's barge test uses.
    float vel[3] = {}; int32_t rot[3] = {};
    float speed2D = 0.0f, fwdDot = 0.0f;
    if (g_offVelocity >= 0 && g_offActorRotation >= 0 && SafeRead(pawn + g_offVelocity, vel, 12) &&
        SafeRead(pawn + g_offActorRotation, rot, 12) && std::isfinite(vel[0]) && std::isfinite(vel[1])) {
        speed2D = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
        const float yaw = (float)rot[1] * (6.2831853f / 65536.0f);
        if (speed2D > 1.0f) fwdDot = (cosf(yaw) * vel[0] + sinf(yaw) * vel[1]) / speed2D;
    }
    uint32_t weapon = 0;
    const bool armed = g_offWeapon >= 0 && SafeU32(pawn + g_offWeapon, &weapon) && weapon >= 0x10000;

    PhysShared in = PhysSnapshot();
    const BargeConfig bc;
    bool asked = false, yes = false;
    uintptr_t hit = 0;
    if (g_physDoorBarge && bargeWorthAsking(moveState, speed2D, fwdDot, in.shoveRecent, bc)) {
        static double nextAsk = 0.0;
        const double now = NowMs() / 1000.0;
        if (now >= nextAsk) {            // a trace a frame is cheap, but there is no need for more
            nextAsk = now + 0.025;
            asked = true;
            yes = PhysAskBarge(pawn, &hit);
        }
    }

    float balance = 0.0f; bool danger = false, balanceValid = false;
    if (moveState == move::Balance) {
        uintptr_t move = 0; char kind[64] = "";
        if (ReadMoveClassName(pawn, move::Balance, kind, sizeof(kind), &move) && move &&
            !strcmp(kind, "TdMove_Balance") && PhysRead(move, PFBalanceFactor, &balance, 4) &&
            std::isfinite(balance)) {
            balanceValid = true;
            PhysBool(move, PFBalanceDanger, &danger);
        }
    }

    uint8_t physics = 0;
    const bool falling = PhysRead(pawn, PFPhysics, &physics, 1) && physics == 2;

    // The landing roll: while the player's squat has armed it, keep the game's own "roll was
    // asked for" time fresh, so whenever the pawn touches down the game sees a request from this
    // very frame. The game still decides whether the drop was high enough to roll.
    if (in.rollArmed && falling && g_physLandingRoll) {
        uint32_t world = 0; float t = 0.0f;
        if (PhysRead(pawn, PFWorldInfo, &world, 4) && world >= 0x10000 &&
            PhysRead(world, PFTimeSeconds, &t, 4) && std::isfinite(t) && g_physFields[PFRollTrigger].offset >= 0) {
            __try { *(float*)(pawn + g_physFields[PFRollTrigger].offset) = t; }
            __except (EXCEPTION_EXECUTE_HANDLER) { g_physLandingRoll = false; Log("*** [phys] roll write faulted; LandingRoll off"); }
        }
    }

    if (g_padLockReady) {
        EnterCriticalSection(&g_padLock);
        if (asked) {
            g_phys.bargeAskedAt = NowMs() / 1000.0;
            g_phys.bargeYesRun = yes ? g_phys.bargeYesRun + 1 : 0;
            g_phys.bargeYes = yes;
        } else if (moveState != move::Walking) {
            g_phys.bargeYes = false; g_phys.bargeYesRun = 0;
        }
        g_phys.speed2D = speed2D; g_phys.forwardDot = fwdDot; g_phys.armed = armed;
        g_phys.balanceValid = balanceValid; g_phys.balanceFactor = balance; g_phys.balanceDanger = danger;
        g_phys.falling = falling;
        g_phys.useRequests = g_physUseRequests;
        g_phys.physicalTargets = g_physTrigCount > 0;
        LeaveCriticalSection(&g_padLock);
    }

    if (g_physDebug && asked) {
        static bool lastYes = false;
        if (yes != lastYes) {
            char cls[64] = "";
            if (hit) ReadClassName(hit, cls, sizeof(cls));
            Log("[phys] barge test %s  speed %.0f fwd %.2f%s%s", yes ? "YES" : "no", speed2D, fwdDot,
                hit ? "  target " : "", cls);
            lastYes = yes;
        }
    }
}

// ---------------------------------------------------------------- pad thread
static mevr::phys::BalanceMapper g_physBalance;
static mevr::phys::BargeTrigger  g_physBarge;
static mevr::phys::PushDetector  g_physShove, g_physReach;
static mevr::phys::LandingRoll   g_physRoll;
static mevr::phys::ReachUse      g_physUse;
static mevr::phys::BalanceTerms g_physBalanceTerms;

static PhysPadOut PhysPadTick(XrTime when, int moveState, bool gameplay)
{
    using namespace mevr::phys;
    PhysPadOut out;
    const double now = NowMs() / 1000.0;
    static double prev = 0.0;
    const float dt = (prev > 0.0 && now > prev) ? (float)(std::min)(now - prev, 0.1) : 0.0f;
    prev = now;
    (void)when;
    const PhysShared sh = PhysSnapshot();
    const bool hands = g_motionHands && !g_standardControllerActive && g_swingL.tracked && g_swingR.tracked;

    // ---- hand pushes: shove (fast) and reach (slow, further) ----
    HandSample hs[2];
    const ArmSwingHand* h2[2] = { &g_swingL, &g_swingR };
    for (int h = 0; h < 2; ++h) {
        hs[h].tracked = hands && g_headAxesOk && h2[h]->tracked;
        hs[h].fwdM = h2[h]->rel.x * g_headForward.x + h2[h]->rel.z * g_headForward.z;
        hs[h].fwdSpeed = h2[h]->vel.x * g_headForward.x + h2[h]->vel.z * g_headForward.z;
        hs[h].grip = g_gripValue[h];
    }
    const int shove = g_physShove.update(hs, shoveConfig());
    const int reach = g_physReach.update(hs, reachConfig());

    // ---- door barge ----
    BargeInputs bi;
    bi.enabled = g_physDoorBarge;
    bi.gameplay = gameplay && !g_standardControllerActive;
    bi.moveState = moveState;
    bi.speed2D = sh.speed2D;
    bi.forwardDot = sh.forwardDot;
    bi.gameYes = sh.bargeYes;
    bi.gameYesAge = sh.bargeAskedAt >= 0.0 ? (float)(now - sh.bargeAskedAt) : 1e9f;
    bi.gameYesRun = sh.bargeYesRun;
    bi.holdingWeapon = sh.armed;
    bi.shove = shove != 0 && moveState == move::Walking;
    const long before = g_physBarge.count();
    out.attack = g_physBarge.update(now, bi, BargeConfig{});
    if (g_physBarge.count() != before)
        Log("*** [phys] DOOR BARGE #%ld by %s - speed %.0f UU/s, facing %.2f, game test yes x%d",
            g_physBarge.count(), g_physBarge.lastWhy() == BargeWhy::Sprint ? "sprint" : "shove",
            sh.speed2D, sh.forwardDot, sh.bargeYesRun);
    if (shove && g_physDebug) Log("[phys] shove gesture (%s hand)", (shove & 2) ? "right" : "left");

    // ---- beam balance ----
    if (moveState == move::Balance && g_balanceRoll && g_padEnabled) {
        BalanceSample s;
        s.headRollDeg = g_headRoll * 57.29578f * g_balanceRollSign;
        s.handsTracked = hands;
        s.relL = { g_swingL.rel.x, g_swingL.rel.y, g_swingL.rel.z };
        s.relR = { g_swingR.rel.x, g_swingR.rel.y, g_swingR.rel.z };
        s.headPosValid = g_swingHeadPosValid;
        s.headPos = { g_swingHeadPos.x, g_swingHeadPos.y, g_swingHeadPos.z };
        s.rightX = g_headRight.x; s.rightZ = g_headRight.z;
        BalanceConfig c;
        c.headDeadDeg = g_balanceRollDeadDeg;
        c.headFullDeg = g_balanceRollFullDeg > c.headDeadDeg + 1.0f ? g_balanceRollFullDeg : c.headDeadDeg + 14.0f;
        out.balance = gameplay ? g_physBalance.update(dt, s, c, g_physBalanceInput, g_physBalanceGain,
                                                      &g_physBalanceTerms) : 0.0f;
        // The cue: buzz the hand on the side Faith is tipping towards, so the correction (lean the
        // other way) is felt rather than read off a horizon the roll lock keeps level.
        static double nextCue = 0.0;
        if (g_physHapticBalance && gameplay && sh.balanceValid && g_motionHands && !g_standardControllerActive &&
            now >= nextCue) {
            nextCue = now + 0.1;
            const BalanceCue cue = balanceCue(sh.balanceFactor, sh.balanceDanger, BalanceCueConfig{});
            for (int h = 0; h < 2; ++h)
                if (cue.amp[h] > 0.0f) HapticSend(h, cue.amp[h] * g_hapticStrength, 0.08f);
        }
        static double nextLog = 0.0;
        if (g_physDebug && now >= nextLog) {
            nextLog = now + 0.1;
            Log("[phys-beam] factor %+.3f%s  strafe %+.2f = head %+.2f (%+.1f deg) arms %+.2f (%+.1f deg, span %.2f m)"
                " lean %+.2f (%+.3f m)", sh.balanceFactor, sh.balanceDanger ? " DANGER" : "", out.balance,
                g_physBalanceTerms.head, s.headRollDeg, g_physBalanceTerms.arms, g_physBalanceTerms.armsDeg,
                g_physBalanceTerms.spanM, g_physBalanceTerms.lean, g_physBalanceTerms.leanM);
        }
    } else {
        g_physBalance.reset();
        g_physBalanceTerms = BalanceTerms{};
    }
    g_physBalanceOut = out.balance;

    // ---- landing roll ----
    const bool airborne = sh.falling;
    const float drop = g_haveCrouchBaseline ? g_crouchBaselineY - g_swingHeadPosY : 0.0f;
    LandingRollConfig rc;
    rc.dropM = (std::max)(0.10f, g_swingCrouchDrop * 0.6f);
    const bool rollEnabled = g_physLandingRoll && gameplay && hands && !g_seatedMode && g_haveCrouchBaseline &&
                             g_pkMode == PK_NONE;
    const long rollsBefore = g_physRoll.count();
    const bool rollArmed = g_physRoll.update(now, rollEnabled, airborne, drop, rc);
    if (g_physRoll.count() != rollsBefore)
        Log("*** [phys] LANDING ROLL armed #%ld - squat %.2f m while falling (move %d)", g_physRoll.count(), drop,
            moveState);
    if (g_physRoll.landedArmed() && g_physDebug) Log("[phys] touched down with the roll armed");

    // ---- reach to use (a short Use tap; the game fires Use on release) ----
    ReachUseInputs ri;
    ri.enabled = g_physReachToUse;
    ri.gameplay = gameplay && hands;
    ri.moveState = moveState;
    ri.speed2D = sh.speed2D;
    ri.armSwinging = g_swingNow > 0.8f;
    ri.reach = reach != 0;
    // A gripping hand extended >= 35 cm forward (grabbing a valve wheel) also counts as a reach.
    const bool gripReach = (hs[0].tracked && hs[0].fwdM >= 0.35f && hs[0].grip > 0.5f) ||
                           (hs[1].tracked && hs[1].fwdM >= 0.35f && hs[1].grip > 0.5f);
    if (!ri.reach && gripReach && !sh.armed && !g_freeGripActive) ri.reach = true;
    // Where the level's buttons and valves are known, the hand has to be ON one (the game thread
    // decides that and counts it in useRequests); a reach into thin air presses nothing. The
    // gesture above is only the fallback for a level the trigger scan could not read.
    static long s_seenRequests = 0;
    const bool handRequest = sh.useRequests != s_seenRequests;
    s_seenRequests = sh.useRequests;
    if (sh.physicalTargets) ri.reach = false;
    if (handRequest) {
        ri.reach = true;
        ri.speed2D = 0.0f;          // the hand is on the button: intent is not in question
        ri.armSwinging = false;
    }
    static bool s_useWasDown = false;
    const long usesBefore = g_physUse.count();
    out.use = g_physUse.update(now, ri, ReachUseConfig{});
    if (g_physUse.count() != usesBefore && handRequest)
        Log("[phys] Use tapped for a hand on a button/valve (#%ld, move %d)", g_physUse.count(), moveState);
    else if (g_physUse.count() != usesBefore)
        Log("*** [phys] REACH TO USE #%ld (%s hand) - Use tapped in move %d, speed %.0f UU/s",
            g_physUse.count(), (reach & 2) || (hs[1].tracked && hs[1].fwdM >= 0.30f) ? "right" : "left",
            moveState, sh.speed2D);
    else if (handRequest)
        Log("*** [phys] a hand asked for Use but it was not tapped (move %d, %s) - the game needs Walking",
            moveState, gameplay && hands ? "cooling down from the last tap" : "hands not tracked / not in gameplay");
    // The game acts on the RELEASE (UseRelease -> Use), and TdMove_Interact only starts from
    // Walking(1) - log the state at release so a button that ignores us can be told apart.
    if (s_useWasDown && !out.use)
        Log("[phys] reach-to-use released in move %d (Interact needs 1)", moveState);
    s_useWasDown = out.use;

    if (g_padLockReady) {
        EnterCriticalSection(&g_padLock);
        g_phys.shoveRecent = g_physBarge.shoveRecent(now);
        g_phys.rollArmed = rollArmed;
        LeaveCriticalSection(&g_padLock);
    }
    return out;
}
