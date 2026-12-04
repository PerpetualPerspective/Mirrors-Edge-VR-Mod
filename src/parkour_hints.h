#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace mevr {

// One-time gesture hints, shown once and retired after the first success or after
// visibleSeconds on screen. Values 1..6 are persisted as bits 0..5.
enum class Hint : std::uint8_t { None = 0, ThrustJump = 1, SquatSlide = 2, GrabLedge = 3,
                                 WallJump = 4, PullUp = 5, ArmSwingRun = 6 };

// Short player-facing text (11..59 chars) for each hint; "" for None.
inline const char* hintText(Hint h)
{
    switch (h) {
        case Hint::ThrustJump: return "Hold A, swing both hands up, release A to jump";
        case Hint::SquatSlide: return "Squat down fast while running to slide";
        case Hint::GrabLedge:  return "Squeeze the grip near a ledge to grab it";
        case Hint::WallJump:   return "Thrust both hands up to jump off the wall";
        case Hint::PullUp:     return "Pull both hands down to climb up";
        case Hint::ArmSwingRun: return "Pump your arms to run";
        default: return "";
    }
}

// Tracks the state of one-time hints: which are retired, which are queued, and which is currently visible.
struct HintTracker {
    static constexpr std::uint32_t kAllMask = 0x3Fu;   // bits for hints 1..6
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
        for (int i = 0; i < 6; ++i) {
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
