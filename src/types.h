// Shared plain-C++ types. No Arduino/ESP-IDF includes: compiled for firmware and native tests.
#pragma once

#include <cstdint>

namespace espresso {

enum class PhaseType : uint8_t { Pressure, Flow, Power, Pause };

enum class RampShape : uint8_t { Step, Linear, EaseIn, EaseOut, EaseInOut };

enum class TriggerType : uint8_t { Time, Pressure, Flow, Weight };

enum class Comparison : uint8_t { GreaterEqual, LessEqual };

// Threshold units: time = ms, pressure = bar, flow = ml/s, weight = g.
struct ExitTrigger {
    TriggerType type = TriggerType::Time;
    Comparison comparison = Comparison::GreaterEqual;
    float value = 0.0f;
};

enum class FaultCode : uint8_t {
    None = 0,
    OverPressure,
    SensorOutOfRange,
    ZeroCrossLost,
    MaxShotTime,
    Watchdog,
};

struct SensorSnapshot {
    uint32_t timestampMs = 0;
    float pressureBar = 0.0f;
    bool pressureInValidRange = true;
    float flowEstimateMlS = 0.0f;
    float weightGrams = 0.0f;
    bool scaleConnected = false;
    float lineFrequencyHz = 0.0f;
    uint32_t msSinceZeroCross = 0;
    float pumpPercent = 0.0f;
};

}  // namespace espresso
