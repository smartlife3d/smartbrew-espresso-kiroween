// Predictive cutoff, Cup_Flow_Rate, Final_Yield settling and Drip_Lag learning.
// Pure logic: no Arduino includes.
#pragma once
#include <cstddef>

namespace espresso {

constexpr float kSettleChangeGrams = 0.1f;     // Req 6.4
constexpr unsigned kSettleWindowMs = 2000;     // Req 6.4
constexpr unsigned kSettleTimeoutMs = 8000;    // Req 6.4
constexpr float kDefaultDripLagSmoothingMax = 0.25f;  // Req 6.5
constexpr float kMinCutoffFlowForLag = 0.05f;  // g/s; below this the implied lag is unusable

struct WeightSample {
    unsigned timestampMs;
    float grams;
};

// Req 6.2, 6.8: true iff targetYield > 0 (a target is set) and
// currentWeight + cupFlowRate * dripLagSeconds >= targetYield.
// Never fires when targetYield <= 0 or is NaN.
bool shouldCutoff(float currentWeight, float cupFlowRate, float dripLagSeconds, float targetYield);

// Req 6.3: Cup_Flow_Rate [g/s] over the trailing window ending at the newest sample.
// samples must be in ascending time order. Uses the oldest sample whose age is
// <= windowMs relative to the newest one; returns 0 if fewer than 2 samples fall in
// the window or the elapsed time is zero.
float cupFlowRate(const WeightSample* samples, size_t count, unsigned windowMs);

// Req 6.4: Final_Yield settling tracker. Feed post-shot samples in time order.
class FinalYieldSettler {
public:
    // Start waiting at the given time (shot end).
    void begin(unsigned startMs);
    // Feed a sample. Returns true once settled (result available via finalYield()).
    bool update(unsigned timestampMs, float grams);
    bool settled() const { return settled_; }
    float finalYield() const { return final_; }

private:
    static constexpr size_t kMax = 64;
    WeightSample buf_[kMax];
    size_t count_ = 0;
    unsigned startMs_ = 0;
    bool settled_ = false;
    float final_ = 0.0f;
};

// Req 6.5: new Drip_Lag in seconds. The lag implied by this shot is
// (finalYield - weightAtCutoff) / cupFlowRateAtCutoff. The result moves from oldLag
// toward the implied value by at most smoothingMax (clamped to 0..1) of the difference.
// Returns oldLag if inputs are unusable (flow rate too small, non-finite values).
float updateDripLag(float oldLag, float finalYield, float weightAtCutoff,
                    float cupFlowRateAtCutoff, float smoothingMax);

}  // namespace espresso
