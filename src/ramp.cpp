#include "ramp.h"

#include <algorithm>

namespace espresso {

namespace {

// Maps linear progress f in [0, 1] to eased progress in [0, 1].
float ease(RampShape shape, float f) {
    switch (shape) {
        case RampShape::EaseIn:
            return f * f;
        case RampShape::EaseOut:
            return 1.0f - (1.0f - f) * (1.0f - f);
        case RampShape::EaseInOut:
            return f < 0.5f ? 2.0f * f * f : 1.0f - 2.0f * (1.0f - f) * (1.0f - f);
        case RampShape::Linear:
        case RampShape::Step:
        default:
            return f;
    }
}

}  // namespace

float shapeRamp(RampShape shape, float start, float end, uint32_t elapsedMs, uint32_t durationMs) {
    if (durationMs == 0 || elapsedMs >= durationMs) return end;
    if (elapsedMs == 0 || shape == RampShape::Step) return start;

    const float f = static_cast<float>(elapsedMs) / static_cast<float>(durationMs);
    const float v = start + (end - start) * ease(shape, f);
    return std::min(std::max(v, std::min(start, end)), std::max(start, end));
}

}  // namespace espresso
