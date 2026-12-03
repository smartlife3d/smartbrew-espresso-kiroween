#pragma once

// Pre-brew hardware check. Pure logic, no hardware access.
// Requirements 8.2-8.7. Items are checked in order: mains frequency, pressure
// at rest, then (only when the Profile has a target yield) scale connection and tare.

#include <cstdint>

#include "profile.h"
#include "types.h"

namespace espresso {

enum class PrebrewItem : uint8_t { None = 0, MainsFrequency, Pressure, ScaleConnected, Tare };

struct PrebrewConfig {
    float minFrequencyHz = 45.0f;
    float maxFrequencyHz = 65.0f;
    float maxRestPressureBar = 1.0f;   // at-rest window is [0, max]
    float tareToleranceG = 0.5f;       // weight must be within +/- this after tare
    uint32_t tareTimeoutMs = 3000;     // tare must verify within this
};

struct PrebrewResult {
    bool passed = false;
    PrebrewItem failed = PrebrewItem::None;  // first failing item; None when passed
    // True only for Tare: weight not yet within tolerance but the timeout has not
    // elapsed. The Shot must not start; call again with a later tareElapsedMs.
    bool tarePending = false;
};

// tareElapsedMs: time since the tare command was issued. Ignored when the
// Profile has no target yield. Verified when |weight| <= tolerance and
// tareElapsedMs <= timeout; fails (not pending) once the timeout is exceeded.
PrebrewResult runPrebrewCheck(const SensorSnapshot& snap, const Profile& profile,
                              uint32_t tareElapsedMs = 0,
                              const PrebrewConfig& cfg = PrebrewConfig{});

// Stable item name for client reports (Req 8.6, 8.7).
const char* prebrewItemName(PrebrewItem item);

}  // namespace espresso
