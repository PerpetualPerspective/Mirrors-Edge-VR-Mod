// Lightweight live combat 3D trace recorder (2026-12-01).
// Writes combat_trace.jsonl beside mevr.log (capped at 600 active frames per session) so
// tools/sim/combat_trace.py can render top-down + side views of Faith's actual rendered Mesh1p
// fist, collision strikePos, velocity vector, and the enemy's Mesh3p skeleton.
#include <cstdio>

static FILE* g_combatTraceFile = nullptr;
static bool  g_combatTraceInit = false;
static int   g_combatTraceCount = 0;
constexpr int kCombatTraceMaxFrames = 600;

struct CombatTraceHand {
    bool      valid = false;
    float     grip = 0.0f;
    MEVR_Vec3 wrist{};
    MEVR_Vec3 strike{};
    bool      meshOk = false;
    MEVR_Vec3 meshHand{};
    MEVR_Vec3 meshKnuckle{};
    MEVR_Vec3 velMs{};
    float     roomSpeed = 0.0f;
    float     closing = 0.0f;
    float     nearestCm = 999.0f;
    int       hitBone = -1;
    const char* event = "none";
};

static bool CombatTraceReadMesh1pHand(int hand, MEVR_Vec3* outHand, MEVR_Vec3* outKnuckle)
{
    if (!g_probeMesh1p || g_offMeshSpaceBases < 0 || g_offPrimitiveLocalToWorld < 0) return false;
    UE3Array32 bases{};
    float l2w[16]{};
    if (!ReadUE3Array(g_probeMesh1p, g_offMeshSpaceBases, 512, &bases) || bases.count <= 52 ||
        !SafeRead(g_probeMesh1p + g_offPrimitiveLocalToWorld, l2w, sizeof(l2w)))
        return false;
    const int handIdx    = hand ? 48 : 19;   // LeftHand 19 / RightHand 48
    const int knuckleIdx = hand ? 51 : 22;   // LeftHandMiddle1 22 / RightHandMiddle1 51
    auto readBone = [&](int idx, MEVR_Vec3* out) -> bool {
        float m[16]{};
        if (!SafeRead(bases.data + (uint32_t)idx * 64, m, sizeof(m))) return false;
        const float x = m[12], y = m[13], z = m[14];
        out->x = x * l2w[0] + y * l2w[4] + z * l2w[8]  + l2w[12];
        out->y = x * l2w[1] + y * l2w[5] + z * l2w[9]  + l2w[13];
        out->z = x * l2w[2] + y * l2w[6] + z * l2w[10] + l2w[14];
        return FiniteVec(*out);
    };
    return readBone(handIdx, outHand) && readBone(knuckleIdx, outKnuckle);
}

static void CombatTraceOpen()
{
    if (g_combatTraceInit) return;
    g_combatTraceInit = true;
    if (!g_logPath[0]) return;
    wchar_t path[MAX_PATH]{};
    wcsncpy_s(path, g_logPath, _TRUNCATE);
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return;
    wcsncpy_s(slash + 1, (size_t)(MAX_PATH - (slash + 1 - path)), L"combat_trace.jsonl", _TRUNCATE);
    _wfopen_s(&g_combatTraceFile, path, L"wb");
    if (g_combatTraceFile)
        Log("[trace] combat_trace.jsonl ready (cap %d active frames)", kCombatTraceMaxFrames);
}

static void CombatTraceWritePunch(double nowMs, uintptr_t pawn, const MEVR_Vec3& headPos,
                                  const CombatTraceHand hands[2], const BhEnemy* enemy)
{
    if (g_combatTraceCount >= kCombatTraceMaxFrames) return;
    CombatTraceOpen();
    if (!g_combatTraceFile) return;

    MEVR_Vec3 pawnLoc{};
    SafeRead(pawn + g_offActorLocation, &pawnLoc, sizeof(pawnLoc));
    MEVR_Vec3 enemyLoc{};
    if (enemy) SafeRead(enemy->pawn + g_offActorLocation, &enemyLoc, sizeof(enemyLoc));

    std::fprintf(g_combatTraceFile,
        "{\"t\":%.1f,\"frame\":%ld,\"scale\":%.2f,\"yaw\":%.4f,\"head\":[%.1f,%.1f,%.1f],\"pawn\":[%.1f,%.1f,%.1f],\"hands\":[",
        nowMs, g_frames, (double)g_worldScale, (double)g_directWorldYaw,
        (double)headPos.x, (double)headPos.y, (double)headPos.z,
        (double)pawnLoc.x, (double)pawnLoc.y, (double)pawnLoc.z);
    for (int h = 0; h < 2; ++h) {
        const auto& a = hands[h];
        std::fprintf(g_combatTraceFile,
            "%s{\"v\":%d,\"grip\":%.2f,\"wrist\":[%.1f,%.1f,%.1f],\"strike\":[%.1f,%.1f,%.1f],"
            "\"meshOk\":%d,\"meshHand\":[%.1f,%.1f,%.1f],\"meshKnuckle\":[%.1f,%.1f,%.1f],"
            "\"vel\":[%.2f,%.2f,%.2f],\"spd\":%.2f,\"cls\":%.2f,\"nearCm\":%.1f,\"bone\":%d,\"ev\":\"%s\"}",
            h ? "," : "", a.valid ? 1 : 0, (double)a.grip,
            (double)a.wrist.x, (double)a.wrist.y, (double)a.wrist.z,
            (double)a.strike.x, (double)a.strike.y, (double)a.strike.z,
            a.meshOk ? 1 : 0,
            (double)a.meshHand.x, (double)a.meshHand.y, (double)a.meshHand.z,
            (double)a.meshKnuckle.x, (double)a.meshKnuckle.y, (double)a.meshKnuckle.z,
            (double)a.velMs.x, (double)a.velMs.y, (double)a.velMs.z,
            (double)a.roomSpeed, (double)a.closing, (double)a.nearestCm, a.hitBone, a.event);
    }
    if (enemy) {
        std::fprintf(g_combatTraceFile,
            "],\"enemy\":{\"name\":\"%s\",\"hp\":%d,\"loc\":[%.1f,%.1f,%.1f],\"bones\":[",
            enemy->info ? enemy->info->name : "?", enemy->health,
            (double)enemyLoc.x, (double)enemyLoc.y, (double)enemyLoc.z);
        for (int i = 0; i < enemy->boneCount; ++i) {
            std::fprintf(g_combatTraceFile, "%s[%.1f,%.1f,%.1f]", i ? "," : "",
                (double)enemy->bones[i].x, (double)enemy->bones[i].y, (double)enemy->bones[i].z);
        }
        std::fprintf(g_combatTraceFile, "]}}\n");
    } else {
        std::fprintf(g_combatTraceFile, "],\"enemy\":null}\n");
    }
    std::fflush(g_combatTraceFile);
    ++g_combatTraceCount;
}
