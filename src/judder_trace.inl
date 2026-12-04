// JudderTrace: does the rendered world move against the head, frame to frame, when it should not?
//
// At a locked 72 fps with no missed frames the player still sees "the whole world jerking, like a
// stabilisation thing", whenever the camera moves - head turns and running alike. Frame rate is
// ruled out; this measures the view itself. Every 1800 frames it records 144 consecutive stereo
// frames (2 s) at Present, for the frame just drawn:
//   - the head pose time the frame was drawn for, and the step between frames (should be exactly
//     one display period - an uneven step means the frame's head and its display time disagree);
//   - the head's yaw/pitch at that time (OpenXR), and the final eye matrix's yaw/pitch;
//   - their difference ("world relative to head"). That should only change on snap turns. Any
//     frame-to-frame wobble in it is the world rotating around the player - judder on head turns;
//   - the game camera's position and the final eye position, and the step speed per frame.
//     At a steady run the speed should be steady; an uneven speed is judder while moving.
// It then logs a summary and the first 36 frames raw.

struct JudderFrame {
    double tPoseMs, wallMs;
    float headYaw, headPitch, viewYaw, viewPitch;
    float game[3], eye[3], dof[3];
    bool direct;
};
static JudderFrame g_jt[144];
static int  g_jtCount = 0;
static long g_jtNext = 900;                  // first trace ~12 s in

static float JtWrapDeg(float d) { while (d > 180.0f) d -= 360.0f; while (d < -180.0f) d += 360.0f; return d; }

static void JudderLog()
{
    const int n = g_jtCount;
    const float rad = 57.29578f;
    // UE3 yaw and the head's OpenXR yaw turn in opposite senses (measured: view -0.31 deg for
    // head +0.29), so the world-vs-head relation is view yaw PLUS head yaw.
    const float ys = -1.0f;
    double dpSum = 0, dpMin = 1e9, dpMax = 0; int dpOff = 0;
    double ryRms = 0, ryMax = 0, rpRms = 0, rpMax = 0, turnSum = 0; int rn = 0, snaps = 0;
    double sG = 0, sG2 = 0, sE = 0, sE2 = 0; int sn = 0, directN = 0;
    for (int i = 0; i < n; ++i) if (g_jt[i].direct) ++directN;
    const double period = g_perfPeriodMs > 0 ? g_perfPeriodMs : 13.889;
    for (int i = 1; i < n; ++i) {
        const JudderFrame &a = g_jt[i-1], &b = g_jt[i];
        const double dp = b.tPoseMs - a.tPoseMs;
        dpSum += dp; if (dp < dpMin) dpMin = dp; if (dp > dpMax) dpMax = dp;
        if (fabs(dp - period) > 2.0) ++dpOff;
        const float ry = JtWrapDeg((b.viewYaw - ys * b.headYaw) - (a.viewYaw - ys * a.headYaw)) * rad;
        const float rp = ((b.viewPitch - b.headPitch) - (a.viewPitch - a.headPitch)) * rad;
        if (fabsf(ry) > 10.0f) { ++snaps; continue; }
        ryRms += ry * ry; if (fabsf(ry) > ryMax) ryMax = fabsf(ry);
        rpRms += rp * rp; if (fabsf(rp) > rpMax) rpMax = fabsf(rp);
        turnSum += fabsf(JtWrapDeg(b.headYaw - a.headYaw) * rad);
        ++rn;
        if (dp > 1.0) {
            auto dist = [](const float* p, const float* q) {
                const float x = p[0]-q[0], y = p[1]-q[1], z = p[2]-q[2]; return sqrtf(x*x + y*y + z*z); };
            const double vg = dist(b.game, a.game) / (dp / 1000.0), ve = dist(b.eye, a.eye) / (dp / 1000.0);
            sG += vg; sG2 += vg * vg; sE += ve; sE2 += ve * ve; ++sn;
        }
    }
    auto cv = [](double s, double s2, int k) {
        if (k < 2 || s <= 0) return 0.0; const double m = s / k; const double v = s2 / k - m * m;
        return v > 0 ? sqrt(v) / m * 100.0 : 0.0; };
    Log("[judder] %d frames: pose time step mean %.2f ms (min %.2f max %.2f, %d off by >2 ms) |"
        " head turned %.2f deg/frame on average",
        n, n > 1 ? dpSum / (n - 1) : 0.0, dpMin, dpMax, dpOff, rn ? turnSum / rn : 0.0);
    Log("[judder]   world-vs-head wobble per frame: yaw rms %.3f max %.3f deg, pitch rms %.3f max %.3f deg"
        " (%d snap turns skipped, direct %d/%d)  - should be ~0; anything visible here rotates the world",
        rn ? sqrt(ryRms / rn) : 0.0, ryMax, rn ? sqrt(rpRms / rn) : 0.0, rpMax, snaps, directN, n);
    Log("[judder]   speed: game camera %.0f UU/s (unevenness %.0f%%), final eye %.0f UU/s (unevenness %.0f%%)"
        "  - steady running should be under ~10%%",
        sn ? sG / sn : 0.0, cv(sG, sG2, sn), sn ? sE / sn : 0.0, cv(sE, sE2, sn));
    // Every frame that rotated the world by more than 0.4 deg, wherever it is in the window.
    for (int i = 37, shown = 0; i < n && shown < 24; ++i) {
        const JudderFrame &a = g_jt[i-1], &b = g_jt[i];
        const float ry = JtWrapDeg((b.viewYaw - ys * b.headYaw) - (a.viewYaw - ys * a.headYaw)) * rad;
        if (fabsf(ry) <= 0.4f || fabsf(ry) > 10.0f) continue;
        ++shown;
        Log("[judder]   WOBBLE frame %03d dt %.2f pose %.2f | head y %.2f p %.2f | view y %.2f p %.2f | rel y %.3f | dir %d",
            i, b.wallMs - a.wallMs, b.tPoseMs - a.tPoseMs, b.headYaw * rad, b.headPitch * rad, b.viewYaw * rad,
            b.viewPitch * rad, ry, b.direct ? 1 : 0);
    }
    for (int i = 1; i < n && i <= 36; ++i) {
        const JudderFrame &a = g_jt[i-1], &b = g_jt[i];
        Log("[judder]   %02d dt %.2f pose %.2f | head y %.2f p %.2f | view y %.2f p %.2f | rel y %.3f |"
            " game step %.2f eye step %.2f | dof %.1f %.1f %.1f | dir %d",
            i, b.wallMs - a.wallMs, b.tPoseMs - a.tPoseMs, b.headYaw * rad, b.headPitch * rad,
            b.viewYaw * rad, b.viewPitch * rad,
            JtWrapDeg((b.viewYaw - ys * b.headYaw) - (a.viewYaw - ys * a.headYaw)) * rad,
            sqrtf((b.game[0]-a.game[0])*(b.game[0]-a.game[0]) + (b.game[1]-a.game[1])*(b.game[1]-a.game[1]) +
                  (b.game[2]-a.game[2])*(b.game[2]-a.game[2])),
            sqrtf((b.eye[0]-a.eye[0])*(b.eye[0]-a.eye[0]) + (b.eye[1]-a.eye[1])*(b.eye[1]-a.eye[1]) +
                  (b.eye[2]-a.eye[2])*(b.eye[2]-a.eye[2])),
            b.dof[0], b.dof[1], b.dof[2], b.direct ? 1 : 0);
    }
}

// From Present, before the eye matrices are invalidated, so they are this frame's.
static void JudderSample()
{
    if (g_frames < g_jtNext) return;
    const bool stereo = g_submittedLayerKind == 1 && g_sceneMatValid;
    const XrTime t = (XrTime)InterlockedCompareExchange64(&g_renderPoseTime, 0, 0);
    if (!stereo || t <= 0) { g_jtCount = 0; return; }       // a break restarts the window
    JudderFrame f{};
    f.tPoseMs = (double)t / 1.0e6;
    f.wallMs = NowMs();
    if (!GetHeadYawRaw(t, &f.headYaw) || !GetHeadPitchRaw(t, &f.headPitch)) { g_jtCount = 0; return; }
    float m[16];
    BuildEyeMatrix(m, 0);
    auto col = [&](int c, int i) { return m[i * 4 + c]; };   // the row storage BuildEyeMatrix uses
    const float fx = col(3,0), fy = col(3,1), fz = col(3,2);
    const float fl = sqrtf(fx*fx + fy*fy + fz*fz);
    if (fl < 1e-6f) { g_jtCount = 0; return; }
    f.viewYaw = atan2f(fy, fx);
    f.viewPitch = asinf((std::max)(-1.0f, (std::min)(1.0f, fz / fl)));
    if (!CameraFromVP(g_sceneMat, g_vmRow, f.game) || !CameraFromVP(m, g_vmRow, f.eye)) { g_jtCount = 0; return; }
    f.dof[0] = g_dofOffset[0]; f.dof[1] = g_dofOffset[1]; f.dof[2] = g_dofOffset[2];
    f.direct = g_eyeMatDirect[0];
    g_jt[g_jtCount++] = f;
    if (g_jtCount == 144) {
        JudderLog();
        g_jtCount = 0;
        g_jtNext = g_frames + 1800;
    }
}
