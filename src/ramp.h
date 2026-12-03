// Ramp shaping. Pure C++, no Arduino includes.
#pragma once

#include <cstdint>

#include "types.h"

namespace espresso {

// Value at `elapsedMs` of a ramp from `start` to `end` lasting `durationMs`.
// Result always lies between start and end (inclusive), equals start at 0 ms and end at
// durationMs or later. Step holds `start` until the duration elapses, then jumps to `end`
// (use durationMs = 0 for an immediate jump). A zero duration returns `end` for every shape.
float shapeRamp(RampShape shape, float start, float end, uint32_t elapsedMs, uint32_t durationMs);

}  // namespace espresso
