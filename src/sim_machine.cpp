#include "sim_machine.h"

#include <algorithm>
#include <cmath>

#include "profile.h"

namespace espresso {

namespace {
constexpr uint32_t kSubStepMs = 5;
constexpr uint32_t kMaxCatchUpMs = 1000;    // after a long gap, don't integrate seconds of history
constexpr uint32_t kNewPuckIdleMs = 15000;  // arming after this much idle time = a new shot
}  // namespace

void SimMachine::setArmed(bool armed) {
    if (armed && !armed_ && static_cast<uint32_t>(lastMs_ - disarmedAtMs_) >= kNewPuckIdleMs)
        newPuck();
    if (!armed && armed_) disarmedAtMs_ = lastMs_;
    armed_ = armed;
    if (!armed) power_ = 0.0f;
}

void SimMachine::newPuck() {
    puckWaterMl_ = 0.0f;
    dripMl_ = 0.0f;
}

void SimMachine::advance(uint32_t nowMs) {
    if (!started_) {
        started_ = true;
        lastMs_ = nowMs;
        disarmedAtMs_ = nowMs - kNewPuckIdleMs;
        return;
    }
    uint32_t elapsed = static_cast<uint32_t>(nowMs - lastMs_);
    if (elapsed > kMaxCatchUpMs) elapsed = kMaxCatchUpMs;
    while (elapsed > 0) {
        const uint32_t ms = std::min(elapsed, kSubStepMs);
        step(ms / 1000.0f);
        elapsed -= ms;
    }
    lastMs_ = nowMs;
}

void SimMachine::step(float dt) {
    const float power = armed_ ? std::clamp(power_, 0.0f, 100.0f) : 0.0f;
    const float pumpFlow =
        std::max(0.0f, p_.pumpGain * power * (1.0f - pressure_ / p_.pumpMaxBar));

    // Puck resistance: dry -> saturated over the absorbed volume, then slow erosion.
    const float wet = std::clamp(puckWaterMl_ / p_.absorbedMl, 0.0f, 1.0f);
    const float eroded =
        std::clamp((puckWaterMl_ - p_.absorbedMl) / p_.erosionMl, 0.0f, 1.0f) * p_.puckErosion;
    const float r = (p_.puckDryResistance + (p_.puckResistance - p_.puckDryResistance) * wet) *
                    (1.0f - eroded);
    puckFlow_ = std::max(0.0f, pressure_) / r;

    pressure_ += (pumpFlow - puckFlow_) / p_.complianceMlPerBar * dt;
    pressure_ = std::clamp(pressure_, 0.0f, p_.pumpMaxBar);

    puckWaterMl_ += puckFlow_ * dt;
    // Only water beyond what the puck retains reaches the cup.
    const float outflow = (puckWaterMl_ > p_.absorbedMl) ? puckFlow_ : 0.0f;
    dripMl_ += (outflow - dripMl_) * std::min(1.0f, dt / p_.dripTauS);
    cupGrams_ += dripMl_ * dt;  // 1 ml of coffee is roughly 1 g
}

float SimMachine::noise(float amplitude) {
    rng_ = rng_ * 1664525u + 1013904223u;  // LCG, deterministic
    const float u = static_cast<float>(rng_ >> 8) / static_cast<float>(1u << 24);  // [0,1)
    return (u * 2.0f - 1.0f) * amplitude;
}

float SimMachine::noisyPressure() { return std::max(0.0f, pressure_ + noise(p_.noiseBar)); }

float SimMachine::noisyGrams() {
    // Quantise like a real scale (0.1 g).
    return std::round((cupGrams() + noise(p_.noiseGrams)) * 10.0f) / 10.0f;
}

void SimPumpDriver::setPower(float percent) {
    m_.advance(clock_());
    m_.setPower(pump_driver::clampPower(percent));
}

void SimPumpDriver::arm() {
    m_.advance(clock_());
    m_.setArmed(true);
}

ScaleSnapshot SimScale::snapshot() const {
    m_.advance(clock_());
    ScaleSnapshot s;
    s.connected = true;
    s.grams = m_.noisyGrams();
    s.timestampMs = m_.lastAdvanceMs() == 0 ? 1 : m_.lastAdvanceMs();
    return s;
}

Profile simDemoProfile() {
    Profile p;
    p.id = "sim-demo";
    p.name = "Demo 1:2 (36 g)";
    p.targetYieldGrams = 36.0f;
    p.dripLagOverrideSeconds = -1.0f;

    auto timeExit = [](float ms) {
        ExitTrigger t;
        t.type = TriggerType::Time;
        t.comparison = Comparison::GreaterEqual;
        t.value = ms;
        return t;
    };
    auto pressureExit = [](float bar) {
        ExitTrigger t;
        t.type = TriggerType::Pressure;
        t.comparison = Comparison::GreaterEqual;
        t.value = bar;
        return t;
    };

    Phase pre;
    pre.name = "Pre-infusion";
    pre.type = PhaseType::Pressure;
    pre.targetStart = 3.0f;
    pre.targetEnd = 3.0f;
    pre.rampShape = RampShape::EaseOut;
    pre.rampDurationMs = 1500;
    pre.exitTriggers.push_back(timeExit(7000));

    Phase ramp;
    ramp.name = "Ramp";
    ramp.type = PhaseType::Pressure;
    ramp.targetStart = 3.0f;
    ramp.targetEnd = 9.0f;
    ramp.rampShape = RampShape::EaseInOut;
    ramp.rampDurationMs = 3000;
    ramp.exitTriggers.push_back(timeExit(4000));
    ramp.exitTriggers.push_back(pressureExit(8.8f));

    Phase ext;
    ext.name = "Extraction";
    ext.type = PhaseType::Pressure;
    ext.targetStart = 9.0f;
    ext.targetEnd = 6.0f;
    ext.rampShape = RampShape::Linear;
    ext.rampDurationMs = 20000;

    p.phases = {pre, ramp, ext};
    return p;
}

}  // namespace espresso
