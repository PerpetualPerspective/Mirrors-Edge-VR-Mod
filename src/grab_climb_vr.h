#pragma once
#include <cmath>
#include <cstdint>

// Native-VR Grabbing & Climbing helpers:
//   - Grip buffering (SEEKING state) + invalid-grab rejection indicator timer
//   - Tether stretch haptic tension & auto-release when physical hand stretches too far
//   - Release fling velocity ring buffer (5-10 frame trimmed mean, spike-filtered)
//   - Head-clears-lip auto-mantle trigger for ledges
// Pure and header-only so tools/test-grab-climb-vr.cpp can verify every rule deterministically.
namespace mevr {

struct GrabClimbConfig {
    float snapRadiusM       = 0.18f;   // 12..18 cm forgiving grab sphere
    float tetherWarnM       = 0.45f;   // start haptic spring tension above this stretch
    float tetherBreakM      = 0.95f;   // auto-release if stretched past this (non-bar surfaces)
    float invalidFlashSec   = 0.35f;   // duration of crossed-out GRAB indicator on invalid grip
    float flingMinSpeedMS   = 1.15f;   // minimum inverted hand speed to count as a release fling
    float flingBoost        = 1.25f;   // multiplier applied to averaged inverted hand velocity
    float flingMaxSpeedUU   = 820.0f;  // safety ceiling in UU/s
    float mantleLipClearUU  = 5.0f;    // headset Z above ledge Z for auto-mantle
    float mantlePullVelMS   = 0.35f;   // downward hand speed (or forward stick) during auto-mantle
};

struct HandFlingSample {
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
};

// 8-frame velocity ring buffer with single-frame spike filtering (drops the fastest & slowest
// sample by magnitude when >= 4 samples are present, then averages the rest).
struct ReleaseFlingBuffer {
    static constexpr int kCap = 8;
    HandFlingSample ring[kCap] = {};
    int count = 0;
    int head  = 0;

    void reset() { count = 0; head = 0; }

    void push(float vx, float vy, float vz)
    {
        if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz)) return;
        ring[head] = { vx, vy, vz };
        head = (head + 1) % kCap;
        if (count < kCap) ++count;
    }

    // Computes averaged INVERTED hand velocity (-handVel) in m/s, filtering single-frame spikes.
    bool computeInvertedAvg(float* outVx, float* outVy, float* outVz, float* outSpeed) const
    {
        if (count <= 0) return false;
        float mag[kCap];
        int maxIdx = 0, minIdx = 0;
        for (int i = 0; i < count; ++i) {
            const auto& s = ring[i];
            mag[i] = std::sqrt(s.vx * s.vx + s.vy * s.vy + s.vz * s.vz);
            if (mag[i] > mag[maxIdx]) maxIdx = i;
            if (mag[i] < mag[minIdx]) minIdx = i;
        }
        const bool trim = (count >= 4 && maxIdx != minIdx);
        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
        int used = 0;
        for (int i = 0; i < count; ++i) {
            if (trim && (i == maxIdx || i == minIdx)) continue;
            sx += ring[i].vx;
            sy += ring[i].vy;
            sz += ring[i].vz;
            ++used;
        }
        if (used <= 0) return false;
        const float inv = -1.0f / static_cast<float>(used);
        const float ix = sx * inv, iy = sy * inv, iz = sz * inv;
        const float sp = std::sqrt(ix * ix + iy * iy + iz * iz);
        if (outVx) *outVx = ix;
        if (outVy) *outVy = iy;
        if (outVz) *outVz = iz;
        if (outSpeed) *outSpeed = sp;
        return true;
    }
};

// Computes release launch velocity in UE3 UU/s from a hand's fling buffer.
// Returns true if the player deliberately flung (>= flingMinSpeedMS).
inline bool ComputeReleaseFlingUU(const ReleaseFlingBuffer& buf, float uuPerMetre,
                                  const GrabClimbConfig& cfg,
                                  float* outVxUU, float* outVyUU, float* outVzUU)
{
    float ix = 0.0f, iy = 0.0f, iz = 0.0f, sp = 0.0f;
    if (!buf.computeInvertedAvg(&ix, &iy, &iz, &sp)) return false;
    if (sp < cfg.flingMinSpeedMS) return false;

    const float scale = cfg.flingBoost * uuPerMetre;
    float vx = ix * scale, vy = iy * scale, vz = iz * scale;
    const float mag = std::sqrt(vx * vx + vy * vy + vz * vz);
    if (mag > cfg.flingMaxSpeedUU && mag > 1e-4f) {
        const float k = cfg.flingMaxSpeedUU / mag;
        vx *= k; vy *= k; vz *= k;
    }
    if (outVxUU) *outVxUU = vx;
    if (outVyUU) *outVyUU = vy;
    if (outVzUU) *outVzUU = vz;
    return true;
}

// Evaluates tether stretch for an anchored hand: returns haptic tension [0..0.5] and sets
// *outBreak = true if physical hand stretch exceeded tetherBreakM.
inline float EvalTetherStretch(float stretchM, const GrabClimbConfig& cfg, bool* outBreak)
{
    if (outBreak) *outBreak = false;
    if (!std::isfinite(stretchM) || stretchM <= cfg.tetherWarnM) return 0.0f;
    if (stretchM >= cfg.tetherBreakM) {
        if (outBreak) *outBreak = true;
        return 0.6f;
    }
    const float span = cfg.tetherBreakM - cfg.tetherWarnM;
    const float t = (span > 1e-4f) ? (stretchM - cfg.tetherWarnM) / span : 1.0f;
    return 0.15f + 0.35f * t;
}

// Evaluates whether holding Grip should latch this frame (SEEKING buffer).
// Returns true if hand should latch onto the surface; sets *outInvalidFlash on a fresh
// Grip press that missed any valid surface.
inline bool EvalGrabSeek(bool gripNow, bool gripPrev, bool alreadyAnchored,
                         bool surfaceValid, bool inRange, bool* outInvalidFlash)
{
    if (outInvalidFlash) *outInvalidFlash = false;
    if (!gripNow || alreadyAnchored) return false;
    if (surfaceValid && inRange) return true;
    if (!gripPrev) {
        if (outInvalidFlash) *outInvalidFlash = true;
    }
    return false;
}

// Evaluates head-clears-lip auto-mantle on a ledge: triggers when the player's eye height
// clears ledgeZ + mantleLipClearUU while pulling downward or pushing stick forward.
inline bool EvalAutoMantle(bool onLedge, bool anyHandAnchored,
                           float headZUU, float ledgeZUU,
                           float handPullDownVelMS, float stickFwd,
                           const GrabClimbConfig& cfg = GrabClimbConfig{})
{
    if (!onLedge || !anyHandAnchored) return false;
    if (headZUU < ledgeZUU + cfg.mantleLipClearUU) return false;
    return (handPullDownVelMS >= cfg.mantlePullVelMS) || (stickFwd >= 0.25f);
}

} // namespace mevr
