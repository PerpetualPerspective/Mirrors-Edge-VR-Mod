// ================================================================ PerfTiming: per-frame breakdown
//
// One play session should say what limits the frame rate. Every frame records where the render
// thread's time went and what the two GPUs did; every 600 frames a compact [perf] summary and a
// one-line limiter verdict are logged, plus a one-time "first 300 frames" summary once stereo
// gameplay starts. The statistics and the verdict rules are pure and unit-tested; see
// perf_timing_stats.h for the thresholds.
//
// ---- the frame loop this measures (all on the engine's RENDER thread, inside Present) ----
//
//   Present return(n-1)
//     [game-wait]  render thread idle until the game thread hands over frame n (UE3's render
//                  thread trails the game thread by at most one frame; the FrameCap sleep is here)
//     [submit]     first draw .. Present call; the GPU works alongside
//   Present call(n)
//     [mod]        overlay, ghost hands, combat highlight, scans, FOV/cap writes
//     [grab]       StretchRect into the shared surface, then [grab-sync]: an EVENT query spun to
//                  completion with FLUSH - the CPU waits until the GPU has finished the WHOLE
//                  frame, so the GPU can never run ahead into frame n+1
//     [xrWait]     xrWaitFrame blocks until the runtime wants the next frame
//     [xrBegin] [eyeFill: two half-frame copies] [quad: full-frame copy into the flat-quad
//                swapchain - only on frames that submit the quad] [xrOther] [xrEnd]
//     (CaptureSync = overlap moves the grab-sync wait to just after xrBegin; it is still
//      reported as grab-sync)
//     [present]    the real D3D9 Present
//   Present return(n)
//
// Overhead: ~30 QPC reads, 5 D3D9 and 3 D3D11 query issues per frame, polled without flushing
// a few frames later; no per-frame log lines; nothing waits on a query.

#include "perf_timing_stats.h"

bool g_perfTiming = true;                  // INI PerfTiming = on|off
extern float g_fpsCap;                     // engine FrameCap, 0 = unlimited
extern volatile LONG g_dupDraws;           // running total of duplicated draws

static double g_perfAcc[mevr::kPerfItemCount] = {};   // per-frame accumulators (scoped items)
static double g_perfRetMs = 0.0;           // last Present return
static double g_perfEntryMs = 0.0;         // this frame's Present call
static double g_perfFirstDrawMs = 0.0;     // this frame's first game draw, 0 = none yet
static double g_perfBeforePresentMs = 0.0;
static bool   g_perfInPresent = false;     // draws inside our Present hook are the mod's own
static long   g_perfDraws = 0;
static LONG   g_perfDupMark = 0;
static float  g_perfPeriodMs = 0.0f;       // this frame's predictedDisplayPeriod
static float  g_perfNativeMs = 0.0f;       // smallest period seen: the headset's native rate
static bool   g_perfShouldRender = true;
static bool   g_perfXrFrame = false;       // an XR frame ran during this Present
static long   g_perfFrame = 0;
static bool   g_perfFirstStarted = false, g_perfFirstDone = false;
static long   g_perfGpuNotReady = 0;
static mevr::PerfWindow<600> g_perfWin;
static mevr::PerfWindow<300> g_perfFirst;
static float  g_perfScratch[600];

struct PerfScope {
    int item; double t0;
    explicit PerfScope(int i) : item(i), t0(g_perfTiming ? NowMs() : 0.0) {}
    void close() { if (g_perfTiming && t0 > 0.0) g_perfAcc[item] += NowMs() - t0; t0 = 0.0; }
    ~PerfScope() { close(); }
};

// CaptureSync = overlap: the grab's GPU wait happens inside the XR frame. It is still grab-sync,
// and is taken out of xrOther so it is not counted twice.
static double g_perfSyncInXr = 0.0;
static void PerfDeferredSync(double ms)
{
    g_perfAcc[mevr::kPerfGrabSync] += ms;
    g_perfSyncInXr += ms;
}

static void PerfAddSample(int item, float x)
{
    g_perfWin.add(item, x);
    if (g_perfFirstStarted && !g_perfFirstDone) g_perfFirst.add(item, x);
}

// ---------------------------------------------------------------- D3D9 timestamps
//
// A ring of query sets. Begin at the frame's first draw, "game end" at the Present call,
// "mod end" just before the real Present; read back with GetData(flags 0) - never FLUSH, never
// spin. A set still pending when its slot comes round again costs that frame its GPU sample.
struct Perf9Set {
    IDirect3DQuery9 *disjoint = nullptr, *freq = nullptr, *t0 = nullptr, *t1 = nullptr, *t2 = nullptr;
    int state = 0;   // 0 free, 1 begun, 2 game end issued, 3 all issued
};
static const int kPerf9Ring = 6;
static Perf9Set          g_perf9[kPerf9Ring];
static IDirect3DDevice9* g_perf9Dev = nullptr;
static bool              g_perf9Failed = false;
static int               g_perf9Cur = -1;   // the set this frame uses, -1 none

static void PerfRelease9()
{
    for (auto& s : g_perf9) {
        IDirect3DQuery9* qs[] = { s.disjoint, s.freq, s.t0, s.t1, s.t2 };
        for (IDirect3DQuery9* q : qs) if (q) q->Release();
        s = Perf9Set{};
    }
    g_perf9Dev = nullptr;
    g_perf9Cur = -1;
}

static bool PerfEnsure9(IDirect3DDevice9* dev)
{
    if (g_perf9Failed) return false;
    if (g_perf9Dev == dev) return true;
    PerfRelease9();
    for (auto& s : g_perf9) {
        if (FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &s.disjoint)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &s.freq)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.t0)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.t1)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.t2))) {
            PerfRelease9();
            g_perf9Failed = true;
            Log("[perf] D3D9 timestamp queries unavailable - GPU game time will not be reported");
            return false;
        }
    }
    g_perf9Dev = dev;
    return true;
}

// Collect every finished set. Returns false for a set that is still pending.
static bool PerfCollect9(Perf9Set& s)
{
    if (s.state != 3) return true;
    BOOL disjoint = TRUE; UINT64 freq = 0, a = 0, b = 0, c = 0;
    if (s.disjoint->GetData(&disjoint, sizeof(disjoint), 0) != S_OK) return false;
    if (s.freq->GetData(&freq, sizeof(freq), 0) != S_OK) return false;
    if (s.t0->GetData(&a, sizeof(a), 0) != S_OK) return false;
    if (s.t1->GetData(&b, sizeof(b), 0) != S_OK) return false;
    if (s.t2->GetData(&c, sizeof(c), 0) != S_OK) return false;
    s.state = 0;
    if (disjoint || freq == 0 || b < a || c < b) return true;
    PerfAddSample(mevr::kPerfGpuGame, (float)((double)(b - a) * 1000.0 / (double)freq));
    PerfAddSample(mevr::kPerfGpuMod,  (float)((double)(c - b) * 1000.0 / (double)freq));
    return true;
}

// ---------------------------------------------------------------- D3D11 timestamps
struct Perf11Set { ID3D11Query *disjoint = nullptr, *t0 = nullptr, *t1 = nullptr; int state = 0; };
static const int kPerf11Ring = 6;
static Perf11Set    g_perf11[kPerf11Ring];
static ID3D11Device* g_perf11Dev = nullptr;
static bool         g_perf11Failed = false;
static int          g_perf11Next = 0, g_perf11Cur = -1;

static bool PerfEnsure11()
{
    if (g_perf11Failed || !g_dev11 || !g_ctx11) return false;
    if (g_perf11Dev == g_dev11) return true;
    D3D11_QUERY_DESC dj{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, ts{ D3D11_QUERY_TIMESTAMP, 0 };
    for (auto& s : g_perf11) {
        if (FAILED(g_dev11->CreateQuery(&dj, &s.disjoint)) || FAILED(g_dev11->CreateQuery(&ts, &s.t0)) ||
            FAILED(g_dev11->CreateQuery(&ts, &s.t1))) {
            g_perf11Failed = true;
            Log("[perf] D3D11 timestamp queries unavailable - GPU copy time will not be reported");
            return false;
        }
    }
    g_perf11Dev = g_dev11;
    return true;
}

static bool PerfCollect11(Perf11Set& s)
{
    if (s.state != 2) return true;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    UINT64 a = 0, b = 0;
    const UINT f = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    if (g_ctx11->GetData(s.disjoint, &dj, sizeof(dj), f) != S_OK) return false;
    if (g_ctx11->GetData(s.t0, &a, sizeof(a), f) != S_OK) return false;
    if (g_ctx11->GetData(s.t1, &b, sizeof(b), f) != S_OK) return false;
    s.state = 0;
    if (dj.Disjoint || dj.Frequency == 0 || b < a) return true;
    PerfAddSample(mevr::kPerfGpuCopy, (float)((double)(b - a) * 1000.0 / (double)dj.Frequency));
    return true;
}

// After xrBeginFrame: the D3D11 work of this XR frame starts here.
static void PerfD3D11Begin()
{
    g_perf11Cur = -1;
    if (!g_perfTiming || !PerfEnsure11()) return;
    Perf11Set& s = g_perf11[g_perf11Next];
    if (!PerfCollect11(s)) { ++g_perfGpuNotReady; return; }
    g_ctx11->Begin(s.disjoint);
    g_ctx11->End(s.t0);
    s.state = 1;
    g_perf11Cur = g_perf11Next;
    g_perf11Next = (g_perf11Next + 1) % kPerf11Ring;
}

// Before xrEndFrame.
static void PerfD3D11End()
{
    if (g_perf11Cur < 0) return;
    Perf11Set& s = g_perf11[g_perf11Cur];
    g_ctx11->End(s.t1);
    g_ctx11->End(s.disjoint);
    s.state = 2;
    g_perf11Cur = -1;
}

// ---------------------------------------------------------------- hook points

// Top of every draw hook. Counts the game's draws and marks the first one of the frame.
static inline void PerfNoteDraw(IDirect3DDevice9* dev)
{
    if (!g_perfTiming || g_perfInPresent) return;
    ++g_perfDraws;
    if (g_perfFirstDrawMs != 0.0) return;
    g_perfFirstDrawMs = NowMs();
    // Begin this frame's D3D9 GPU span at the first draw, so the time the GPU sat idle while the
    // render thread waited for the game thread is not counted as GPU work.
    g_perf9Cur = -1;
    if (!PerfEnsure9(dev)) return;
    const int slot = (int)(g_perfFrame % kPerf9Ring);
    Perf9Set& s = g_perf9[slot];
    if (s.state == 1 || s.state == 2) s.state = 0;     // an abandoned frame (no Present): reuse
    if (!PerfCollect9(s)) { ++g_perfGpuNotReady; return; }
    s.disjoint->Issue(D3DISSUE_BEGIN);
    s.t0->Issue(D3DISSUE_END);
    s.state = 1;
    g_perf9Cur = slot;
}

// From SubmitTestQuad, once the frame state is known.
static void PerfXrFrameState(XrDuration period, bool shouldRender)
{
    if (!g_perfTiming) return;
    g_perfXrFrame = true;
    g_perfPeriodMs = (float)((double)period / 1.0e6);
    if (g_perfPeriodMs > 1.0f && (g_perfNativeMs <= 0.0f || g_perfPeriodMs < g_perfNativeMs))
        g_perfNativeMs = g_perfPeriodMs;
    g_perfShouldRender = shouldRender;
}

// First thing in Present once the device is known to be operational.
static void PerfPresentEntry(IDirect3DDevice9* dev)
{
    if (!g_perfTiming) return;
    g_perfEntryMs = NowMs();
    g_perfInPresent = true;
    if (g_perf9Cur >= 0 && g_perf9Dev == dev && g_perf9[g_perf9Cur].state == 1) {
        g_perf9[g_perf9Cur].t1->Issue(D3DISSUE_END);
        g_perf9[g_perf9Cur].state = 2;
    }
}

// Just before the real Present.
static void PerfBeforePresent(IDirect3DDevice9* dev)
{
    if (!g_perfTiming) return;
    g_perfBeforePresentMs = NowMs();
    if (g_perf9Cur >= 0 && g_perf9Dev == dev && g_perf9[g_perf9Cur].state == 2) {
        Perf9Set& s = g_perf9[g_perf9Cur];
        s.t2->Issue(D3DISSUE_END);
        s.freq->Issue(D3DISSUE_END);
        s.disjoint->Issue(D3DISSUE_END);
        s.state = 3;
    }
    g_perf9Cur = -1;
}


template <int N>
static void PerfLogWindowT(const char* title, const mevr::PerfWindow<N>& w)
{
    using namespace mevr;
    auto st = [&](int item) { return w.stat(item, g_perfScratch); };
    const PerfStat wall = st(kPerfWall);
    const float native = g_perfNativeMs;
    const float fps = wall.mean > 0.0f ? 1000.0f / wall.mean : 0.0f;
    Log("[perf] %s: %d frames, %.1f fps (wall %.2f ms) | headset %.1f Hz (%.2f ms), runtime throttled"
        " %.0f%% | missed >=1 interval %d (%.1f%%) | shouldRender=0 %d | stereo projection %d/%d"
        " | FrameCap %s",
        title, w.frames, fps, wall.mean, native > 0 ? 1000.0f / native : 0.0f, native,
        w.frames ? 100.0 * w.throttled / w.frames : 0.0, w.missed,
        w.frames ? 100.0 * w.missed / w.frames : 0.0, w.noRender, w.stereo, w.frames,
        g_fpsCap > 0 ? (std::to_string((int)g_fpsCap)).c_str() : "unlimited");

    char line[1024]; size_t len = 0;
    len = (size_t)snprintf(line, sizeof(line), "[perf]   cpu ms mean/p95/max");
    static const int cpu1[] = { kPerfWall, kPerfBusy, kPerfGame, kPerfGameWait, kPerfGameSubmit,
                                kPerfMod, kPerfGrab, kPerfGrabSync };
    for (int it : cpu1) perfAppendStat(line, sizeof(line), &len, perfItemName(it), st(it));
    Log("%s", line);
    len = (size_t)snprintf(line, sizeof(line), "[perf]   xr  ms mean/p95/max");
    static const int cpu2[] = { kPerfXrWait, kPerfXrBegin, kPerfQuad, kPerfEyeWait, kPerfEyeFill,
                                kPerfXrOther, kPerfXrEnd, kPerfPresent, kPerfPeriod };
    for (int it : cpu2) perfAppendStat(line, sizeof(line), &len, perfItemName(it), st(it));
    Log("%s", line);
    len = (size_t)snprintf(line, sizeof(line), "[perf]   gpu ms mean/p95/max");
    static const int gpu[] = { kPerfGpuGame, kPerfGpuMod, kPerfGpuCopy };
    for (int it : gpu) perfAppendStat(line, sizeof(line), &len, perfItemName(it), st(it));
    snprintf(line + len, sizeof(line) - len, " | samples d3d9 %d d3d11 %d, not ready %ld",
             w.n[kPerfGpuGame], w.n[kPerfGpuCopy], g_perfGpuNotReady);
    Log("%s", line);
    const PerfStat d = st(kPerfDraws), dd = st(kPerfDupDraws);
    Log("[perf]   draws/frame mean/p95/max | issued %.0f/%.0f/%.0f | duplicated for stereo"
        " %.0f/%.0f/%.0f (each drawn twice: %.0f GPU draws mean)",
        d.mean, d.p95, d.max, dd.mean, dd.p95, dd.max, d.mean + dd.mean);

    const PerfVerdictInput in = perfVerdictInput(w, native, g_fpsCap, g_perfScratch);
    char verdict[512];
    perfVerdictLine(in, verdict, sizeof(verdict));
    Log("[perf] limiter: %s", verdict);
}


static void DcFrameEnd(double wallMs, double submitMs, long draws, bool stereo);   // draw_cost.inl
static void DcFrameReset();
static void DcWindowLog();

// After the real Present returns: close the frame.
static void PerfAfterPresent(IDirect3DDevice9* dev)
{
    if (!g_perfTiming) return;
    using namespace mevr;
    const double ret = NowMs();
    g_perfInPresent = false;
    ++g_perfFrame;

    // Poll every finished D3D9 set (no flush). Our own slot was just issued; it is read later.
    if (g_perf9Dev == dev)
        for (auto& s : g_perf9) PerfCollect9(s);
    if (g_perf11Dev && g_perf11Dev == g_dev11)
        for (auto& s : g_perf11) PerfCollect11(s);

    if (g_perfRetMs > 0.0) {
        const double wall = ret - g_perfRetMs;
        if (wall > 0.0 && wall < 1000.0) {    // skip loads and stalls; they are not frames
            const double game = g_perfEntryMs - g_perfRetMs;
            const double wait = g_perfFirstDrawMs > 0.0 ? g_perfFirstDrawMs - g_perfRetMs : game;
            const double submit = g_perfFirstDrawMs > 0.0 ? g_perfEntryMs - g_perfFirstDrawMs : 0.0;
            const double inPresent = g_perfBeforePresentMs - g_perfEntryMs;
            const double xrTotal = g_perfAcc[kPerfXrOther];   // whole SubmitTestQuad, until split below
            const double xrNamed = g_perfAcc[kPerfXrWait] + g_perfAcc[kPerfXrBegin] + g_perfAcc[kPerfQuad] +
                                   g_perfAcc[kPerfEyeFill] + g_perfAcc[kPerfXrEnd] + g_perfSyncInXr;
            PerfAddSample(kPerfWall, (float)wall);
            PerfAddSample(kPerfGame, (float)game);
            PerfAddSample(kPerfGameWait, (float)wait);
            PerfAddSample(kPerfGameSubmit, (float)submit);
            PerfAddSample(kPerfBusy, (float)(wall - g_perfAcc[kPerfXrWait]));
            PerfAddSample(kPerfMod, (float)(std::max)(0.0, inPresent - g_perfAcc[kPerfGrab] - xrTotal));
            static const int scoped[] = { kPerfGrab, kPerfGrabSync, kPerfXrWait, kPerfXrBegin, kPerfQuad,
                                          kPerfEyeWait, kPerfEyeFill, kPerfXrEnd, kPerfPresent };
            for (int it : scoped) PerfAddSample(it, (float)g_perfAcc[it]);
            PerfAddSample(kPerfXrOther, (float)(std::max)(0.0, xrTotal - xrNamed));
            if (g_perfXrFrame) PerfAddSample(kPerfPeriod, g_perfPeriodMs);
            PerfAddSample(kPerfDraws, (float)g_perfDraws);
            const LONG dupNow = InterlockedCompareExchange(&g_dupDraws, 0, 0);
            PerfAddSample(kPerfDupDraws, (float)(std::max)(0L, (long)(dupNow - g_perfDupMark)));

            const bool missed = g_perfXrFrame && perfMissed((float)wall, g_perfPeriodMs);
            const bool throttled = g_perfXrFrame && perfThrottled(g_perfPeriodMs, g_perfNativeMs);
            const bool stereo = g_perfXrFrame && g_submittedLayerKind == 1;
            DcFrameEnd(wall, submit, g_perfDraws, stereo);
            if (stereo && !g_perfFirstStarted) {
                g_perfFirstStarted = true;
                g_perfFirst.reset();
                Log("[perf] stereo gameplay started at frame %ld - first-300-frames summary follows", g_perfFrame);
            }
            auto count = [&](auto& w) {
                ++w.frames; w.missed += missed; w.throttled += throttled;
                w.noRender += (g_perfXrFrame && !g_perfShouldRender); w.stereo += stereo;
            };
            count(g_perfWin);
            if (g_perfFirstStarted && !g_perfFirstDone) {
                count(g_perfFirst);
                if (g_perfFirst.full()) {
                    g_perfFirstDone = true;
                    PerfLogWindowT("first 300 frames of stereo gameplay", g_perfFirst);
                }
            }
            if (g_perfWin.full()) {
                char title[48];
                snprintf(title, sizeof(title), "frames to %ld", g_perfFrame);
                PerfLogWindowT(title, g_perfWin);
                DcWindowLog();
                g_perfWin.reset();
                g_perfGpuNotReady = 0;
            }
        }
    }
    g_perfDupMark = InterlockedCompareExchange(&g_dupDraws, 0, 0);
    for (double& a : g_perfAcc) a = 0.0;
    g_perfSyncInXr = 0.0;
    g_perfRetMs = ret;
    g_perfFirstDrawMs = 0.0;
    g_perfDraws = 0;
    g_perfXrFrame = false;
    DcFrameReset();
}
