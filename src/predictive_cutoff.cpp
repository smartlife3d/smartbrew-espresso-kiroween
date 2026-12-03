#include "predictive_cutoff.h"

#include <cmath>

namespace espresso {

bool shouldCutoff(float currentWeight, float cupFlowRate, float dripLagSeconds, float targetYield) {
    if (!(targetYield > 0.0f)) return false;  // also false for NaN
    return currentWeight + cupFlowRate * dripLagSeconds >= targetYield;
}

float cupFlowRate(const WeightSample* samples, size_t count, unsigned windowMs) {
    if (samples == nullptr || count < 2) return 0.0f;
    const WeightSample& newest = samples[count - 1];
    size_t first = count - 1;
    while (first > 0 && (unsigned)(newest.timestampMs - samples[first - 1].timestampMs) <= windowMs) {
        --first;
    }
    if (first == count - 1) return 0.0f;
    unsigned dt = newest.timestampMs - samples[first].timestampMs;
    if (dt == 0) return 0.0f;
    return (newest.grams - samples[first].grams) / (static_cast<float>(dt) / 1000.0f);
}

void FinalYieldSettler::begin(unsigned startMs) {
    startMs_ = startMs;
    count_ = 0;
    settled_ = false;
    final_ = 0.0f;
}

bool FinalYieldSettler::update(unsigned timestampMs, float grams) {
    if (settled_) return true;
    if (count_ == kMax) {  // drop oldest
        for (size_t i = 1; i < kMax; ++i) buf_[i - 1] = buf_[i];
        --count_;
    }
    buf_[count_++] = {timestampMs, grams};

    const unsigned elapsed = timestampMs - startMs_;

    // Stable: the trailing 2 s are covered and max-min over them is < 0.1 g.
    if (elapsed >= kSettleWindowMs) {
        const unsigned windowStart = timestampMs - kSettleWindowMs;
        // Need a sample at or before windowStart to cover the whole window.
        bool covered = false;
        float lo = grams, hi = grams;
        for (size_t i = 0; i < count_; ++i) {
            if (buf_[i].timestampMs <= windowStart) {
                covered = true;
            }
            if ((unsigned)(timestampMs - buf_[i].timestampMs) <= kSettleWindowMs) {
                if (buf_[i].grams < lo) lo = buf_[i].grams;
                if (buf_[i].grams > hi) hi = buf_[i].grams;
            }
        }
        // Include the last sample at/before the window start (the value held at that moment).
        if (covered) {
            for (size_t i = count_; i-- > 0;) {
                if (buf_[i].timestampMs <= windowStart) {
                    if (buf_[i].grams < lo) lo = buf_[i].grams;
                    if (buf_[i].grams > hi) hi = buf_[i].grams;
                    break;
                }
            }
            if (hi - lo < kSettleChangeGrams) {
                settled_ = true;
                final_ = grams;
                return true;
            }
        }
    }

    if (elapsed >= kSettleTimeoutMs) {
        settled_ = true;
        final_ = grams;
        return true;
    }
    return false;
}

float updateDripLag(float oldLag, float finalYield, float weightAtCutoff,
                    float cupFlowRateAtCutoff, float smoothingMax) {
    if (!std::isfinite(oldLag) || !std::isfinite(finalYield) || !std::isfinite(weightAtCutoff) ||
        !std::isfinite(cupFlowRateAtCutoff) || !std::isfinite(smoothingMax)) {
        return oldLag;
    }
    if (cupFlowRateAtCutoff < kMinCutoffFlowForLag) return oldLag;
    float alpha = smoothingMax;
    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    float implied = (finalYield - weightAtCutoff) / cupFlowRateAtCutoff;
    if (implied < 0.0f) implied = 0.0f;
    return oldLag + alpha * (implied - oldLag);
}

}  // namespace espresso
