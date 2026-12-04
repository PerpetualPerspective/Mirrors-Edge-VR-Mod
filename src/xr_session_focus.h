#pragma once
#include <cstdint>

// SteamVR focus safeguard, platform independent so the tests can drive it.
//
// The runtime reports VISIBLE while its dashboard is open, and the mod then holds game input
// and keeps submitting frames. On SteamVR the FOCUSED event that should follow the dashboard
// closing has been seen to never arrive, which leaves input held for good. xrSyncActions is the
// second witness: it returns XR_SESSION_NOT_FOCUSED (a success code, not XR_SUCCESS) for as long
// as the session is unfocused. So a run of plain XR_SUCCESS results while the runtime still says
// VISIBLE is treated as focused again. The run must be long and must start well after the
// VISIBLE event, so a sync racing the dashboard opening cannot release input under it.
namespace mevr {
struct FocusFallback {
    static constexpr int kSuccessFrames = 30;          // ~0.3-0.4 s of plain XR_SUCCESS
    static constexpr int64_t kSettleNs = 1000000000LL; // ignore the first second after VISIBLE

    bool promoted = false;
    int streak = 0;
    int64_t visibleAt = 0;
    long promotions = 0;

    // A session-state event from the runtime. Any real event cancels a promotion.
    void onRuntimeState(bool visible, int64_t now) {
        promoted = false; streak = 0;
        visibleAt = visible ? now : 0;
    }
    // One xrSyncActions result. plainSuccess = (result == XR_SUCCESS); notFocused =
    // (result == XR_SESSION_NOT_FOCUSED). runtimeVisible = the last runtime event was VISIBLE.
    // Returns true while the session should be treated as focused by the fallback.
    bool onSync(bool runtimeVisible, bool plainSuccess, bool notFocused, int64_t now) {
        if (!runtimeVisible) { promoted = false; streak = 0; return false; }
        if (notFocused) { promoted = false; streak = 0; return false; }
        if (!plainSuccess) { streak = 0; return promoted; }
        if (promoted) return true;
        if (visibleAt == 0 || now - visibleAt < kSettleNs) { streak = 0; return false; }
        if (++streak >= kSuccessFrames) { promoted = true; ++promotions; }
        return promoted;
    }
};
}
