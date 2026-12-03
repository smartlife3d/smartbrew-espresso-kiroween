// Per-tick pump output computation. Pure C++, no Arduino includes.
//   Pressure / Flow phases: PID correction + Feed_Forward from the pump model (Req 5.2, 5.3)
//   Power phases:           raw target power, no PID correction (Req 5.4)
//   Pause phases:           zero
// The raw value is clamped to 0..100 percent (Req 5.8) and the change from the previous
// tick's output is limited to a per-tick step limit, including across phase transitions (Req 5.7).
#pragma once

#include "pid.h"
#include "profile.h"
#include "pump_model.h"
#include "types.h"

namespace espresso {

constexpr float kDefaultMaxStepPercent = 5.0f;

struct ControlConfig {
    float gain = kDefaultPumpGain;                  // pump model gain used for feed-forward
    float maxStepPercent = kDefaultMaxStepPercent;  // per-tick output change limit; <= 0 disables limiting
};

// Clamp to 0..100. NaN yields 0.
float clampPower(float percent);

// Moves `previous` toward `desired` by at most maxStep. maxStep <= 0 returns `desired` unchanged.
float limitStep(float previous, float desired, float maxStep);

// Feed-forward power for the target, 0 for power/pause phases.
float feedForward(const PhaseTarget& target, float measuredPressure, float gain);

// Unclamped, unlimited output for the target. `pidCorrection` is only used for Pressure/Flow.
float rawOutput(const PhaseTarget& target, float measuredPressure, float feedForwardPercent,
                float pidCorrection);

class OutputController {
public:
    OutputController() = default;
    OutputController(const ControlConfig& cfg, const PidConfig& pressurePid, const PidConfig& flowPid);

    void setConfig(const ControlConfig& cfg) { cfg_ = cfg; }
    const ControlConfig& config() const { return cfg_; }
    void setGain(float gain) { cfg_.gain = gain; }

    // Call when a phase changes (resets PID history) or a shot starts. Output history is kept,
    // so the step limit still applies across the transition.
    void onPhaseChange();

    // Call at shot start/end: clears PID state and sets the output history to zero.
    void reset();

    // Computes the pump output for one tick. dtSeconds is the tick period.
    // Returns a value in [0, 100] that differs from the previous return by at most maxStepPercent.
    float tick(const PhaseTarget& target, const SensorSnapshot& snapshot, float dtSeconds);

    float lastOutput() const { return lastOutput_; }

private:
    ControlConfig cfg_{};
    Pid pressurePid_{};
    Pid flowPid_{};
    float lastOutput_ = 0.0f;
};

}  // namespace espresso
