// Free grip, game side. Requirements: docs/FREE_GRIP_SPEC.md. The rules (what counts as an edge,
// when a grip starts and ends, where the body goes, the launch and the climb over) are in
// free_grip.h and tested without the game by tools/test-free-grip.ps1. This file only feeds them
// the game's world and applies their answers to the pawn, on the game thread.
//
// World queries use Actor.FastTrace, the indexed native the pickup code already calls and
// verified in game ("[pickup-native] FastTrace ... wrote=1"). It only says hit or clear; the
// header's probes bisect it into positions.
//
// While a hand holds, the pawn is the mod's: move Falling, physics None, velocity zero, and the
// location written each tick from the hands, swept against the world with FastTrace's box. When
// the last hand opens, physics goes back to Falling with the launch velocity.
namespace fg = mevr::grip;

static fg::HandHold       g_fgHand[2];
static fg::VelocityWindow g_fgVel;
static fg::JumpIntent     g_fgJump;
static bool           g_fgOwning = false;
static float          g_fgGrabPawnZ = 0.0f;
static float          g_fgRadius = 30.0f, g_fgHalfHeight = 90.0f;   // the cylinder right now
// Standing and crouched heights as seen in game (90 and 61 in every log so far), learned as the
// pawn is read; and the height when the grip began. SetMove(Falling) stands a crouched pawn back
// up to 90 WITHOUT moving it, so anything about the body during a grip - its sweep box, where
// its feet are - has to use the height it had when the grab started, not the one it has now.
static float          g_fgStandHalf = 90.0f, g_fgCrouchHalf = 61.0f, g_fgGrabHalf = 90.0f;
static bool           g_fgTraceDead = false;
static long           g_fgReassert = 0;
static bool           g_fgMantleSaid = false;
// The glide onto a top after a mantle (fg::mantleEasePoint): the body still belongs to free grip
// until it arrives, then stands down as before.
static struct FgEase {
    bool   active = false, crouch = false;
    fg::V3 from, to;
    float  t = 0.0f, dur = 0.2f;
} g_fgEase;

// Ladder volumes (vertical pipes), found by a background GObjects walk and bounded on the game
// thread with the bounds reader the pipe code already uses.
static const int      kFgMaxVolumes = 128;
static uintptr_t      g_fgVolumeObj[kFgMaxVolumes];
static volatile LONG  g_fgVolumeObjCount = 0;
static volatile LONG  g_fgScan = 0;            // 0 idle, 1 running, 2 published
static fg::Box            g_fgVolume[kFgMaxVolumes];
static int            g_fgVolumeCount = 0;
static uintptr_t      g_fgScannedPawn = 0;
static LONG           g_fgScannedGen = -1;
static double         g_fgScanAt = 0.0;

static DWORD WINAPI FreeGripScanThread(LPVOID)
{
    const double started = NowMs();
    // FastTrace's function object, for when the pistol/punch features (which normally resolve it)
    // are off.
    if (!g_combatFunctions[CFastTrace].fn) {
        const uintptr_t fn = PkFindFunction("FastTrace", "Actor");
        if (fn) g_combatFunctions[CFastTrace].fn = fn;
    }
    uint32_t data = 0, count = 0;
    LONG found = 0;
    if (g_gobjAddr && SafeU32(g_gobjAddr, &data) && SafeU32(g_gobjAddr + 4, &count) && count < 2000000) {
        for (uint32_t i = 0; i < count && found < kFgMaxVolumes; ++i) {
            uint32_t obj = 0, cls = 0;
            char name[64] = "";
            if (!SafeU32(data + i * 4, &obj) || obj < 0x10000 || !SafeU32(obj + kUObjectClassOff, &cls) ||
                cls < 0x10000 || !ObjNameIs(cls, "TdLadderVolume")) continue;
            if (ReadObjName(obj, name, sizeof(name)) && !strncmp(name, "Default__", 9)) continue;
            g_fgVolumeObj[found++] = obj;
        }
    }
    InterlockedExchange(&g_fgVolumeObjCount, found);
    InterlockedExchange(&g_fgScan, 2);
    Log("[freegrip] scan: %ld ladder volumes (pipes), FastTrace %p, %.0f ms (background thread)",
        (long)found, (void*)g_combatFunctions[CFastTrace].fn, NowMs() - started);
    return 0;
}

static bool FgClear(fg::V3 a, fg::V3 b)
{
    if (g_fgTraceDead || !g_playerPawn) return false;
    struct Trace { MEVR_Vec3 end, start, extent; uint32_t bullet, result; } t{
        { b.x, b.y, b.z }, { a.x, a.y, a.z }, {}, 0, 0 };
    if (!CombatIndexedQuery(g_playerPawn, CFastTrace, &t)) {
        g_fgTraceDead = true;
        Log("*** [freegrip] FastTrace unavailable - free grip cannot see the world and stays off");
        return false;
    }
    return t.result != 0;
}

static bool FgClearBox(fg::V3 a, fg::V3 b, fg::V3 e)
{
    if (g_fgTraceDead || !g_playerPawn) return false;
    struct Trace { MEVR_Vec3 end, start, extent; uint32_t bullet, result; } t{
        { b.x, b.y, b.z }, { a.x, a.y, a.z }, { e.x, e.y, e.z }, 0, 0 };
    if (!CombatIndexedQuery(g_playerPawn, CFastTrace, &t)) { g_fgTraceDead = true; return false; }
    return t.result != 0;
}

static int FgSetMove(uintptr_t pawn, unsigned char move)
{
    uint32_t vt = 0, pe = 0;
    if (g_wcSetMoveFault || g_peSlot < 0 || !g_wcSetMoveFn || g_wcSetMoveArgOff < 0 ||
        !SafeU32(pawn, &vt) || !SafeU32(vt + g_peSlot * 4, &pe) || pe < g_textLo || pe >= g_textHi)
        return -1;
    alignas(16) unsigned char parms[256];
    memset(parms, 0, sizeof(parms));
    parms[g_wcSetMoveArgOff] = move;
    __try {
        ((PkProcessEventFn)pe)((void*)pawn, (void*)g_wcSetMoveFn, parms, nullptr);
        if (g_wcSetMoveRetOff >= 0 && g_wcSetMoveRetMask)
            return ((*(const uint32_t*)(parms + g_wcSetMoveRetOff)) & g_wcSetMoveRetMask) ? 1 : 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_wcSetMoveFault = true;
        Log("*** [freegrip] TdPawn::SetMove(%u) FAULTED", (unsigned)move);
        return -2;
    }
}

static void FgWrite(uintptr_t at, const void* v, size_t n)
{
    __try { memcpy((void*)at, v, n); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void FgSetPhysics(uintptr_t pawn, uint8_t phys)
{
    if (g_physFields[PFPhysics].offset >= 0) FgWrite(pawn + g_physFields[PFPhysics].offset, &phys, 1);
}

static void FgSetVelocity(uintptr_t pawn, fg::V3 v)
{
    const float f[3] = { v.x, v.y, v.z };
    if (g_offVelocity >= 0) FgWrite(pawn + g_offVelocity, f, sizeof(f));
    const float zero[3] = { 0, 0, 0 };
    if (g_physFields[PFAcceleration].offset >= 0) FgWrite(pawn + g_physFields[PFAcceleration].offset, zero, sizeof(zero));
}

static void FgReadCollision(uintptr_t pawn)
{
    uint32_t comp = 0;
    float r = 0.0f, h = 0.0f;
    if (g_offActorCollisionComp >= 0 && SafeU32(pawn + g_offActorCollisionComp, &comp) && comp >= 0x10000 &&
        PhysRead(comp, PFCollisionRadius, &r, 4) && PhysRead(comp, PFCollisionHeight, &h, 4) &&
        r > 5.0f && r < 120.0f && h > 20.0f && h < 200.0f) {
        g_fgRadius = r; g_fgHalfHeight = h;
        if (h > g_fgStandHalf) g_fgStandHalf = h;
        if (h < g_fgStandHalf * 0.85f && h > 30.0f) g_fgCrouchHalf = h;
    }
}

static fg::V3 FgExtent() { return fg::V3(g_fgRadius * 0.6f, g_fgRadius * 0.6f, g_fgGrabHalf * 0.85f); }

static bool FreeGripHandTarget(int hand, MEVR_Vec3* target)
{
    if (hand < 0 || hand > 1 || !target || !g_freeGripActive || !g_fgHand[hand].holding) return false;
    target->x = g_fgHand[hand].shown.x;
    target->y = g_fgHand[hand].shown.y;
    target->z = g_fgHand[hand].shown.z;
    return true;
}

static const char* FgKindName(fg::Kind k)
{
    return k == fg::Kind::Edge ? "edge" : k == fg::Kind::Pipe ? "pipe" : k == fg::Kind::Caught ? "game's hold" : "-";
}

static void FgStandDown(uintptr_t pawn, const char* why, bool launch, fg::V3 v)
{
    if (!g_fgOwning) return;
    g_fgOwning = false;
    g_freeGripActive = false;
    if (pawn) {
        FgSetPhysics(pawn, 2);                   // PHYS_Falling
        const int r = FgSetMove(pawn, (unsigned char)fg::MFalling);
        FgSetVelocity(pawn, launch ? v : fg::V3(0, 0, 0));
        Log("*** [freegrip] let go (%s): falling%s, launch (%.0f %.0f %.0f) UU/s, SetMove %d",
            why, launch ? "" : " from rest", v.x, v.y, v.z, r);
    }
}

// Arrive on the top: the stand spot (checked clear), hand the body back, crouch in a low opening.
static void FgEaseFinish(uintptr_t pawn, const char* why)
{
    if (!g_fgEase.active) return;
    g_fgEase.active = false;
    if (pawn && g_offActorLocation >= 0) {
        const float o[3] = { g_fgEase.to.x, g_fgEase.to.y, g_fgEase.to.z };
        FgWrite(pawn + g_offActorLocation, o, sizeof(o));
    }
    FgStandDown(pawn, why, false, fg::V3());
    if (pawn && g_fgEase.crouch) {
        const int r = FgSetMove(pawn, (unsigned char)fg::MCrouch);
        Log("[freegrip] low opening: crouched on top (SetMove Crouch %d)", r);
    }
}

// PhysDebug only: where the body is and what space is around it, to read a stuck spot from the
// log (2026-11-28, "vents are still unexitable" - the log had no positions to judge it by).
static void FgDebugTick(uintptr_t pawn, int moveState)
{
    if (!g_physDebug || !pawn || g_offActorLocation < 0) return;
    static double lastPos = 0.0, lastScan = 0.0;
    const double now = NowMs();
    if (now - lastPos < 250.0) return;
    lastPos = now;
    float loc[3], vel[3] = { 0, 0, 0 };
    if (!SafeRead(pawn + g_offActorLocation, loc, sizeof(loc))) return;
    if (g_offVelocity >= 0) SafeRead(pawn + g_offVelocity, vel, sizeof(vel));
    FgReadCollision(pawn);
    int32_t yaw = 0;
    if (g_offActorRotation >= 0) SafeRead(pawn + g_offActorRotation + 4, &yaw, 4);
    Log("[pos] move %d loc (%.0f %.0f %.0f) vel (%.0f %.0f %.0f) h %.0f yaw %.0f grip %d",
        moveState, loc[0], loc[1], loc[2], vel[0], vel[1], vel[2], g_fgHalfHeight,
        (float)(yaw & 0xFFFF) * 360.0f / 65536.0f, g_freeGripActive ? 1 : 0);
    if (now - lastScan < 1000.0) return;
    lastScan = now;
    const fg::V3 at(loc[0], loc[1], loc[2]);
    const float feet = loc[2] - g_fgHalfHeight;
    // Farthest clear distance along a direction, to 2 UU, out to maxD.
    auto reach = [](fg::V3 from, fg::V3 dir, float maxD) {
        if (FgClear(from, from + dir * maxD)) return maxD;
        float lo = 0.0f, hi = maxD;
        for (int k = 0; k < 8; ++k) { const float m = 0.5f * (lo + hi); if (FgClear(from, from + dir * m)) lo = m; else hi = m; }
        return lo;
    };
    const float up = reach(fg::V3(at.x, at.y, feet + 10.0f), fg::V3(0, 0, 1), 400.0f);
    char line[600]; int n = 0;
    n += _snprintf(line + n, sizeof(line) - n, "[vent] feet %.0f, ceiling %.0f above the feet |", feet, up + 10.0f);
    for (int d = 0; d < 8; ++d) {
        const float a = d * 0.78539816f;
        const fg::V3 dir(cosf(a), sinf(a), 0.0f);
        const float knee = reach(fg::V3(at.x, at.y, feet + 25.0f), dir, 400.0f);
        const float chest = reach(fg::V3(at.x, at.y, feet + 100.0f), dir, 400.0f);
        // First distance out along the direction with no floor within 40 UU below the feet.
        int drop = 0;
        for (int k = 1; k <= 8 && !drop; ++k) {
            const fg::V3 p = fg::V3(at.x, at.y, feet + 20.0f) + dir * (k * 35.0f);
            if (k * 35.0f > knee) break;
            if (FgClear(p, p - fg::V3(0, 0, 60.0f))) drop = k * 35;
        }
        n += _snprintf(line + n, sizeof(line) - n, " %d:k%.0f/c%.0f%s%d", d * 45, knee, chest,
                       drop ? "/drop" : "", drop);
        if (n >= (int)sizeof(line) - 40) break;
    }
    Log("%s", line);
}

static void FreeGripGameTick(uintptr_t pawn, int moveState)
{
    FgDebugTick(pawn, moveState);
    const fg::Config& c = g_freeGripCfg;
    static double last = 0.0;
    const double now = NowMs();
    float dt = last > 0.0 ? (float)((now - last) * 0.001) : 0.011f;
    last = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    // Seconds since free grip first ran. NOT NowMs()*0.001 as a float: QPC counts from boot, and
    // after a few days up a float of seconds resolves only ~0.03 s - coarser than the 0.08 s
    // window the throw is measured over.
    static double t0 = now;
    const float tsec = (float)((now - t0) * 0.001);

    // Jump intent, read every tick: a press of the jump button (counted by the pad build, gripping
    // or not) or both hands moving up fast. While holding it arms the boost for the release; just
    // after a release it can still add the boost once.
    static long seenPresses = 0;
    const long presses = g_freeGripJumpPresses;
    const bool pressed = presses != seenPresses;
    seenPresses = presses;
    const bool gesture = g_swingL.tracked && g_swingR.tracked &&
                         0.5f * (g_swingL.vel.y + g_swingR.vel.y) > c.jumpGestureUpMps;

    // The pipe list: per level (pawn) and refreshed every 30 s for streamed sections.
    if (c.enabled && g_motionHands) {
        if (g_fgScan == 2) {
            const LONG n = g_fgVolumeObjCount;
            int k = 0;
            for (LONG i = 0; i < n && k < kFgMaxVolumes; ++i) {
                float vl[3] = { 0, 0, 0 }, org[3], ext[3];
                const uintptr_t vol = g_fgVolumeObj[i];
                const bool haveV = g_offActorLocation >= 0 && SafeRead(vol + g_offActorLocation, vl, sizeof(vl));
                bool haveBounds = false;
                float bOrg[3] = { 0, 0, 0 }, bExt[3] = { 0, 0, 0 };
                uint32_t comp = 0;
                if (g_offActorCollisionComp >= 0 && SafeU32(vol + g_offActorCollisionComp, &comp) && comp >= 0x10000)
                    haveBounds = PkDeriveBounds(comp, haveV ? vl : nullptr, bOrg, bExt, nullptr);
                if (!haveBounds) haveBounds = PkDeriveBounds(vol, haveV ? vl : nullptr, bOrg, bExt, nullptr);

                bool have = false;
                // GetLadderLocation(step) returns where Faith's PAWN CENTER sits (~38 UU in front
                // of the visible red pipe/ladder along TdLadderVolume.WallNormal). Stepping -38 UU
                // along WallNormal (or Vector(Ladder.Rotation) as fallback) lands directly on the
                // visible red pipe centerline regardless of the volume's brush pivot.
                if (InterlockedCompareExchange(&g_pipeMetadataReady, 0, 0) == 1 &&
                    g_peSlot >= 0 && !g_pipeCallFault) {
                    int lastStep = -1;
                    if (PipeCall(vol, PELast, &lastStep) && lastStep >= 0 && lastStep <= 4096) {
                        struct StepLoc { int index; float value[3]; } bot{ 0, { NAN, NAN, NAN } },
                                                                      top{ lastStep, { NAN, NAN, NAN } };
                        if (PipeCall(vol, PELocation, &bot) && PipeCall(vol, PELocation, &top) &&
                            std::isfinite(bot.value[0]) && std::isfinite(bot.value[1]) && std::isfinite(bot.value[2]) &&
                            std::isfinite(top.value[0]) && std::isfinite(top.value[1]) && std::isfinite(top.value[2])) {
                            const float lx = 0.5f * (bot.value[0] + top.value[0]);
                            const float ly = 0.5f * (bot.value[1] + top.value[1]);
                            float px = lx, py = ly;
                            const bool boundsSane = haveBounds &&
                                std::isfinite(bOrg[0]) && std::isfinite(bOrg[1]) && std::isfinite(bOrg[2]) &&
                                std::isfinite(bExt[2]) &&
                                sqrtf((bOrg[0] - lx) * (bOrg[0] - lx) + (bOrg[1] - ly) * (bOrg[1] - ly)) < 150.0f;
                            const char* dirSrc = "none";
                            float dirX = 0.0f, dirY = 0.0f;
                            float wn[3] = { 0, 0, 0 };
                            if (g_offLadderWallNormal >= 0 &&
                                SafeRead(vol + g_offLadderWallNormal, wn, sizeof(wn)) &&
                                std::isfinite(wn[0]) && std::isfinite(wn[1])) {
                                const float wnl = sqrtf(wn[0] * wn[0] + wn[1] * wn[1]);
                                if (wnl > 0.5f) {
                                    // WallNormal points from the pipe/wall out toward Faith.
                                    dirX = wn[0] / wnl;
                                    dirY = wn[1] / wnl;
                                    px = lx - dirX * 38.0f;
                                    py = ly - dirY * 38.0f;
                                    dirSrc = "wn";
                                }
                            }
                            if (!strcmp(dirSrc, "none") && g_offActorRotation >= 0) {
                                int32_t vrot[3] = { 0, 0, 0 };
                                if (SafeRead(vol + g_offActorRotation, vrot, sizeof(vrot))) {
                                    const float vyaw = (float)vrot[1] * (6.28318531f / 65536.0f);
                                    dirX = cosf(vyaw);
                                    dirY = sinf(vyaw);
                                    px = lx - dirX * 38.0f;
                                    py = ly - dirY * 38.0f;
                                    dirSrc = "rot";
                                }
                            }
                            if (!strcmp(dirSrc, "none") && boundsSane) {
                                const float dx = bOrg[0] - lx, dy = bOrg[1] - ly;
                                const float dl = sqrtf(dx * dx + dy * dy);
                                if (dl > 4.0f) {
                                    dirX = dx / dl;
                                    dirY = dy / dl;
                                    px = lx + dirX * 38.0f;
                                    py = ly + dirY * 38.0f;
                                    dirSrc = "bOrg";
                                }
                            }
                            // GetLadderLocation(lastStep).Z is Faith's PAWN CENTER (waist) at the
                            // highest scripted climb step; the visible red pipe extends ~160 UU
                            // above that (past Faith's head/overhead reach to the top bracket).
                            float pipeBotZ = (std::min)(bot.value[2], top.value[2]) - 60.0f;
                            float pipeTopZ = (std::max)(bot.value[2], top.value[2]) + 160.0f;
                            if (boundsSane) {
                                const float bb = bOrg[2] - bExt[2];
                                const float bt = bOrg[2] + bExt[2];
                                if (bb < pipeBotZ) pipeBotZ = bb;
                                if (bt > pipeTopZ) pipeTopZ = bt;
                            }
                            org[0] = px; org[1] = py; org[2] = 0.5f * (pipeBotZ + pipeTopZ);
                            ext[0] = 20.0f;
                            ext[1] = 20.0f;
                            ext[2] = 0.5f * (pipeTopZ - pipeBotZ);
                            have = true;
                            if (k < 8)
                                Log("[freegrip] pipe #%d: ladderLoc (%.0f %.0f) %s (%.2f %.2f) -> pipe (%.0f %.0f Z %.0f..%.0f, steps %.0f..%.0f)",
                                    k, lx, ly, dirSrc, dirX, dirY,
                                    px, py, pipeBotZ, pipeTopZ, bot.value[2], top.value[2]);
                        }
                    }
                }
                if (!have && haveBounds) {
                    org[0] = bOrg[0]; org[1] = bOrg[1]; org[2] = bOrg[2];
                    ext[0] = bExt[0]; ext[1] = bExt[1]; ext[2] = bExt[2];
                    have = true;
                }
                if (!have && haveV && std::isfinite(vl[0]) && std::isfinite(vl[1]) && std::isfinite(vl[2])) {
                    org[0] = vl[0]; org[1] = vl[1]; org[2] = vl[2];
                    ext[0] = 40.0f; ext[1] = 40.0f; ext[2] = 600.0f;
                    have = true;
                }
                if (!have) continue;
                g_fgVolume[k].origin = fg::V3(org[0], org[1], org[2]);
                g_fgVolume[k].extent = fg::V3(ext[0], ext[1], ext[2]);
                ++k;
            }
            g_fgVolumeCount = k;
            InterlockedExchange(&g_fgScan, 0);
            Log("[freegrip] %d of %ld pipes bounded", k, (long)n);
        }
        const LONG fgPawnGen = InterlockedCompareExchange(&g_pawnGeneration, 0, 0);
        if (g_fgScan == 0 && (pawn != g_fgScannedPawn || fgPawnGen != g_fgScannedGen || now - g_fgScanAt > 30000.0) &&
            InterlockedCompareExchange(&g_fgScan, 1, 0) == 0) {
            g_fgScannedPawn = pawn;
            g_fgScannedGen = fgPawnGen;
            g_fgScanAt = now;
            HANDLE th = CreateThread(nullptr, 0, FreeGripScanThread, nullptr, 0, nullptr);
            if (th) CloseHandle(th); else InterlockedExchange(&g_fgScan, 0);
        }
    }

    // Anything that ends free grip outright: off, no hands, a cutscene, a new pawn.
    static uintptr_t s_pawn = 0;
    if (pawn != s_pawn) {
        s_pawn = pawn;
        g_fgHand[0] = fg::HandHold(); g_fgHand[1] = fg::HandHold();
        g_fgOwning = false; g_freeGripActive = false;
        g_fgTraceDead = false;
        g_fgEase.active = false;
    }
    // Just let go: a jump press or the gesture now still gives the boost, while in the air.
    if (!g_fgOwning) {
        const bool airborne = moveState == fg::MFalling || moveState == 72;
        fg::V3 add;
        if (!airborne) g_fgJump.cancelLate();
        else if (g_fgJump.late(tsec, pressed || gesture, c, &add)) {
            float v[3] = { 0, 0, 0 };
            if (g_offVelocity >= 0 && SafeRead(pawn + g_offVelocity, v, sizeof(v))) {
                FgSetVelocity(pawn, fg::V3(v[0] + add.x, v[1] + add.y, v[2] + add.z));
                Log("*** [freegrip] late jump boost (%s just after letting go): +(%.0f %.0f %.0f) UU/s",
                    pressed ? "jump pressed" : "jump gesture", add.x, add.y, add.z);
            }
        }
    }

    if (!c.enabled || !g_motionHands || g_cutsceneActive || moveState == fg::MCutscene) {
        FgEaseFinish(pawn, "climbed over (cut short)");
        if (g_fgOwning) FgStandDown(pawn, !c.enabled ? "free grip turned off" : "cutscene", false, fg::V3());
        g_fgHand[0].holding = g_fgHand[1].holding = false;
        return;
    }

    // Gliding onto a top: nothing else happens until the body arrives.
    if (g_fgEase.active) {
        g_fgEase.t += dt;
        const float u = g_fgEase.t / g_fgEase.dur;
        if (u >= 1.0f) { FgEaseFinish(pawn, "climbed over"); return; }
        const fg::V3 p = fg::mantleEasePoint(g_fgEase.from, g_fgEase.to, u);
        FgSetPhysics(pawn, 0);
        FgSetVelocity(pawn, fg::V3(0, 0, 0));
        const float o[3] = { p.x, p.y, p.z };
        if (g_offActorLocation >= 0) FgWrite(pawn + g_offActorLocation, o, sizeof(o));
        return;
    }

    P13PoseSnapshot pose{};
    const bool poseOk = ReadP13PoseSnapshot(&pose) && pose.sampledHeadValid && pose.sampledPawnValid;
    fg::HandIn in[2];
    const P13HandPoseSnapshot* hp[2] = { &pose.left, &pose.right };
    for (int i = 0; i < 2; ++i) {
        in[i].grip = g_gripValue[i];
        in[i].tracked = poseOk && hp[i]->active && hp[i]->worldValid && FiniteVec(hp[i]->worldPosition);
        if (in[i].tracked) {
            in[i].handWorld = fg::V3(hp[i]->worldPosition.x, hp[i]->worldPosition.y, hp[i]->worldPosition.z);
            in[i].handRel = in[i].handWorld - fg::V3(pose.sampledPawnLocation.x, pose.sampledPawnLocation.y,
                                                 pose.sampledPawnLocation.z);
        }
    }
    const fg::V3 head = poseOk ? fg::V3(pose.sampledHead.position.x, pose.sampledHead.position.y, pose.sampledHead.position.z)
                           : fg::V3();

    float loc[3];
    if (g_offActorLocation < 0 || !SafeRead(pawn + g_offActorLocation, loc, sizeof(loc))) return;
    const fg::V3 cur(loc[0], loc[1], loc[2]);
    if (!g_fgOwning) FgReadCollision(pawn);
    const float feetNow = cur.z - (g_fgOwning ? g_fgGrabHalf : g_fgHalfHeight);

    for (int i = 0; i < 2; ++i) {
        fg::Probe pr;
        auto probe = [&](const fg::HandIn& hi) {
            fg::Probe r = fg::probeAny(FgClear, hi.handWorld, head, moveState, g_fgVolume, g_fgVolumeCount, c);
            if (r.ok && r.kind == fg::Kind::Edge && fg::edgeAtFeet(moveState, r.edge.z, feetNow, c)) {
                r.ok = false;
                r.why = "the edge is at your feet (on the ground: that is the floor you are on)";
            }
            // A valve wheel is turned, not climbed: its rim traces as an edge (2026-12-06 run: the
            // top of the wheel was grabbed and climbed, ending the valve turn half-way).
            if (r.ok) {
                const float a[3] = { r.anchor.x, r.anchor.y, r.anchor.z };
                const float h3[3] = { hi.handWorld.x, hi.handWorld.y, hi.handWorld.z };
                if (PhysPointOnValveWheel(a, 25.0f) || PhysPointOnValveWheel(h3, 15.0f)) {
                    r.ok = false;
                    r.why = "that is a valve wheel (turn it, do not climb it)";
                }
            }
            return r;
        };
        const fg::Event ev = fg::stepHand(g_fgHand[i], in[i], moveState, dt, c, probe, &pr);
        const char* side = i ? "RIGHT" : "LEFT";
        if (ev == fg::Event::Grabbed) {
            HapticSend(i, 0.6f * g_hapticStrength, 0.04f);
            Log("*** [freegrip] %s grabbed %s (%s) at (%.0f %.0f %.0f) in move %d, %d traces%s",
                side, FgKindName(pr.kind), pr.why, pr.anchor.x, pr.anchor.y, pr.anchor.z, moveState, pr.traces,
                pr.hasTop ? " - can climb over" : "");
            {
                // Anything caught near a valve: where, relative to the wheel (to judge the zone).
                const float a[3] = { pr.anchor.x, pr.anchor.y, pr.anchor.z };
                PhysValveRel vr;
                if (PhysValveRelOf(a, &vr))
                    Log("[freegrip] %s grab is near a valve wheel: %.0f UU out from its face, %.0f right, %.0f up"
                        " (radial %.0f, rim %.0f, half thick %.0f) - outside the no-grab zone", side, vr.axial,
                        vr.right, vr.up, vr.radial, vr.rimR, vr.halfThick);
            }
            if (pr.kind == fg::Kind::Pipe)
                Log("[freegrip] %s hand drawn on the pipe surface, %.1f UU from the controller", side,
                    fg::len(pr.shown - pr.anchor));
            // If a pipe was caught while in Climb/IntoClimb before the volume scan covered it,
            // register a vertical pipe volume at the grab spot so the other hand can always grab it.
            if ((moveState == fg::MClimb || moveState == fg::MIntoClimb) && g_fgVolumeCount < kFgMaxVolumes) {
                bool covered = false;
                for (int v = 0; v < g_fgVolumeCount; ++v) {
                    const float dx = pr.anchor.x - g_fgVolume[v].origin.x;
                    const float dy = pr.anchor.y - g_fgVolume[v].origin.y;
                    if (dx * dx + dy * dy < 60.0f * 60.0f) { covered = true; break; }
                }
                if (!covered) {
                    g_fgVolume[g_fgVolumeCount].origin = pr.anchor;
                    g_fgVolume[g_fgVolumeCount].extent = fg::V3(45.0f, 45.0f, 600.0f);
                    ++g_fgVolumeCount;
                    Log("[freegrip] registered live pipe volume at (%.0f %.0f %.0f) for two-hand climbing",
                        pr.anchor.x, pr.anchor.y, pr.anchor.z);
                }
            }
        } else if (ev == fg::Event::Released) {
            Log("[freegrip] %s opened", side);
        } else if (ev == fg::Event::Missed) {
            static long said = 0;
            if (++said <= 40 || (said % 50) == 0)
            {
                // Where the hand was, and the nearest pipe volume, so a miss can be judged from the log.
                float best = 1e9f;
                for (int v = 0; v < g_fgVolumeCount; ++v) {
                    const fg::V3 o = g_fgVolume[v].origin, e = g_fgVolume[v].extent, h = in[i].handWorld;
                    const float dx = (std::max)(0.0f, std::fabs(h.x - o.x) - e.x);
                    const float dy = (std::max)(0.0f, std::fabs(h.y - o.y) - e.y);
                    const float dz = (std::max)(0.0f, std::fabs(h.z - o.z) - e.z);
                    best = (std::min)(best, sqrtf(dx * dx + dy * dy + dz * dz));
                }
                Log("[freegrip] %s closed in move %d but caught nothing: %s (%d traces) - hand (%.0f %.0f %.0f),"
                    " %s%.0f UU outside the nearest pipe volume", side, moveState, pr.why, pr.traces,
                    in[i].handWorld.x, in[i].handWorld.y, in[i].handWorld.z,
                    g_fgVolumeCount ? "" : "no pipes here, ", g_fgVolumeCount ? best : 0.0f);
            }
        }
    }

    const bool holding = g_fgHand[0].holding || g_fgHand[1].holding;

    if (holding && !g_fgOwning) {
        g_fgGrabHalf = g_fgHalfHeight;           // read this tick, before SetMove changes it
        int r = 1;
        if (moveState != fg::MFalling) r = FgSetMove(pawn, (unsigned char)fg::MFalling);
        g_fgOwning = true;
        g_freeGripActive = true;
        g_fgVel.reset();
        g_fgJump.reset();
        g_fgGrabPawnZ = cur.z;
        g_fgMantleSaid = false;
        g_fgReassert = 0;
        Log("*** [freegrip] taking the body from move %d (SetMove Falling %d), collision r %.0f h %.0f"
            " (standing %.0f, crouched %.0f)", moveState, r, g_fgRadius, g_fgGrabHalf, g_fgStandHalf,
            g_fgCrouchHalf);
    }
    if (!g_fgOwning) return;

    if (!holding) {
        if (pressed) g_fgJump.ask(tsec, c.jumpArmSec);
        if (gesture) g_fgJump.ask(tsec, c.jumpGestureArmSec);
        const fg::V3 fwd = poseOk ? fg::V3(pose.sampledHead.forward.x, pose.sampledHead.forward.y, 0.0f) : fg::V3(1, 0, 0);
        bool boosted = false;
        const fg::V3 v = g_fgJump.release(tsec, g_fgVel.velocity(c.flingWindowSec), fwd, c, &boosted);
        FgStandDown(pawn, boosted ? "both hands open, jump boost" : "both hands open", true, v);
        return;
    }

    // Keep the game from taking the body back (an automatic ladder/ledge catch, a landing).
    // Kick it back IMMEDIATELY on frame 1 (no 5-frame wait) so TdMove_IntoClimb / TdMove_IntoGrab
    // never gets to run root-motion snap or teleport the pawn while FreeGrip is climbing.
    if (moveState != fg::MFalling) {
        ++g_fgReassert;
        const int r = FgSetMove(pawn, (unsigned char)fg::MFalling);
        if (g_fgReassert <= 25 || g_fgReassert % 100 == 1)
            Log("[freegrip] the game moved to %d while held - back to Falling (%d)", moveState, r);
    }
    if (pressed) g_fgJump.ask(tsec, c.jumpArmSec);
    if (gesture) g_fgJump.ask(tsec, c.jumpGestureArmSec);
    FgSetPhysics(pawn, 0);                       // PHYS_None: no gravity, no walking, no landing
    FgSetVelocity(pawn, fg::V3(0, 0, 0));

    fg::V3 target;
    if (!fg::bodyTarget(g_fgHand, in, &target)) return;
    const fg::V3 next = fg::sweepMove([](fg::V3 a, fg::V3 b, fg::V3 e) { return FgClearBox(a, b, e); }, cur, target - cur, FgExtent(), c);
    const float out[3] = { next.x, next.y, next.z };
    FgWrite(pawn + g_offActorLocation, out, sizeof(out));
    g_fgVel.push(next, tsec);

    // Over the top once the chest clears a held top that is above the feet - and only onto
    // somewhere a person could stand (or, in a vent, crouch).
    const float eyeZ = head.z + (next.z - cur.z);
    const float feetZ = next.z - g_fgGrabHalf;
    const fg::Mantle m = fg::mantleCheck(g_fgHand, eyeZ, next.z, next.z - g_fgGrabPawnZ, feetZ, g_fgRadius,
                                         g_fgStandHalf, c);
    if (m.ok) {
        const fg::HandHold& held = g_fgHand[m.hand];
        const fg::StandSpot spot = fg::findStandSpot(FgClear, [](fg::V3 a, fg::V3 b, fg::V3 e) { return FgClearBox(a, b, e); },
                                                     held.edge, held.outward, g_fgRadius, g_fgStandHalf,
                                                     g_fgCrouchHalf, c);
        if (spot.ok) {
            for (auto& h : g_fgHand) { h.holding = false; h.kind = fg::Kind::None; h.needReopen = h.closed; }
            HapticSend(m.hand, 0.5f * g_hapticStrength, 0.06f);
            // Glide there, up then in, if both legs are clear; else place at once as before.
            const fg::V3 corner = fg::mantleEaseCorner(next, spot.at);
            const float endHalf = spot.crouch ? g_fgCrouchHalf : g_fgStandHalf;
            const bool glide = FgClearBox(next, corner, FgExtent()) &&
                               FgClearBox(corner, spot.at, fg::V3(g_fgRadius * 0.6f, g_fgRadius * 0.6f, endHalf * 0.85f));
            g_fgEase.active = true;
            g_fgEase.crouch = spot.crouch;
            g_fgEase.from = next;
            g_fgEase.to = spot.at;
            g_fgEase.t = 0.0f;
            g_fgEase.dur = fg::mantleEaseSeconds(next, spot.at, c);
            Log("*** [freegrip] over the top: %s at (%.0f %.0f %.0f), floor %.0f UU deep, rose %.0f UU since the grab;"
                " %s %.0f UU up, %.0f UU in", spot.why, spot.at.x, spot.at.y, spot.at.z, spot.depth,
                next.z - g_fgGrabPawnZ, glide ? "gliding" : "placed at once (glide path blocked)",
                spot.at.z - next.z, fg::len(fg::V3(spot.at.x - next.x, spot.at.y - next.y, 0.0f)));
            if (glide) Log("[freegrip] glide %.2f s", g_fgEase.dur);
            else FgEaseFinish(pawn, "climbed over");
        } else if (!g_fgMantleSaid) {
            g_fgMantleSaid = true;
            Log("[freegrip] chest is over the top but not climbing on: %s (floor %.0f UU deep, need %.0f)"
                " - still holding", spot.why, spot.depth, c.standDepthUU);
        }
    }
}
