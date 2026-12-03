#include "pump_model.h"
#include <algorithm>
#include <cmath>

namespace espresso {

namespace {
float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
float pressureFactor(float p) { return clampf(1.0f - p / kPumpMaxPressureBar, 0.0f, 1.0f); }
}  // namespace

float estimateFlow(float power, float measuredPressure, float gain) {
    if (!(gain > 0.0f)) return 0.0f;
    return gain * clampf(power, 0.0f, 100.0f) * pressureFactor(measuredPressure);
}

float powerForFlow(float targetFlow, float measuredPressure, float gain) {
    float f = pressureFactor(measuredPressure);
    if (!(gain > 0.0f) || !(targetFlow > 0.0f)) return 0.0f;
    if (f <= 0.0f) return 100.0f;
    return clampf(targetFlow / (gain * f), 0.0f, 100.0f);
}

float powerForPressure(float targetPressure) {
    return clampf(targetPressure / kPumpMaxPressureBar * 100.0f, 0.0f, 100.0f);
}

float updateGain(float meanEstimate, float meanCupFlow, float currentGain, const GainLimits& limits) {
    if (!(meanEstimate > 0.0f) || !(meanCupFlow >= 0.0f) || !(currentGain > 0.0f)) {
        return clampf(currentGain, limits.minGain, limits.maxGain);
    }
    float desired = currentGain * meanCupFlow / meanEstimate;
    float lo = currentGain * (1.0f - kMaxGainChangeFraction);
    float hi = currentGain * (1.0f + kMaxGainChangeFraction);
    return clampf(clampf(desired, lo, hi), limits.minGain, limits.maxGain);
}

bool calibrationEligible(unsigned steadyDurationMs, unsigned maxGapMs) {
    return steadyDurationMs >= kMinSteadyMs && maxGapMs <= kMaxScaleGapMs;
}

float defaultGain() { return kDefaultPumpGain; }
float defaultDripLag() { return kDefaultDripLagSeconds; }

}  // namespace espresso
