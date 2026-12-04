#pragma once
#include <cmath>
#include <cstdint>
namespace mevr {
// Left stick click: a tap is BACK (the game's in-game menu / cutscene skip), a hold is START (pause).
//
// SteamVR keeps the Touch menu button for its own dashboard, and Index and Vive controllers
// have no menu button an app can bind, so START needs a second home that every profile has.
// The tap is emitted on release, as a short pulse, so a hold never shows the game a BACK
// first. Pulses are held for kPulseMs so the game's per-frame poll cannot miss them.
struct TapOrHold {
    static constexpr uint64_t kHoldMs = 800, kPulseMs = 120;
    bool down = false, spent = false, blocked = false;
    uint64_t downAt = 0, tapUntil = 0, holdUntil = 0;
    void reset(bool heldNow = false) {
        down = spent = false;
        blocked = heldNow;
        downAt = tapUntil = holdUntil = 0;
    }
    void quarantine() { reset(true); }
    // Returns 0 for nothing, 1 while the tap pulse is live, 2 while the hold pulse is live.
    int sample(uint64_t now, bool pressed) {
        if (blocked) {
            if (!pressed) blocked = false;
            return 0;
        }
        if (pressed && !down) { down = true; spent = false; downAt = now; }
        else if (pressed && !spent && now - downAt >= kHoldMs) { spent = true; holdUntil = now + kPulseMs; }
        else if (!pressed && down) {
            if (!spent) tapUntil = now + kPulseMs;
            down = false; spent = false;
        }
        if (now < holdUntil) return 2;
        if (now < tapUntil) return 1;
        return 0;
    }
};
struct SnapTurn {
    bool armed=false;
    int sample(float x,bool enabled) {
        if(!enabled||!std::isfinite(x)){armed=false;return 0;}
        if(std::fabs(x)<.25f){armed=true;return 0;}
        if(armed&&std::fabs(x)>.7f){armed=false;return x>0?1:-1;}
        return 0;
    }
};
}
