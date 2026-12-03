#pragma once

// Runtime safety supervisor. Pure logic, no hardware access.
// Requirements 9.1-9.4 (cut-offs), 9.6-9.7 (fault latch and clear).
//
// The Control_Loop calls runSafetyChecks() first on every tick. On a trip it
// must disarm the pump, end the Shot and, when `latch` is set, call
// FaultStateMachine::latch().

#include <cstdint>

#include "types.h"

namespace espresso {

struct SafetyConfig {
    float overPressureBar = 12.0f;
    uint32_t overPressureMs = 50;       // fault when exceeded for MORE than this
    uint32_t rangeFaultMs = 100;        // sensor outside electrical range for MORE than this
    uint32_t zeroCrossSilenceMs = 50;   // no zero-cross for MORE than this while armed
    uint32_t maxShotMs = 90000;         // Shot running MORE than this ends
};

// Per-tick shot information needed by the checks.
struct SafetyShotInfo {
    bool shotActive = false;
    bool armed = false;
    uint32_t shotElapsedMs = 0;
};

// Persistent timers for conditions that must hold for a duration.
struct SafetyMonitor {
    bool overPressureActive = false;
    uint32_t overPressureSinceMs = 0;
    bool rangeFaultActive = false;
    uint32_t rangeFaultSinceMs = 0;

    void reset() { *this = SafetyMonitor{}; }
};

struct SafetyResult {
    FaultCode fault = FaultCode::None;
    bool tripped = false;   // disarm the pump and end the Shot
    bool latch = false;     // also latch the fault (false for MaxShotTime, Req 9.4)
};

// Evaluates all cut-offs for this tick. Priority when several trip at once:
// OverPressure, SensorOutOfRange, ZeroCrossLost, MaxShotTime.
SafetyResult runSafetyChecks(SafetyMonitor& monitor, const SensorSnapshot& snap,
                             const SafetyShotInfo& shot, const SafetyConfig& cfg = SafetyConfig{});

enum class FaultState : uint8_t { None, Latched, ClearedPendingRecheck };

// none -> latched -> cleared-pending-recheck -> none. RAM only.
class FaultStateMachine {
public:
    FaultState state() const { return state_; }
    FaultCode code() const { return code_; }

    // Latches a fault from any state. Ignores FaultCode::None.
    void latch(FaultCode code);

    // User clear request. Latched -> ClearedPendingRecheck; otherwise no effect.
    void requestClear();

    // Called when a Shot is requested with the result of the Pre-brew_Check.
    // Returns true when the Shot may start (Req 9.6, 9.7). In ClearedPendingRecheck a
    // passing check returns to None; a failing check keeps the state.
    bool evaluateShotRequest(bool prebrewPassed);

    // True while pump must stay disarmed and shots refused.
    bool blocksShots() const { return state_ != FaultState::None; }

private:
    FaultState state_ = FaultState::None;
    FaultCode code_ = FaultCode::None;
};

}  // namespace espresso
