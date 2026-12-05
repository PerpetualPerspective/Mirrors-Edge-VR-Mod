#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace mevr {

// One-time gesture hints, shown once and retired after the first success or after
// visibleSeconds on screen. Values 1..9 are persisted as bits 0..8.
enum class Hint : std::uint8_t { None = 0, ThrustJump = 1, SquatSlide = 2, GrabLedge = 3,
                                 WallJump = 4, PullUp = 5, ArmSwingRun = 6,
                                 ZipLineGrab = 7, ZipLineDrop = 8, CoilJump = 9 };

// Short player-facing text (11..59 chars) for each hint; "" for None.
inline const char* hintText(Hint h)
{
    switch (h) {
        case Hint::ThrustJump:  return "Hold A, swing both hands up, release A to jump";
        case Hint::SquatSlide:  return "Squat down while running to slide";
        case Hint::GrabLedge:   return "Squeeze grip near a ledge, pipe, or bar to grab";
        case Hint::WallJump:    return "Jump again to thrust off the wall";
        case Hint::PullUp:      return "Pull both hands down to climb up";
        case Hint::ArmSwingRun: return "Pump your arms or jog in place to sprint";
        case Hint::ZipLineGrab: return "Raise arms overhead and jump to grab the zipline";
        case Hint::ZipLineDrop: return "Bring both arms down to drop from the zipline";
        case Hint::CoilJump:    return "Hold left trigger or squat mid-jump to tuck legs (coil)";
        default: return "";
    }
}

// Tracks the state of one-time hints: which are retired, which are queued, and which is currently visible.
struct HintTracker {
    static constexpr int kCount = 9;
    static constexpr std::uint32_t kAllMask = 0x1FFu;  // bits for hints 1..9
    float visibleSeconds = 10.0f;

    // Bitmask of hints that have been permanently retired.
    std::uint32_t retiredMask_ = 0u;
    // Bitmask of hints that are offered but not yet shown (queued).
    std::uint32_t pendingMask_ = 0u;
    // The hint currently on screen, or None.
    Hint currentHint_ = Hint::None;
    // Seconds the current hint has been visible.
    float secondsVisible_ = 0.0f;

    // Returns the hint currently on screen, or None.
    Hint current() const { return currentHint_; }

    // Returns true if the given hint has been permanently retired.
    bool isRetired(Hint h) const {
        if (h == Hint::None) return false;
        return (retiredMask_ & (1u << (static_cast<std::uint8_t>(h) - 1))) != 0u;
    }

    // Offers a hint: if retired, ignore; if nothing showing, show it; otherwise queue it.
    void offer(Hint h) {
        if (h == Hint::None || isRetired(h)) return;
        const std::uint32_t bit = 1u << (static_cast<std::uint8_t>(h) - 1);
        if (currentHint_ == Hint::None) {
            currentHint_ = h;
            secondsVisible_ = 0.0f;
        } else if (currentHint_ != h) {
            pendingMask_ |= bit;
        }
    }

    // Marks a hint as successfully performed: retires it, removes from queue, and advances to next.
    void succeeded(Hint h) {
        if (h == Hint::None) return;
        const std::uint32_t bit = 1u << (static_cast<std::uint8_t>(h) - 1);
        retiredMask_ |= bit;
        pendingMask_ &= ~bit;
        if (currentHint_ == h) {
            currentHint_ = Hint::None;
            secondsVisible_ = 0.0f;
            showNext();
        }
    }

    // Seconds the current hint has been on screen (0 when none is showing).
    float secondsVisible() const { return currentHint_ == Hint::None ? 0.0f : secondsVisible_; }

    // Takes a hint off screen and out of the queue WITHOUT retiring it, so it can be offered again.
    // For a hint whose moment passed before the player could read it.
    void withdraw(Hint h) {
        if (h == Hint::None) return;
        const std::uint32_t bit = 1u << (static_cast<std::uint8_t>(h) - 1);
        pendingMask_ &= ~bit;
        if (currentHint_ == h) {
            currentHint_ = Hint::None;
            secondsVisible_ = 0.0f;
            showNext();
        }
    }

    // Retires the hint if it has been on screen for at least minSeconds; otherwise withdraws it.
    // Doing the move without having read the hint does not count as learning it from the hint.
    void succeededIfSeen(Hint h, float minSeconds) {
        if (currentHint_ == h && secondsVisible_ >= minSeconds) succeeded(h);
        else withdraw(h);
    }

    // Advances the visible timer; retires the current hint on timeout and shows the next queued one.
    void tick(float dt) {
        if (dt <= 0.0f) return;
        if (currentHint_ != Hint::None) {
            secondsVisible_ += dt;
            if (secondsVisible_ > visibleSeconds) {
                retiredMask_ |= (1u << (static_cast<std::uint8_t>(currentHint_) - 1));
                currentHint_ = Hint::None;
                secondsVisible_ = 0.0f;
                showNext();
            }
        }
    }

    // Returns the bitmask of retired hints.
    std::uint32_t retiredMask() const { return retiredMask_; }

    // Writes the decimal representation of retiredMask() into buf, safely handling cap 0.
    void formatMask(char* buf, std::size_t cap) const {
        if (buf == nullptr || cap == 0) return;
        std::snprintf(buf, cap, "%u", retiredMask_);
    }

    // Parses a decimal string into retiredMask_; returns false and leaves state unchanged on failure.
    bool loadMask(const char* s) {
        if (s == nullptr) return false;
        std::size_t len = std::strlen(s);
        if (len == 0 || len > 10) return false;
        std::uint32_t value = 0u;
        for (std::size_t i = 0; i < len; ++i) {
            const char c = s[i];
            if (c < '0' || c > '9') return false;
            const std::uint32_t digit = static_cast<std::uint32_t>(c - '0');
            if (value > (0xFFFFFFFFu - digit) / 10u) return false;
            value = value * 10u + digit;
        }
        retiredMask_ = value & kAllMask;
        return true;
    }

    // Clears all retired, queued, and current hint state.
    void resetAll() {
        retiredMask_ = 0u;
        pendingMask_ = 0u;
        currentHint_ = Hint::None;
        secondsVisible_ = 0.0f;
    }

    // Shows the next non-retired queued hint in ascending enum order, or None if none remain.
    void showNext() {
        const std::uint32_t candidates = pendingMask_ & ~retiredMask_;
        if (candidates == 0u) {
            currentHint_ = Hint::None;
            secondsVisible_ = 0.0f;
            return;
        }
        for (int i = 0; i < kCount; ++i) {
            if ((candidates & (1u << i)) != 0u) {
                currentHint_ = static_cast<Hint>(i + 1);
                pendingMask_ &= ~(1u << i);
                secondsVisible_ = 0.0f;
                return;
            }
        }
        currentHint_ = Hint::None;
        secondsVisible_ = 0.0f;
    }
};

} // namespace mevr
