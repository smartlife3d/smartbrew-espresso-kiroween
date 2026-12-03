#include "control_loop.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#ifndef NATIVE_TEST
#include <Arduino.h>
#include <esp_task_wdt.h>
#endif
namespace espresso {
namespace {
constexpr size_t kMaxWeightWindow = 64;
float safeDtSeconds(bool have, uint32_t last, uint32_t now) {
    if (!have) return kControlTickMs / 1000.0f;
    const uint32_t ms = static_cast<uint32_t>(now - last);
    if (ms == 0) return kControlTickMs / 1000.0f;
    return std::min<uint32_t>(ms, 50u) / 1000.0f;  // a stalled tick must not blow up the PID
}
}  // namespace

ControlLoop::ControlLoop(const ControlDeps& deps, const ControlLoopConfig& cfg)
    : d_(deps), cfg_(cfg), output_(cfg.control, cfg.pressurePid, cfg.flowPid) {
    profile_ = builtinDefaultProfile();
    weightWindow_.reserve(kMaxWeightWindow);
}

void ControlLoop::loadProfileAndParameters() {
    Profile p;
    profileLoadFailed_ = !d_.store.loadActive(p);  // p is the built-in default on failure (Req 3.4)
    profile_ = p;
    dripLag_ = d_.store.loadDripLag();
    gain_ = d_.store.loadGain();
    output_.setGain(gain_);
}

void ControlLoop::begin(uint32_t nowMs) {
    d_.pump.begin();  // disarmed (Req 9.8)
    d_.pump.setPower(0.0f);
    d_.relay.openNow();
    loadProfileAndParameters();
    state_ = ShotPhase::Idle;
    haveLastTick_ = false;
    lastTickMs_ = nowMs;
    publish(nowMs);
}

bool ControlLoop::scaleUsable(uint32_t nowMs) const {
    return scaleSnap_.connected && scaleSnap_.timestampMs != 0 &&
           static_cast<uint32_t>(nowMs - scaleSnap_.timestampMs) <= kScaleStaleMs;
}

void ControlLoop::readSensors(uint32_t nowMs) {
    scaleSnap_ = d_.scale.snapshot();
    sensors_.timestampMs = nowMs;
    sensors_.pressureBar = d_.pressure.readBar();
    sensors_.pressureInValidRange = d_.pressure.inValidElectricalRange();
    sensors_.scaleConnected = scaleUsable(nowMs);
    sensors_.weightGrams = scaleSnap_.grams;
    sensors_.lineFrequencyHz = d_.pump.lineFrequencyHz();
    const uint32_t us = d_.pump.usSinceLastZeroCross();
    sensors_.msSinceZeroCross = (us == UINT32_MAX) ? UINT32_MAX : us / 1000u;
    sensors_.pumpPercent = output_.lastOutput();
    sensors_.flowEstimateMlS = estimateFlow(sensors_.pumpPercent, sensors_.pressureBar, gain_);
}

void ControlLoop::tick(uint32_t nowMs) {
    dt_ = safeDtSeconds(haveLastTick_, lastTickMs_, nowMs);
    haveLastTick_ = true;
    lastTickMs_ = nowMs;

    d_.relay.tick(nowMs);
    readSensors(nowMs);

    // 1. Safety checks come first, on every tick, with no client input (Req 9.10).
    SafetyShotInfo info;
    info.shotActive = (state_ == ShotPhase::Running);
    info.armed = d_.pump.isArmed();
    info.shotElapsedMs = info.shotActive ? static_cast<uint32_t>(nowMs - shotStartMs_) : 0;
    const SafetyResult safety = runSafetyChecks(safetyMonitor_, sensors_, info, cfg_.safety);
    if (safety.tripped) {
        if (safety.latch) faults_.latch(safety.fault);
        if (state_ == ShotPhase::Running) {
            if (safety.fault == FaultCode::MaxShotTime) {
                endShot(nowMs, ShotEndReason::MaxTime, FaultCode::None, true);
            } else {
                endShot(nowMs, ShotEndReason::Fault, safety.fault, true);
            }
        } else {
            d_.pump.setPower(0.0f);
            d_.pump.disarm();
            if (state_ == ShotPhase::Preparing) state_ = ShotPhase::Idle;
        }
    }

    // 2. Drain the command slot.
    const CommandType cmd = commands_.take();
    if (cmd != CommandType::None) handleCommand(cmd, nowMs);

    // 3. State machine.
    switch (state_) {
        case ShotPhase::Preparing:
            runPreparing(nowMs);
            break;
        case ShotPhase::Running:
            runShot(nowMs);
            break;
        case ShotPhase::Settling:
            runSettling(nowMs);
            break;
        case ShotPhase::Idle:
        default:
            // Disarmed outside a shot. Keep the output at zero; the driver ignores it while disarmed.
            break;
    }

    // 4. Publish for the Network task.
    publish(nowMs);
}

void ControlLoop::handleCommand(CommandType cmd, uint32_t nowMs) {
    switch (cmd) {
        case CommandType::StartShot:
            requestStart(nowMs);
            break;
        case CommandType::StopShot:
            if (state_ == ShotPhase::Running) {
                endShot(nowMs, ShotEndReason::UserStop, FaultCode::None, true);
            } else if (state_ == ShotPhase::Preparing) {
                state_ = ShotPhase::Idle;
            }
            break;
        case CommandType::Tare:
            if (state_ == ShotPhase::Idle) d_.scale.tare();
            break;
        case CommandType::ClearFault:
            faults_.requestClear();
            break;
        case CommandType::ResetCalibration:
            if (state_ == ShotPhase::Idle) {  // Req 7.7
                gain_ = defaultGain();
                dripLag_ = defaultDripLag();
                output_.setGain(gain_);
                d_.store.saveGain(gain_);
                d_.store.saveDripLag(dripLag_);
            }
            break;
        case CommandType::ReloadProfile:
            if (state_ == ShotPhase::Idle) {
                Profile p;
                profileLoadFailed_ = !d_.store.loadActive(p);
                profile_ = p;
            }
            break;
        case CommandType::None:
        default:
            break;
    }
}

void ControlLoop::requestStart(uint32_t nowMs) {
    prebrewFailedItem_ = PrebrewItem::None;
    if (state_ != ShotPhase::Idle) {
        lastRejection_ = StartRejection::Busy;
        return;
    }
    if (faults_.state() == FaultState::Latched) {  // Req 9.6
        lastRejection_ = StartRejection::FaultLatched;
        return;
    }
    if (!validate(profile_).ok) {
        lastRejection_ = StartRejection::InvalidProfile;
        return;
    }
    lastRejection_ = StartRejection::None;
    tareIssued_ = false;
    if (profile_.targetYieldGrams > 0.0f) {  // Req 8.5
        tareStartMs_ = nowMs;
        tareIssued_ = d_.scale.tare();
        if (!tareIssued_) {
            lastRejection_ = StartRejection::PrebrewFailed;
            prebrewFailedItem_ = d_.scale.snapshot().connected ? PrebrewItem::Tare
                                                               : PrebrewItem::ScaleConnected;
            return;
        }
    }
    state_ = ShotPhase::Preparing;
    runPreparing(nowMs);
}

void ControlLoop::runPreparing(uint32_t nowMs) {
    const bool needTare = profile_.targetYieldGrams > 0.0f;
    const uint32_t tareElapsed = needTare ? static_cast<uint32_t>(nowMs - tareStartMs_) : 0;
    if (needTare) {
        // A sample from before the tare request says nothing about the tared weight.
        const bool fresh = static_cast<int32_t>(scaleSnap_.timestampMs - tareStartMs_) >= 0 &&
                           scaleSnap_.timestampMs != 0;
        if (scaleUsable(nowMs) && !fresh) {
            if (tareElapsed <= cfg_.prebrew.tareTimeoutMs) return;  // still waiting
            lastRejection_ = StartRejection::PrebrewFailed;
            prebrewFailedItem_ = PrebrewItem::Tare;  // Req 8.7
            state_ = ShotPhase::Idle;
            return;
        }
    }
    const PrebrewResult r = runPrebrewCheck(sensors_, profile_, tareElapsed, cfg_.prebrew);
    if (r.tarePending) return;
    if (!r.passed) {
        faults_.evaluateShotRequest(false);
        lastRejection_ = StartRejection::PrebrewFailed;
        prebrewFailedItem_ = r.failed;  // Req 8.6
        state_ = ShotPhase::Idle;
        return;
    }
    if (!faults_.evaluateShotRequest(true)) {  // Req 9.6, 9.7
        lastRejection_ = StartRejection::FaultLatched;
        state_ = ShotPhase::Idle;
        return;
    }
    startShot(nowMs);
}

void ControlLoop::startShot(uint32_t nowMs) {
    output_.reset();
    output_.setGain(gain_);
    // Pre-brew check has passed: arm, then close the relay (Req 8.1, 1.1).
    d_.pump.arm();
    d_.relay.pulse(nowMs, cfg_.buttonPulseMs);

    state_ = ShotPhase::Running;
    shotStartMs_ = nowMs;
    phaseStartMs_ = nowMs;
    phaseIndex_ = 0;
    scaleLostInShot_ = !scaleUsable(nowMs);
    buttonTicks_ = 0;
    prevButton_ = d_.relay.buttonPressed();
    lastSampleMs_ = nowMs - kSampleIntervalMs;  // first sample on the first running tick
    weightAtCutoff_ = 0.0f;
    flowAtCutoff_ = 0.0f;
    weightWindow_.clear();
    lastWeightTs_ = 0;
    cupFlow_ = 0.0f;
    steadyActive_ = false;
    steadyMaxGapMs_ = 0;
    steadyEstimateSum_ = steadyCupSum_ = 0.0;
    steadyCount_ = 0;

    record_ = ShotRecord{};
    record_.id = "shot-" + std::to_string(nowMs);
    record_.profileId = profile_.id;
    record_.profileName = profile_.name;
    record_.startedAtMs = nowMs;
    record_.samples.reserve(kMaxShotSamples);
}

void ControlLoop::trackWeight(uint32_t nowMs) {
    if (!scaleUsable(nowMs)) scaleLostInShot_ = true;  // Req 6.7: never re-enabled in this shot
    if (scaleLostInShot_) return;
    if (scaleSnap_.timestampMs != lastWeightTs_) {
        lastWeightTs_ = scaleSnap_.timestampMs;
        if (weightWindow_.size() == kMaxWeightWindow) weightWindow_.erase(weightWindow_.begin());
        weightWindow_.push_back({scaleSnap_.timestampMs, scaleSnap_.grams});
        cupFlow_ = cupFlowRate(weightWindow_.data(), weightWindow_.size(), cfg_.cupFlowWindowMs);
        if (!steadyActive_ && scaleSnap_.grams >= kSteadyStartGrams) {  // Req 7.2
            steadyActive_ = true;
            steadyStartMs_ = scaleSnap_.timestampMs;
            steadyLastSampleMs_ = scaleSnap_.timestampMs;
        } else if (steadyActive_) {
            const uint32_t gap = static_cast<uint32_t>(scaleSnap_.timestampMs - steadyLastSampleMs_);
            steadyMaxGapMs_ = std::max(steadyMaxGapMs_, gap);
            steadyLastSampleMs_ = scaleSnap_.timestampMs;
        }
    }
    if (steadyActive_) {
        steadyEstimateSum_ += sensors_.flowEstimateMlS;
        steadyCupSum_ += cupFlow_;
        ++steadyCount_;
    }
}

void ControlLoop::runShot(uint32_t nowMs) {
    const uint32_t elapsed = static_cast<uint32_t>(nowMs - shotStartMs_);
    trackWeight(nowMs);

    // Physical brew button ends the shot (Req 1.4). Ignored while our own relay pulse is closed,
    // and until the button has been seen released, so the pulse itself cannot end the shot.
    const bool pressed = d_.relay.buttonPressed();
    if (d_.relay.isClosed()) {
        prevButton_ = prevButton_ || pressed;  // a press seen during our pulse must be released first
        buttonTicks_ = 0;
    } else if (!pressed) {
        prevButton_ = false;
        buttonTicks_ = 0;
    } else if (!prevButton_) {
        if (++buttonTicks_ >= std::max<uint32_t>(1, cfg_.buttonDebounceTicks)) {
            // The user already pressed the machine's own button: do not pulse the relay again.
            endShot(nowMs, ShotEndReason::ButtonPress, FaultCode::None, false);
            return;
        }
    }

    // Weight-based decisions use NaN when the scale is lost: every comparison is false.
    SensorSnapshot trig = sensors_;
    if (scaleLostInShot_) trig.weightGrams = std::numeric_limits<float>::quiet_NaN();

    const uint32_t msIntoPhase = static_cast<uint32_t>(nowMs - phaseStartMs_);
    const PhaseTarget target = currentTarget(profile_, phaseIndex_, msIntoPhase);
    const float out = output_.tick(target, sensors_, dt_);
    d_.pump.setPower(out);  // also the driver's heartbeat (Req 9.9)

    if (static_cast<uint32_t>(nowMs - lastSampleMs_) >= kSampleIntervalMs &&
        record_.samples.size() < kMaxShotSamples) {
        lastSampleMs_ = nowMs;
        ShotSample s;
        s.tMs = elapsed;
        s.pressureBar = sensors_.pressureBar;
        s.flowMlS = sensors_.flowEstimateMlS;
        s.weightG = scaleLostInShot_ ? 0.0f : scaleSnap_.grams;
        s.pumpPercent = out;
        s.phaseIndex = phaseIndex_;
        record_.samples.push_back(s);
    }

    // Predictive cutoff (Req 6.2, 6.8). Never without a target yield or after scale loss.
    if (profile_.targetYieldGrams > 0.0f && !scaleLostInShot_) {
        const float lag =
            profile_.dripLagOverrideSeconds >= 0.0f ? profile_.dripLagOverrideSeconds : dripLag_;
        if (shouldCutoff(scaleSnap_.grams, cupFlow_, lag, profile_.targetYieldGrams)) {
            endShot(nowMs, ShotEndReason::PredictiveCutoff, FaultCode::None, true);
            return;
        }
    }

    switch (evaluatePhase(profile_, phaseIndex_, trig, msIntoPhase)) {
        case PhaseStep::NextPhase:
            ++phaseIndex_;
            phaseStartMs_ = nowMs;
            output_.onPhaseChange();
            break;
        case PhaseStep::EndShot:
            endShot(nowMs, ShotEndReason::ExitTrigger, FaultCode::None, true);
            break;
        case PhaseStep::Continue:
        default:
            break;
    }
}

void ControlLoop::endShot(uint32_t nowMs, ShotEndReason reason, FaultCode fault, bool pulseRelay) {
    // Pump output goes to zero and the driver is disarmed in the same tick (Req 9.5).
    d_.pump.setPower(0.0f);
    d_.pump.disarm();
    output_.reset();
    if (pulseRelay) d_.relay.pulse(nowMs, cfg_.buttonPulseMs);  // Req 1.2

    weightAtCutoff_ = scaleLostInShot_ ? 0.0f : scaleSnap_.grams;
    flowAtCutoff_ = cupFlow_;
    record_.durationMs = static_cast<uint32_t>(nowMs - shotStartMs_);
    record_.endReason = reason;
    record_.faultCode = (reason == ShotEndReason::Fault) ? fault : FaultCode::None;
    record_.hadWeightData = !scaleLostInShot_;
    lastEndReason_ = reason;
    settleStartMs_ = nowMs;

    if (record_.hadWeightData && scaleUsable(nowMs)) {
        settler_.begin(nowMs);
        settler_.update(nowMs, scaleSnap_.grams);
        lastSettleFeedMs_ = nowMs;
        state_ = ShotPhase::Settling;
    } else {
        record_.hadWeightData = false;
        finishRecord(nowMs, false);
    }
}

void ControlLoop::runSettling(uint32_t nowMs) {
    if (!scaleUsable(nowMs)) {  // scale lost while settling: no trustworthy Final_Yield
        record_.hadWeightData = false;
        finishRecord(nowMs, false);
        return;
    }
    if (static_cast<uint32_t>(nowMs - lastSettleFeedMs_) < kSampleIntervalMs) return;
    lastSettleFeedMs_ = nowMs;
    if (settler_.update(nowMs, scaleSnap_.grams)) {
        record_.finalYieldGrams = settler_.finalYield();
        if (record_.endReason != ShotEndReason::Fault) learn(record_.finalYieldGrams);
        finishRecord(nowMs, true);
    }
}

void ControlLoop::learn(float finalYield) {
    // Drip_Lag (Req 6.5)
    const float newLag = updateDripLag(dripLag_, finalYield, weightAtCutoff_, flowAtCutoff_,
                                       cfg_.dripLagSmoothingMax);
    if (newLag != dripLag_) {
        dripLag_ = newLag;
        d_.store.saveDripLag(dripLag_);
    }
    // Pump_Model gain (Req 7.2-7.6)
    if (steadyActive_ && steadyCount_ > 0) {
        const uint32_t endGap = static_cast<uint32_t>(settleStartMs_ - steadyLastSampleMs_);
        const uint32_t maxGap = std::max(steadyMaxGapMs_, endGap);
        const uint32_t duration = static_cast<uint32_t>(settleStartMs_ - steadyStartMs_);
        if (calibrationEligible(duration, maxGap)) {
            const float meanEst = static_cast<float>(steadyEstimateSum_ / steadyCount_);
            const float meanCup = static_cast<float>(steadyCupSum_ / steadyCount_);
            const float g = updateGain(meanEst, meanCup, gain_, cfg_.gainLimits);
            if (g != gain_) {
                gain_ = g;
                output_.setGain(gain_);
                d_.store.saveGain(gain_);
            }
        }
    }
}

void ControlLoop::finishRecord(uint32_t, bool) {
    if (!record_.hadWeightData) record_.finalYieldGrams = 0.0f;
    // Persisted regardless of any client state (Req 12.3).
    lastRecordPersisted_ = d_.store.appendShotRecord(record_);
    lastFinalYield_ = record_.finalYieldGrams;
    ++shotsCompleted_;
    record_ = ShotRecord{};
    state_ = ShotPhase::Idle;
}

void ControlLoop::publish(uint32_t nowMs) {
    std::unique_lock<std::mutex> lock(snapMutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;  // never wait for the Network task
    ControlSnapshot& s = published_;
    s.sequence = ++publishSeq_;
    s.timestampMs = nowMs;
    s.state = state_;
    s.phaseIndex = phaseIndex_;
    s.elapsedMs = (state_ == ShotPhase::Running) ? static_cast<uint32_t>(nowMs - shotStartMs_) : 0;
    s.pressureBar = sensors_.pressureBar;
    s.flowEstimateMlS = sensors_.flowEstimateMlS;
    s.weightGrams = scaleSnap_.grams;
    s.pumpPercent = output_.lastOutput();
    s.scaleConnected = sensors_.scaleConnected;
    s.armed = d_.pump.isArmed();
    s.faultState = faults_.state();
    s.faultCode = faults_.code();
    s.lastRejection = lastRejection_;
    s.prebrewFailedItem = prebrewFailedItem_;
    s.profileLoadFailed = profileLoadFailed_;
    s.shotsCompleted = shotsCompleted_;
    s.lastRecordPersisted = lastRecordPersisted_;
    s.lastEndReason = lastEndReason_;
    s.finalYieldGrams = lastFinalYield_;
    s.dripLagSeconds = dripLag_;
    s.pumpGain = gain_;
    std::strncpy(s.profileId, profile_.id.c_str(), kMaxProfileIdLength);
    s.profileId[kMaxProfileIdLength] = '\0';
}

ControlSnapshot ControlLoop::latestSnapshot() const {
    std::lock_guard<std::mutex> lock(snapMutex_);
    return published_;
}

#ifndef NATIVE_TEST
namespace {
void controlTaskMain(void* arg) {
    ControlLoop* loop = static_cast<ControlLoop*>(arg);
    esp_task_wdt_add(nullptr);
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        esp_task_wdt_reset();
        loop->tick(millis());
        vTaskDelayUntil(&last, pdMS_TO_TICKS(kControlTickMs));
    }
}
}  // namespace

bool startControlLoopTask(ControlLoop& loop) {
    loop.begin(millis());
    return xTaskCreatePinnedToCore(controlTaskMain, "control", 8192, &loop,
                                   configMAX_PRIORITIES - 1, nullptr, 1) == pdPASS;
}
#endif
}  // namespace espresso
