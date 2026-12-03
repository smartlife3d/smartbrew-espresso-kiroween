// Profile / Phase data model, target evaluation, exit triggers and validation.
// Pure C++, no Arduino includes.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "types.h"

namespace espresso {

constexpr int kMinPhases = 1;
constexpr int kMaxPhases = 16;

struct Phase {
    std::string name;
    PhaseType type = PhaseType::Pressure;
    // Pressure: bar. Flow: ml/s. Power: percent. Ignored for Pause.
    float targetStart = 0.0f;
    float targetEnd = 0.0f;
    RampShape rampShape = RampShape::Linear;
    uint32_t rampDurationMs = 0;
    std::vector<ExitTrigger> exitTriggers;
};

struct Profile {
    std::string id;
    std::string name;
    // <= 0 means no target yield (no predictive cutoff).
    float targetYieldGrams = 0.0f;
    // Negative means no override.
    float dripLagOverrideSeconds = -1.0f;
    std::vector<Phase> phases;
};

// Allowed target range per Phase_Type (inclusive). Pause has no limits.
struct TargetLimits {
    float pressureMinBar = 0.0f;
    float pressureMaxBar = 12.0f;
    float flowMinMlS = 0.0f;
    float flowMaxMlS = 10.0f;
    float powerMinPercent = 0.0f;
    float powerMaxPercent = 100.0f;
};

// Target for the active phase at a point in time. For Pause, value is 0 and type is Pause,
// so the caller outputs zero pump power.
struct PhaseTarget {
    PhaseType type = PhaseType::Pause;
    float value = 0.0f;
};

enum class PhaseStep : uint8_t { Continue, NextPhase, EndShot };

struct ValidationResult {
    bool ok = true;
    std::string error;  // Empty when ok. Names the phase and the limit on failure.
};

// Target at msIntoPhase for phases[phaseIndex]. Out-of-range index yields a Pause target.
PhaseTarget currentTarget(const Profile& profile, int phaseIndex, uint32_t msIntoPhase);

// True if any exit trigger of the phase is satisfied (OR). A phase with no triggers never exits.
bool exitTriggered(const Phase& phase, const SensorSnapshot& snapshot, uint32_t msIntoPhase);

// Decides what happens after evaluating the exit triggers of phases[phaseIndex]:
// Continue if no trigger fired, NextPhase if one fired and a later phase exists,
// EndShot if one fired on the last phase (or the index is out of range).
PhaseStep evaluatePhase(const Profile& profile, int phaseIndex, const SensorSnapshot& snapshot,
                        uint32_t msIntoPhase);

// Checks 1..16 phases, exit trigger on every non-last phase, and targets within limits.
ValidationResult validate(const Profile& profile, const TargetLimits& limits = TargetLimits());

}  // namespace espresso
