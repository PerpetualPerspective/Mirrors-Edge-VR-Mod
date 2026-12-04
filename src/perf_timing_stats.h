#pragma once

// Pure statistics and verdict logic for the per-frame performance breakdown (PerfTiming).
// No Windows, D3D or OpenXR dependency, so tools/test-perf-timing.cpp can exercise it directly.
// The runtime glue (clocks, GPU queries, logging) lives in perf_timing.inl.

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace mevr {

// One row per measured item. All values are milliseconds except the two draw counts.
enum PerfItem {
    kPerfWall = 0,     // Present return -> next Present return: one whole frame on the render thread
    kPerfGame,         // Present return -> next Present call: the engine's own work
    kPerfGameWait,     //   part of it before the frame's first draw: waiting on the game thread
    kPerfGameSubmit,   //   first draw -> Present call: draw submission
    kPerfBusy,         // wall minus xrWaitFrame: what the frame cost when not paced by the runtime
    kPerfMod,          // the mod's own work in Present outside the grab and the XR frame
    kPerfGrab,         // frame grab (StretchRect into the shared surface + sync)
    kPerfGrabSync,     //   the event-query spin: CPU waiting for the GPU to finish the frame
    kPerfXrWait,       // xrWaitFrame blocked
    kPerfXrBegin,      // xrBeginFrame
    kPerfQuad,         // flat-quad swapchain acquire/wait/copy/release (runs even in stereo)
    kPerfEyeWait,      // eye swapchains acquire + xrWaitSwapchainImage, both eyes
    kPerfEyeFill,      // whole FillEye for both eyes (acquire, wait, copy, vignette, release)
    kPerfXrEnd,        // xrEndFrame
    kPerfXrOther,      // rest of the XR frame (views, head tracking, input, menu layers)
    kPerfPresent,      // the real D3D9 Present call
    kPerfPeriod,       // the runtime's predictedDisplayPeriod
    kPerfGpuGame,      // D3D9 GPU: first draw -> Present call
    kPerfGpuMod,       // D3D9 GPU: Present call -> real Present (overlay, ghost hands, grab blit)
    kPerfGpuCopy,      // D3D11 GPU: xrBeginFrame -> xrEndFrame (swapchain copies, vignette, menu)
    kPerfDraws,        // draw calls the game issued this frame
    kPerfDupDraws,     // of those, drawn twice for stereo
    kPerfItemCount
};

inline const char* perfItemName(int item)
{
    static const char* const names[kPerfItemCount] = {
        "wall", "game", "game-wait", "submit", "busy", "mod", "grab", "grab-sync", "xrWait",
        "xrBegin", "quad", "eyeWait", "eyeFill", "xrEnd", "xrOther", "present", "period",
        "d3d9-game", "d3d9-mod", "d3d11-copy", "draws", "dup-draws"
    };
    return (item >= 0 && item < kPerfItemCount) ? names[item] : "?";
}

struct PerfStat { float mean = 0, p95 = 0, max = 0; int n = 0; };

// Mean, p95 (nearest rank) and max. `scratch` must hold n floats; `v` is not modified.
inline PerfStat perfStat(const float* v, int n, float* scratch)
{
    PerfStat s;
    if (!v || n <= 0) return s;
    double sum = 0.0;
    float mx = v[0];
    for (int i = 0; i < n; ++i) { sum += v[i]; if (v[i] > mx) mx = v[i]; scratch[i] = v[i]; }
    int rank = (int)((95LL * n + 99) / 100);          // ceil(0.95 n), 1-based
    if (rank < 1) rank = 1;
    std::nth_element(scratch, scratch + (rank - 1), scratch + n);
    s.mean = (float)(sum / n);
    s.p95  = scratch[rank - 1];
    s.max  = mx;
    s.n    = n;
    return s;
}

// A fixed-capacity window of per-frame samples, one series per item. GPU items arrive a few
// frames late and may be missing, so each series keeps its own count.
template <int N>
struct PerfWindow {
    float v[kPerfItemCount][N];
    int   n[kPerfItemCount];
    int   frames, missed, noRender, throttled, stereo;
    void reset()
    {
        for (int i = 0; i < kPerfItemCount; ++i) n[i] = 0;
        frames = missed = noRender = throttled = stereo = 0;
    }
    void add(int item, float x)
    {
        if (item >= 0 && item < kPerfItemCount && n[item] < N) v[item][n[item]++] = x;
    }
    PerfStat stat(int item, float* scratch) const { return perfStat(v[item], n[item], scratch); }
    bool full() const { return frames >= N; }
};

// Per-frame pacing classification.
//   missed:    the frame spanned more than 1.5 display periods, i.e. at least one refresh went
//              by without a new image.
//   throttled: the runtime's own period is more than 1.5x the headset's native period (SteamVR
//              dropping to half rate, 90 -> 45 Hz).
inline bool perfMissed(float wallMs, float periodMs)       { return periodMs > 0.1f && wallMs > 1.5f * periodMs; }
inline bool perfThrottled(float periodMs, float nativeMs)  { return nativeMs > 0.1f && periodMs > 1.5f * nativeMs; }

// ---------------------------------------------------------------- the verdict
//
// The frame loop is serial on the render thread: [wait for game thread][submit draws, GPU works
// alongside][grab: StretchRect + spin until the GPU has finished the frame][xrWaitFrame]
// [copies][xrEndFrame][Present]. The grab's spin means the GPU never runs ahead into the next
// frame, so "GPU tail after the CPU stopped submitting" shows up as grab-sync time.
//
// Rules, first match wins. P is the headset's NATIVE period (the smallest predictedDisplayPeriod
// seen), so a runtime that has dropped to 45 Hz cannot pass for "hitting refresh".
//   1 none        wall <= 1.10 P, at most 5% of frames missed an interval, not throttled
//   2 frame cap   engine FrameCap below refresh (1000/cap > 1.05 P) and the wall is within 15%
//                 of the cap's frame time: the cap is the ceiling. The rest of the rules are then
//                 evaluated without game-wait (which contains the cap's sleep) and appended.
//   3 GPU         D3D9 game GPU time >= 0.90 P AND the grab waited >= max(1 ms, 0.1 P) for the
//                 GPU (it was still behind when the CPU finished)
//   4 CPU         game (wait + submit) >= 0.90 P and the grab barely waited (< that threshold):
//                 "CPU game-thread" when the wait dominates, "CPU draw-submit" otherwise
//   5 copy/sync   busy >= 0.90 P and the sync waits (grab-sync + quad + eye waits + xrEnd +
//                 Present) >= 0.20 P: each part fits, the serial sum does not
//   6 snapping    > 10% of frames missed an interval while mean busy < 0.90 P: the work fits
//                 but overruns are rounded up to whole periods by xrWaitFrame
//   7 over budget busy >= 0.90 P with no dominant part (names the largest)
//   8 unclear
struct PerfVerdictInput {
    float periodMs = 0;      // native display period
    float wallMs = 0, busyMs = 0, busyP95 = 0, xrWaitMs = 0;
    float gameWaitMs = 0, gameSubmitMs = 0, grabSyncMs = 0;
    float syncWaitsMs = 0;   // grab-sync + quad + eye waits + xrEnd + present
    float gpuGameMs = -1;    // < 0 = no GPU samples
    float missedFrac = 0, throttledFrac = 0;
    float capFps = 0;        // engine FrameCap; 0 = unlimited
    float draws = 0, dupDraws = 0;
};

enum PerfLimiter {
    kLimNone = 0, kLimFrameCap, kLimGpu, kLimCpuGame, kLimCpuSubmit, kLimCopySync,
    kLimSnapping, kLimOverBudget, kLimUnclear, kLimUnknown
};

inline float perfGpuWaitThreshold(float periodMs) { return (std::max)(1.0f, 0.1f * periodMs); }

// projected = true judges an ESTIMATED uncapped frame (see perfVerdictLine): its wall is only a
// CPU-side estimate, so the GPU and CPU rules are asked before "none" rather than after.
inline PerfLimiter perfVerdictNoCap(const PerfVerdictInput& in, bool projected = false)
{
    const float P = in.periodMs;
    if (P <= 0.1f) return kLimUnknown;
    const bool fits = in.wallMs <= 1.10f * P && in.missedFrac <= 0.05f && in.throttledFrac <= 0.05f;
    if (fits && !projected) return kLimNone;
    const float gpuWait = perfGpuWaitThreshold(P);
    if (in.gpuGameMs >= 0.90f * P && in.grabSyncMs >= gpuWait) return kLimGpu;
    if (in.gameWaitMs + in.gameSubmitMs >= 0.90f * P && in.grabSyncMs < gpuWait)
        return (in.gameWaitMs >= in.gameSubmitMs) ? kLimCpuGame : kLimCpuSubmit;
    if (fits) return kLimNone;
    if (in.busyMs >= 0.90f * P && in.syncWaitsMs >= 0.20f * P) return kLimCopySync;
    if (in.missedFrac > 0.10f && in.busyMs < 0.90f * P) return kLimSnapping;
    if (in.busyMs >= 0.90f * P) return kLimOverBudget;
    return kLimUnclear;
}

inline bool perfCapIsCeiling(const PerfVerdictInput& in)
{
    if (in.capFps <= 0.0f || in.periodMs <= 0.1f) return false;
    const float capMs = 1000.0f / in.capFps;
    return capMs > 1.05f * in.periodMs && in.wallMs <= 1.15f * capMs;
}

inline PerfLimiter perfVerdict(const PerfVerdictInput& in)
{
    if (in.periodMs <= 0.1f) return kLimUnknown;
    // "none" first: a cap at or above refresh is not a limiter.
    const PerfLimiter base = perfVerdictNoCap(in);
    if (base == kLimNone) return kLimNone;
    if (perfCapIsCeiling(in)) return kLimFrameCap;
    return base;
}

// One limiter as text, with the numbers that triggered it.
inline int perfLimiterText(const PerfVerdictInput& in, PerfLimiter lim, char* out, size_t cap)
{
    const float P = in.periodMs;
    switch (lim) {
    case kLimNone:
        return snprintf(out, cap, "none (hitting refresh: wall %.1f ms, period %.1f)", in.wallMs, P);
    case kLimFrameCap:
        return snprintf(out, cap, "engine frame cap (FrameCap %.0f fps < %.0f Hz; wall %.1f ms)",
                        in.capFps, 1000.0f / P, in.wallMs);
    case kLimGpu:
        return snprintf(out, cap, "GPU (game %.1f ms > 0.9 x period %.1f; grab waited %.1f ms for the GPU)",
                        in.gpuGameMs, P, in.grabSyncMs);
    case kLimCpuGame:
        return snprintf(out, cap, "CPU game-thread (render thread waited %.1f ms for the game, submit %.1f; period %.1f)",
                        in.gameWaitMs, in.gameSubmitMs, P);
    case kLimCpuSubmit:
        return snprintf(out, cap, "CPU draw-submit (submit %.1f ms for %.0f draws, %.0f duplicated; wait %.1f; period %.1f)",
                        in.gameSubmitMs, in.draws, in.dupDraws, in.gameWaitMs, P);
    case kLimCopySync:
        return snprintf(out, cap, "copy/sync stall (sync waits %.1f ms of busy %.1f; period %.1f; game %.1f + grab-sync %.1f serialised)",
                        in.syncWaitsMs, in.busyMs, P, in.gameWaitMs + in.gameSubmitMs, in.grabSyncMs);
    case kLimSnapping:
        return snprintf(out, cap, "xrWaitFrame snapping (busy %.1f ms fits period %.1f, p95 %.1f; %.0f%% of frames missed an interval)",
                        in.busyMs, P, in.busyP95, 100.0f * in.missedFrac);
    case kLimOverBudget: {
        const char* name = "game submit"; float v = in.gameSubmitMs;
        if (in.gameWaitMs > v)  { name = "game wait"; v = in.gameWaitMs; }
        if (in.syncWaitsMs > v) { name = "sync waits"; v = in.syncWaitsMs; }
        return snprintf(out, cap, "over budget, no single cause (busy %.1f ms vs period %.1f; largest %s %.1f)",
                        in.busyMs, P, name, v);
    }
    case kLimUnclear:
        return snprintf(out, cap, "unclear (wall %.1f ms, busy %.1f, period %.1f, missed %.0f%%)",
                        in.wallMs, in.busyMs, P, 100.0f * in.missedFrac);
    default:
        return snprintf(out, cap, "unknown (no XR display period yet)");
    }
}

// The full verdict text. When the frame cap is the ceiling, the limiter UNDER it is appended,
// judged without game-wait because that wait holds the cap's own sleep.
inline PerfLimiter perfVerdictLine(const PerfVerdictInput& in, char* out, size_t cap)
{
    const PerfLimiter lim = perfVerdict(in);
    int w = perfLimiterText(in, lim, out, cap);
    if (lim == kLimFrameCap && w > 0 && (size_t)w < cap) {
        // What the frame would cost uncapped: busy without the wait that holds the cap's sleep.
        PerfVerdictInput under = in;
        under.busyMs = (std::max)(0.0f, in.busyMs - in.gameWaitMs);
        under.wallMs = under.busyMs;
        under.gameWaitMs = 0.0f;
        under.capFps = 0.0f;
        under.missedFrac = 0.0f; under.throttledFrac = 0.0f;
        PerfLimiter next = perfVerdictNoCap(under, true);
        if (next == kLimSnapping || next == kLimUnclear) next = kLimNone;
        char sub[256];
        perfLimiterText(under, next, sub, sizeof(sub));
        snprintf(out + w, cap - (size_t)w, "; under the cap: %s", sub);
    }
    return lim;
}

// Build the verdict input from a window's means.
template <int N>
inline PerfVerdictInput perfVerdictInput(const PerfWindow<N>& win, float nativePeriodMs, float capFps,
                                         float* scratch)
{
    PerfVerdictInput in;
    auto mean = [&](int item) { return win.stat(item, scratch).mean; };
    in.periodMs     = nativePeriodMs;
    in.wallMs       = mean(kPerfWall);
    const PerfStat busy = win.stat(kPerfBusy, scratch);
    in.busyMs       = busy.mean;
    in.busyP95      = busy.p95;
    in.xrWaitMs     = mean(kPerfXrWait);
    in.gameWaitMs   = mean(kPerfGameWait);
    in.gameSubmitMs = mean(kPerfGameSubmit);
    in.grabSyncMs   = mean(kPerfGrabSync);
    in.syncWaitsMs  = in.grabSyncMs + mean(kPerfQuad) + mean(kPerfEyeWait) + mean(kPerfXrEnd) +
                      mean(kPerfPresent);
    in.gpuGameMs    = win.n[kPerfGpuGame] > 0 ? mean(kPerfGpuGame) : -1.0f;
    in.missedFrac   = win.frames ? (float)win.missed / (float)win.frames : 0.0f;
    in.throttledFrac= win.frames ? (float)win.throttled / (float)win.frames : 0.0f;
    in.capFps       = capFps;
    in.draws        = mean(kPerfDraws);
    in.dupDraws     = mean(kPerfDupDraws);
    return in;
}

// "name m/p95/max" appended at `out + *len`.
inline void perfAppendStat(char* out, size_t cap, size_t* len, const char* name, const PerfStat& s)
{
    if (*len >= cap) return;
    const int w = (s.n > 0) ? snprintf(out + *len, cap - *len, " | %s %.1f/%.1f/%.1f", name, s.mean, s.p95, s.max)
                            : snprintf(out + *len, cap - *len, " | %s -", name);
    if (w > 0) *len = (std::min)(cap - 1, *len + (size_t)w);
}

}  // namespace mevr
