// Pump power <-> flow/pressure model and gain learning. Pure logic: no Arduino includes.
#pragma once
namespace espresso {

// Model: flow [ml/s] = gain * power[%] * (1 - pressure / kPumpMaxPressureBar), flow >= 0.
constexpr float kPumpMaxPressureBar = 16.0f;
constexpr float kDefaultPumpGain = 0.1f;      // ml/s per percent power at 0 bar
constexpr float kDefaultDripLagSeconds = 1.5f;
constexpr float kMaxGainChangeFraction = 0.10f;  // per calibration update (Req 7.3)
constexpr unsigned kMinSteadyMs = 10000;         // Req 7.2 / 7.6
constexpr unsigned kMaxScaleGapMs = 1000;        // Req 7.6

struct GainLimits {
    float minGain = 0.03f;
    float maxGain = 0.30f;
};

// Output power is clamped to 0..100 percent.
float powerForFlow(float targetFlow, float measuredPressure, float gain);
float powerForPressure(float targetPressure);
float estimateFlow(float power, float measuredPressure, float gain);

// Returns the new gain: moves toward currentGain * meanCupFlow / meanEstimate,
// limited to +/-10% of currentGain and clamped to limits. Unchanged if inputs are unusable.
float updateGain(float meanEstimate, float meanCupFlow, float currentGain, const GainLimits& limits);

// True when the steady portion lasted >= 10 s and no scale gap exceeded 1 s.
bool calibrationEligible(unsigned steadyDurationMs, unsigned maxScaleGapMs);

float defaultGain();
float defaultDripLag();

}  // namespace espresso
