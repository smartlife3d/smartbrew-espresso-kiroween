// Control_Loop: per-tick orchestration of sensors, safety, the shot state machine, learning and
// Shot_Record persistence (Requirements 1, 5, 6, 7, 8.1, 9, 12, 13.6).
//
// The tick logic (ControlLoop::tick) is plain C++ and talks to hardware only through the abstract
// interfaces (IPumpDriver, PressureSensor, Scale, ProfileStore) and ButtonRelay, so host tests can
// drive it with fakes and an explicit clock. The 100 Hz FreeRTOS task wrapper is firmware only.
//
// Threading: tick() runs on the Control_Loop task only. The Network task talks to it through
//   - CommandSlot::post()        (single-slot, lock-free; drained once per tick)
//   - ControlLoop::latestSnapshot() (copy of the last published state)
// Neither call can block the control task: the command slot is an atomic, and publishing uses
// try_lock so a slow reader only costs a skipped publish. Nothing here depends on a client.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "button_relay.h"
#include "control_math.h"
#include "predictive_cutoff.h"
#include "prebrew_check.h"
#include "pressure_sensor.h"
#include "profile.h"
#include "profile_store.h"
#include "pump_driver.h"
#include "pump_model.h"
#include "safety.h"
#include "scale_ble.h"
#include "types.h"
namespace espresso {
constexpr uint32_t kControlTickMs = 10;  // Req 5.1
constexpr uint32_t kScaleStaleMs = 2000;  // newer sample required for weight-based decisions
constexpr uint32_t kSampleIntervalMs = 100;  // Shot_Record decimation (10 Hz)
constexpr size_t kMaxShotSamples = 1200;
constexpr float kSteadyStartGrams = 2.0f;  // Req 7.2

enum class CommandType : uint8_t {
    None = 0,
    StartShot,
    StopShot,
    Tare,
    ClearFault,
    ResetCalibration,
    ReloadProfile,  // re-read the active Profile from the store (idle only)
};

// Single-slot mailbox from the Network task. post() fails (returns false) while a previous
// command is still waiting; the Network task reports "busy" to the client.
class CommandSlot {
public:
    bool post(CommandType cmd) {
        uint8_t expected = static_cast<uint8_t>(CommandType::None);
        return slot_.compare_exchange_strong(expected, static_cast<uint8_t>(cmd));
    }
    // Control_Loop only.
    CommandType take() {
        return static_cast<CommandType>(slot_.exchange(static_cast<uint8_t>(CommandType::None)));
    }
private:
    std::atomic<uint8_t> slot_{static_cast<uint8_t>(CommandType::None)};
};

enum class ShotPhase : uint8_t { Idle, Preparing, Running, Settling };

enum class StartRejection : uint8_t {
    None,
    Busy,            // a shot is already starting, running or settling
    FaultLatched,    // Req 9.6
    InvalidProfile,  // active Profile fails validation
    PrebrewFailed,   // see ControlSnapshot::prebrewFailedItem (Req 8.6, 8.7)
};

// State published for the Network task (Req 11.4, 11.9).
struct ControlSnapshot {
    uint32_t sequence = 0;  // increments on every publish
    uint32_t timestampMs = 0;
    ShotPhase state = ShotPhase::Idle;
    int phaseIndex = 0;
    uint32_t elapsedMs = 0;  // since shot start, 0 when idle
    float pressureBar = 0.0f;
    float flowEstimateMlS = 0.0f;
    float weightGrams = 0.0f;
    float pumpPercent = 0.0f;
    bool scaleConnected = false;
    bool armed = false;
    FaultState faultState = FaultState::None;
    FaultCode faultCode = FaultCode::None;
    StartRejection lastRejection = StartRejection::None;
    PrebrewItem prebrewFailedItem = PrebrewItem::None;
    bool profileLoadFailed = false;  // active Profile failed to load, built-in default in use
    uint32_t shotsCompleted = 0;     // increments when a Shot_Record has been persisted
    bool lastRecordPersisted = true;
    ShotEndReason lastEndReason = ShotEndReason::ExitTrigger;
    float finalYieldGrams = 0.0f;  // of the last finished shot
    float dripLagSeconds = kDefaultDripLagSeconds;
    float pumpGain = kDefaultPumpGain;
    char profileId[kMaxProfileIdLength + 1] = {0};
};

struct ControlLoopConfig {
    SafetyConfig safety;
    PrebrewConfig prebrew;
    ControlConfig control;
    // Untuned defaults; tune on hardware.
    PidConfig pressurePid{4.0f, 2.0f, 0.0f, -20.0f, 20.0f};
    PidConfig flowPid{5.0f, 3.0f, 0.0f, -20.0f, 20.0f};
    GainLimits gainLimits;
    uint32_t buttonPulseMs = kDefaultButtonPulseMs;  // Req 1.1, 1.2
    uint32_t cupFlowWindowMs = 1500;                 // Req 6.3
    float dripLagSmoothingMax = kDefaultDripLagSmoothingMax;
    uint32_t buttonDebounceTicks = 2;                // Req 1.4
};

struct ControlDeps {
    IPumpDriver& pump;
    PressureSensor& pressure;
    ButtonRelay& relay;
    Scale& scale;
    ProfileStore& store;
};

class ControlLoop {
public:
    ControlLoop(const ControlDeps& deps, const ControlLoopConfig& cfg = ControlLoopConfig{});

    // Loads the active Profile, drip lag and gain; the pump stays disarmed (Req 9.8).
    void begin(uint32_t nowMs);

    // One control tick. Order: read sensors, safety checks, drain command, state machine,
    // publish snapshot. nowMs is a wrap-safe millisecond clock.
    void tick(uint32_t nowMs);

    // Network task side.
    CommandSlot& commands() { return commands_; }
    ControlSnapshot latestSnapshot() const;

    // Read-only views for tests.
    ShotPhase state() const { return state_; }
    const FaultStateMachine& faults() const { return faults_; }
    const Profile& activeProfile() const { return profile_; }
    float dripLag() const { return dripLag_; }
    float gain() const { return gain_; }

private:
    void readSensors(uint32_t nowMs);
    void handleCommand(CommandType cmd, uint32_t nowMs);
    void requestStart(uint32_t nowMs);
    void runPreparing(uint32_t nowMs);
    void startShot(uint32_t nowMs);
    void runShot(uint32_t nowMs);
    void endShot(uint32_t nowMs, ShotEndReason reason, FaultCode fault, bool pulseRelay);
    void runSettling(uint32_t nowMs);
    void finishRecord(uint32_t nowMs, bool hadWeightAtSettle);
    void learn(float finalYield);
    void loadProfileAndParameters();
    void publish(uint32_t nowMs);
    bool scaleUsable(uint32_t nowMs) const;
    void trackWeight(uint32_t nowMs);

    ControlDeps d_;
    ControlLoopConfig cfg_;
    OutputController output_;
    SafetyMonitor safetyMonitor_;
    FaultStateMachine faults_;
    CommandSlot commands_;

    Profile profile_;
    bool profileLoadFailed_ = false;
    float dripLag_ = kDefaultDripLagSeconds;
    float gain_ = kDefaultPumpGain;

    ShotPhase state_ = ShotPhase::Idle;
    SensorSnapshot sensors_;
    ScaleSnapshot scaleSnap_;
    float dt_ = kControlTickMs / 1000.0f;
    uint32_t lastTickMs_ = 0;
    bool haveLastTick_ = false;
    StartRejection lastRejection_ = StartRejection::None;
    PrebrewItem prebrewFailedItem_ = PrebrewItem::None;

    // Preparing (tare wait)
    uint32_t tareStartMs_ = 0;
    bool tareIssued_ = false;

    // Running
    uint32_t shotStartMs_ = 0;
    uint32_t phaseStartMs_ = 0;
    int phaseIndex_ = 0;
    bool scaleLostInShot_ = false;
    bool prevButton_ = false;
    uint32_t buttonTicks_ = 0;
    float weightAtCutoff_ = 0.0f;
    float flowAtCutoff_ = 0.0f;
    uint32_t lastSampleMs_ = 0;
    ShotRecord record_;
    std::vector<WeightSample> weightWindow_;
    uint32_t lastWeightTs_ = 0;
    float cupFlow_ = 0.0f;

    // Calibration (steady portion)
    bool steadyActive_ = false;
    uint32_t steadyStartMs_ = 0;
    uint32_t steadyLastSampleMs_ = 0;
    uint32_t steadyMaxGapMs_ = 0;
    double steadyEstimateSum_ = 0.0;
    double steadyCupSum_ = 0.0;
    uint32_t steadyCount_ = 0;

    // Settling
    FinalYieldSettler settler_;
    uint32_t settleStartMs_ = 0;
    uint32_t lastSettleFeedMs_ = 0;

    // Last result
    uint32_t shotsCompleted_ = 0;
    bool lastRecordPersisted_ = true;
    ShotEndReason lastEndReason_ = ShotEndReason::ExitTrigger;
    float lastFinalYield_ = 0.0f;
    float lastPumpPercent_ = 0.0f;

    mutable std::mutex snapMutex_;
    ControlSnapshot published_;
    uint32_t publishSeq_ = 0;
};

#ifndef NATIVE_TEST
// Firmware only: starts the 100 Hz task pinned to core 1 at the highest priority. It feeds the
// task watchdog every tick and uses vTaskDelayUntil for a steady 10 ms period (Req 5.1, 9.9).
bool startControlLoopTask(ControlLoop& loop);
#endif
}  // namespace espresso
