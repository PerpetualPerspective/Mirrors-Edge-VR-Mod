// DrawCost: how much of the frame's submit time the mod's own draw hooks cost, and what the
// disabled occlusion culling costs.
//
// The stereo frame is CPU draw-submit bound, and the log could only say "submit took 13 ms". It
// could not say how much of that was the driver doing the game's (and the second eye's) draws and
// how much was the mod's per-draw work around them - shader lookups, hashing, matrix builds,
// state saves. This splits it:
//   hook  = wall time inside the four draw hooks, outermost call only
//   driver = wall time inside the real D3D9 draw calls the hooks make (both eyes)
//   mod   = hook - driver: everything the mod does per draw, including its extra state calls
//
// OcclusionTest (INI, default off) alternates the two stereo culling modes every 10 s - per-eye
// occlusion queries (StereoOcclusion) and the old "everything visible" override - and logs each
// phase's fps and draw count, so a run compares them in the same scene. The first run of it,
// before per-eye queries existed, compared live mono culling (flickering) with the override:
// 73-84 fps against 49-58.
//
// Gated on PerfTiming, and skipped inside our own Present (those draws are the mod's).

static LONGLONG g_dcHookTicks = 0, g_dcDriverTicks = 0;
static long     g_dcDriverCalls = 0;
static int      g_dcDepth = 0;
static double   g_dcTickMs = 0.0;

static PFN_DrawPrim      g_dcRealDrawPrim = nullptr;
static PFN_DrawIndexed   g_dcRealDrawIndexed = nullptr;
static PFN_DrawPrimUP    g_dcRealDrawPrimUP = nullptr;
static PFN_DrawIndexedUP g_dcRealDrawIndexedUP = nullptr;

static inline bool DcOn() { return g_perfTiming && !g_perfInPresent; }
static inline LONGLONG DcNow() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

struct DrawHookTimer {
    LONGLONG t0 = 0; bool counted = false;
    DrawHookTimer() { if (!DcOn()) return; counted = true; if (g_dcDepth++ == 0) t0 = DcNow(); }
    ~DrawHookTimer() {
        if (!counted) return;
        if (--g_dcDepth == 0 && t0) g_dcHookTicks += DcNow() - t0;
    }
};

#define MEVR_DC_TIMED(real, ...)                                                   \
    if (!DcOn()) return real(__VA_ARGS__);                                         \
    const LONGLONG t0 = DcNow(); const HRESULT hr = real(__VA_ARGS__);             \
    g_dcDriverTicks += DcNow() - t0; ++g_dcDriverCalls; return hr;

static HRESULT STDMETHODCALLTYPE Dc_DrawPrim(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT s, UINT c)
{ MEVR_DC_TIMED(g_dcRealDrawPrim, d, t, s, c) }
static HRESULT STDMETHODCALLTYPE Dc_DrawIndexed(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT bv,
                                                UINT mi, UINT nv, UINT si, UINT pc)
{ MEVR_DC_TIMED(g_dcRealDrawIndexed, d, t, bv, mi, nv, si, pc) }
static HRESULT STDMETHODCALLTYPE Dc_DrawPrimUP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT pc,
                                               const void* v, UINT st)
{ MEVR_DC_TIMED(g_dcRealDrawPrimUP, d, t, pc, v, st) }
static HRESULT STDMETHODCALLTYPE Dc_DrawIndexedUP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT mv,
                                                  UINT nv, UINT pc, const void* i, D3DFORMAT f,
                                                  const void* v, UINT st)
{ MEVR_DC_TIMED(g_dcRealDrawIndexedUP, d, t, mv, nv, pc, i, f, v, st) }
#undef MEVR_DC_TIMED

// After the device's draw slots are patched: route every "original" call through the timers.
// Idempotent, so a second device creation does not wrap a wrapper.
static void DcWrapDrawOriginals()
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    g_dcTickMs = f.QuadPart > 0 ? 1000.0 / (double)f.QuadPart : 0.0;
    if (g_origDrawPrim && g_origDrawPrim != &Dc_DrawPrim)
        { g_dcRealDrawPrim = g_origDrawPrim; g_origDrawPrim = &Dc_DrawPrim; }
    if (g_origDrawIndexed && g_origDrawIndexed != &Dc_DrawIndexed)
        { g_dcRealDrawIndexed = g_origDrawIndexed; g_origDrawIndexed = &Dc_DrawIndexed; }
    if (g_origDrawPrimUP && g_origDrawPrimUP != &Dc_DrawPrimUP)
        { g_dcRealDrawPrimUP = g_origDrawPrimUP; g_origDrawPrimUP = &Dc_DrawPrimUP; }
    if (g_origDrawIndexedUP && g_origDrawIndexedUP != &Dc_DrawIndexedUP)
        { g_dcRealDrawIndexedUP = g_origDrawIndexedUP; g_origDrawIndexedUP = &Dc_DrawIndexedUP; }
}

// ---- per-window sums (stereo frames only) ----
struct DcSums {
    long frames = 0;
    double wall = 0, submit = 0, hook = 0, driver = 0, draws = 0, calls = 0;
    void add(double w, double s, double h, double dr, double n, double c)
    { ++frames; wall += w; submit += s; hook += h; driver += dr; draws += n; calls += c; }
};
static DcSums g_dcWin;

// ---- OcclusionTest phases ----
static const double kOccPhaseMs  = 10000.0;
static const double kOccSettleMs = 1000.0;    // the queries answer a frame or more late
static double g_occPhaseStart = 0.0;
static DcSums g_occPhase;
static int    g_occPhaseCount = 0;

static void DcLogSums(const char* label, const DcSums& s)
{
    if (s.frames <= 0) { Log("%s: no stereo frames", label); return; }
    const double n = (double)s.frames;
    const double w = s.wall / n;
    Log("%s: %ld frames, %.1f fps (%.2f ms) | %.0f draws issued, %.0f real draw calls/frame |"
        " submit %.2f ms = mod hooks %.2f ms + driver %.2f ms + other %.2f ms",
        label, s.frames, w > 0 ? 1000.0 / w : 0.0, w, s.draws / n, s.calls / n,
        s.submit / n, (s.hook - s.driver) / n, s.driver / n,
        (std::max)(0.0, (s.submit - s.hook) / n));
}

// From PerfAfterPresent, once per counted frame.
static void DcFrameEnd(double wallMs, double submitMs, long draws, bool stereo)
{
    const double hook = (double)g_dcHookTicks * g_dcTickMs;
    const double driver = (double)g_dcDriverTicks * g_dcTickMs;
    if (stereo) g_dcWin.add(wallMs, submitMs, hook, driver, (double)draws, (double)g_dcDriverCalls);

    if (!g_occTest) return;
    const double now = NowMs();
    if (g_occPhaseStart == 0.0) {
        g_occPhaseStart = now; g_occTestLive = false; g_occPhase = DcSums();
        Log("[occ-test] OcclusionTest on: per-eye culling and the all-visible override alternate every"
            " %.0f s while stereo runs (the first %.0f s of each phase is not counted)",
            kOccPhaseMs / 1000.0, kOccSettleMs / 1000.0);
        return;
    }
    if (stereo && now - g_occPhaseStart >= kOccSettleMs)
        g_occPhase.add(wallMs, submitMs, hook, driver, (double)draws, (double)g_dcDriverCalls);
    if (now - g_occPhaseStart >= kOccPhaseMs) {
        char label[96];
        snprintf(label, sizeof(label), "[occ-test] phase %d, culling %s",
                 ++g_occPhaseCount, g_occTestLive ? "PER-EYE (game culls in stereo)" : "OVERRIDE (all visible)");
        if (g_occPhase.frames > 0) DcLogSums(label, g_occPhase);
        g_occTestLive = !g_occTestLive;
        g_occPhaseStart = now;
        g_occPhase = DcSums();
    }
}

static void DcFrameReset() { g_dcHookTicks = g_dcDriverTicks = 0; g_dcDriverCalls = 0; }

// From the 600-frame [perf] window.
static void DcWindowLog()
{
    if (g_dcWin.frames > 0) DcLogSums("[perf]   draw cost (stereo frames)", g_dcWin);
    g_dcWin = DcSums();
    Log("[occ] last 600 frames: query boxes drawn per eye %ld, could not be split %ld (their"
        " queries answer visible), skipped under the override %ld | answers kept %ld, forced"
        " visible %ld", g_occBoxesStereo, g_occBoxesTainted, g_occBoxesSkipped, g_occAnswersKept,
        g_occAnswersForced);
    g_occBoxesStereo = g_occBoxesTainted = g_occBoxesSkipped = 0;
    g_occAnswersKept = g_occAnswersForced = 0;
}
