#pragma once

// Pure decisions for the frame hand-off from the game's D3D9 device to the OpenXR swapchains.
// No Windows, D3D or OpenXR dependency; tested by tools/test-frame-sync.cpp. Used by
// SubmitTestQuad and the shared-surface frame grab in d3d9.cpp.

namespace mevr {

// ---- the flat-quad copy ----
//
// The quad swapchain holds the whole captured frame (5152x2898 at the user's size, ~60 MB) and
// used to be filled on EVERY frame, before the code knew which layer it would submit - so on
// stereo frames it cost a full-frame copy plus a swapchain acquire/wait that nothing displayed.
// It is now filled only on frames that actually submit the quad, from that frame's own capture,
// so the flat screen can never show a stale frame when stereo drops back to it.
inline bool quadCopyNeeded(bool shouldRender, bool stereoSubmitted)
{
    return shouldRender && !stereoSubmitted;
}

// Whether the flat-quad layer can be submitted when stereo did not take this frame: either this
// frame wrote a fresh image into the swapchain, or the runtime asked for a rendered frame and the
// current swapchain already holds a previously released image to reuse instead of going black.
inline bool quadLayerReady(bool submitted, bool shouldRender, bool quadHasImage, bool haveSwapchain)
{
    return submitted || (shouldRender && quadHasImage && haveSwapchain);
}

// ---- when the CPU waits for the GPU to finish the grabbed frame ----
//
// The D3D9 blit into the shared surface must have retired before D3D11 reads that surface.
// D3D9Ex has no fence or keyed mutex for a shared surface, so the only ordering available is
// the CPU observing an event query, and the blit sits behind the whole game frame - waiting for
// it IS waiting for the frame. The modes differ only in WHERE that wait happens:
//
//   spin     (default) right after the blit, before xrWaitFrame - the long-standing behaviour.
//   overlap  the event query is issued and flushed, xrWaitFrame runs, and the wait happens just
//            before the first D3D11 read of the surface. The GPU finishes the frame while
//            xrWaitFrame is blocked instead of before it is called.
//
// Neither mode changes WHICH image is submitted or which views it is submitted with, so neither
// adds a frame of latency or a pose/image mismatch. What overlap trades: the GPU's remaining work
// now sits between xrWaitFrame and xrEndFrame. When it is longer than the runtime's slack, the
// frame is submitted late for the display time xrWaitFrame predicted and the compositor shows it
// a refresh later, reprojected further. Spin keeps that window short by waiting before
// xrWaitFrame is even called.
enum CaptureSyncMode { kCaptureSyncSpin = 0, kCaptureSyncOverlap = 1 };

inline bool captureSyncEqualsNoCase(const char* a, const char* b)
{
    if (!a || !b) return false;
    for (; *a && *b; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
    }
    return *a == 0 && *b == 0;
}

inline bool parseCaptureSync(const char* v, CaptureSyncMode* out)
{
    if (captureSyncEqualsNoCase(v, "spin"))    { *out = kCaptureSyncSpin;    return true; }
    if (captureSyncEqualsNoCase(v, "overlap")) { *out = kCaptureSyncOverlap; return true; }
    return false;
}

inline const char* captureSyncName(CaptureSyncMode m) { return m == kCaptureSyncOverlap ? "overlap" : "spin"; }

// The owed wait, as a tiny state machine, so "every D3D11 read is preceded by a completed wait"
// is checkable without a GPU.
struct CaptureSyncState {
    bool pending = false;
    // The blit's event query was just issued. True = the caller must wait for it NOW.
    bool issued(CaptureSyncMode m)
    {
        pending = (m == kCaptureSyncOverlap);
        return m == kCaptureSyncSpin;
    }
    // About to read the shared surface from D3D11. True = a wait is owed and must happen first.
    // Idempotent: only the first read of a frame waits.
    bool beforeRead()
    {
        const bool owe = pending;
        pending = false;
        return owe;
    }
    // The shared surface or its query was destroyed: nothing to wait for any more.
    void reset() { pending = false; }
};

}  // namespace mevr
