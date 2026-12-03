#include "control_math.h"

#include <cmath>

namespace espresso {

float clampPower(float percent) {
    if (std::isnan(percent)) return 0.0f;
    if (percent < 0.0f) return 0.0f;
    if (percent > 100.0f) return 100.0f;
    return percent;
}

float limitStep(float previous, float desired, float maxStep) {
    if (!(maxStep > 0.0f)) return desired;
    float delta = desired - previous;
    if (delta > maxStep) return previous + maxStep;
    if (delta < -maxStep) return previous - maxStep;
    return desired;
}

float feedForward(const PhaseTarget& target, float measuredPressure, float gain) {
    switch (target.type) {
        case PhaseType::Pressure: return powerForPressure(target.value);
        case PhaseType::Flow: return powerForFlow(target.value, measuredPressure, gain);
        default: return 0.0f;
    }
}

float rawOutput(const PhaseTarget& target, float measuredPressure, float feedForwardPercent,
                float pidCorrection) {
    (void)measuredPressure;
    switch (target.type) {
        case PhaseType::Pressure:
        case PhaseType::Flow: return feedForwardPercent + pidCorrection;
        case PhaseType::Power: return target.value;
        case PhaseType::Pause:
        default: return 0.0f;
    }
}

OutputController::OutputController(const ControlConfig& cfg, const PidConfig& pressurePid,
                                   const PidConfig& flowPid)
    : cfg_(cfg), pressurePid_(pressurePid), flowPid_(flowPid) {}

void OutputController::onPhaseChange() {
    pressurePid_.reset();
    flowPid_.reset();
}

void OutputController::reset() {
    onPhaseChange();
    lastOutput_ = 0.0f;
}

float OutputController::tick(const PhaseTarget& target, const SensorSnapshot& snapshot,
                             float dtSeconds) {
    float pidCorrection = 0.0f;
    if (target.type == PhaseType::Pressure) {
        pidCorrection = pressurePid_.update(target.value, snapshot.pressureBar, dtSeconds);
    } else if (target.type == PhaseType::Flow) {
        pidCorrection = flowPid_.update(target.value, snapshot.flowEstimateMlS, dtSeconds);
    }
    float ff = feedForward(target, snapshot.pressureBar, cfg_.gain);
    float desired = clampPower(rawOutput(target, snapshot.pressureBar, ff, pidCorrection));
    lastOutput_ = clampPower(limitStep(lastOutput_, desired, cfg_.maxStepPercent));
    return lastOutput_;
}

}  // namespace espresso
