// Pump_Driver interface (Requirements 5.8, 9.3, 9.5, 9.8).
//
// The interface is free of Arduino includes so pure logic and host tests can use fakes.
// The hardware implementation (PumpDriverHw) exists only on the firmware target.
#pragma once

#include <stdint.h>

class IPumpDriver {
public:
    virtual ~IPumpDriver() = default;

    // Starts the driver in the DISARMED state (Requirement 9.8).
    virtual void begin() = 0;

    // Requests pump power in percent. Values are clamped to 0..100, NaN is treated as 0.
    // Has no effect on the output while disarmed.
    virtual void setPower(float percent) = 0;

    // Allows the output to fire. Called only after a passing Pre-brew_Check.
    virtual void arm() = 0;

    // Cancels any pending TRIAC fire and forces the gate inactive. Safe to call from an ISR.
    virtual void disarm() = 0;

    virtual bool isArmed() const = 0;

    // Mains frequency in Hz from the zero-cross ring buffer, 0 when it cannot be derived.
    virtual float lineFrequencyHz() const = 0;

    // Microseconds since the last zero-cross edge, UINT32_MAX if none was ever seen.
    virtual uint32_t usSinceLastZeroCross() const = 0;
};

// Pure helpers, usable on host.
namespace pump_driver {

constexpr float kMinPowerPercent = 0.0f;
constexpr float kMaxPowerPercent = 100.0f;

// Control loop heartbeat: an armed driver with no setPower call for this long disarms (Requirement 9.9).
constexpr uint32_t kHeartbeatTimeoutUs = 50000;

inline float clampPower(float percent) {
    if (!(percent == percent)) return kMinPowerPercent;  // NaN
    if (percent < kMinPowerPercent) return kMinPowerPercent;
    if (percent > kMaxPowerPercent) return kMaxPowerPercent;
    return percent;
}

}  // namespace pump_driver

#if defined(ARDUINO) && !defined(NATIVE_TEST)

struct PumpDriverConfig {
    int gatePin = 25;               // TRIAC gate drive output
    int zeroCrossPin = 26;          // zero-cross detector input
    bool gateActiveHigh = true;
    bool zeroCrossRisingEdge = true;
    uint8_t zeroCrossPerCycle = 2;  // pulses per mains cycle (2 for a full-wave rectified detector)
    uint32_t gatePulseUs = 100;     // TRIAC gate pulse width
};

class PumpDriverHw : public IPumpDriver {
public:
    // Configure pins before begin(). Defaults come from PumpDriverConfig.
    explicit PumpDriverHw(const PumpDriverConfig& cfg = PumpDriverConfig()) : cfg_(cfg) {}

    void begin() override;
    void setPower(float percent) override;
    void arm() override;
    void disarm() override;  // ISR-safe (IRAM)
    bool isArmed() const override;
    float lineFrequencyHz() const override;
    uint32_t usSinceLastZeroCross() const override;

private:
    PumpDriverConfig cfg_;
};

#endif  // ARDUINO && !NATIVE_TEST
