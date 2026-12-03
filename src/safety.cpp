#include "safety.h"

namespace espresso {

namespace {

// Tracks how long `condition` has held. Returns true once it has held for more than limitMs.
bool heldLongerThan(bool condition, bool& active, uint32_t& sinceMs, uint32_t nowMs,
                    uint32_t limitMs) {
    if (!condition) {
        active = false;
        return false;
    }
    if (!active) {
        active = true;
        sinceMs = nowMs;
    }
    return static_cast<uint32_t>(nowMs - sinceMs) > limitMs;
}

}  // namespace

SafetyResult runSafetyChecks(SafetyMonitor& monitor, const SensorSnapshot& snap,
                             const SafetyShotInfo& shot, const SafetyConfig& cfg) {
    const uint32_t now = snap.timestampMs;

    // Update both timers every tick so they stay accurate regardless of priority.
    const bool overPressure =
        heldLongerThan(snap.pressureBar > cfg.overPressureBar, monitor.overPressureActive,
                       monitor.overPressureSinceMs, now, cfg.overPressureMs);
    const bool rangeFault =
        heldLongerThan(!snap.pressureInValidRange, monitor.rangeFaultActive,
                       monitor.rangeFaultSinceMs, now, cfg.rangeFaultMs);
    const bool zeroCrossLost = shot.armed && snap.msSinceZeroCross > cfg.zeroCrossSilenceMs;
    const bool maxTime = shot.shotActive && shot.shotElapsedMs > cfg.maxShotMs;

    SafetyResult r;
    if (overPressure) {
        r = {FaultCode::OverPressure, true, true};
    } else if (rangeFault) {
        r = {FaultCode::SensorOutOfRange, true, true};
    } else if (zeroCrossLost) {
        r = {FaultCode::ZeroCrossLost, true, true};
    } else if (maxTime) {
        r = {FaultCode::MaxShotTime, true, false};  // Req 9.4: end the Shot, no latch
    }
    return r;
}

void FaultStateMachine::latch(FaultCode code) {
    if (code == FaultCode::None) return;
    state_ = FaultState::Latched;
    code_ = code;
}

void FaultStateMachine::requestClear() {
    if (state_ == FaultState::Latched) state_ = FaultState::ClearedPendingRecheck;
}

bool FaultStateMachine::evaluateShotRequest(bool prebrewPassed) {
    switch (state_) {
        case FaultState::None:
            return prebrewPassed;
        case FaultState::ClearedPendingRecheck:
            if (prebrewPassed) {
                state_ = FaultState::None;
                code_ = FaultCode::None;
                return true;
            }
            return false;
        case FaultState::Latched:
        default:
            return false;
    }
}

}  // namespace espresso
