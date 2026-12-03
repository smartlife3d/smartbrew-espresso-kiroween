#pragma once
// Pressure_Sensor interface and calibration types (Requirements 8.3, 9.2).
// The header has no Arduino includes so control logic and native tests can use fakes.
#include <cstdint>

namespace espresso {

// Linear calibration: bar = offset + scale * millivolts (millivolts at the ADC pin).
struct PressureCalibration {
    float offsetBar = 0.0f;
    float scaleBarPerMv = 0.0f;
};

// Valid electrical window, in millivolts at the ADC pin. Readings outside it
// (open circuit, short to ground or supply) are an electrical-range fault.
struct PressureElectricalRange {
    float minMv = 0.0f;
    float maxMv = 0.0f;
};

// Pure helpers, shared with native builds.
inline float pressureMvToBar(float mv, const PressureCalibration& cal) {
    return cal.offsetBar + cal.scaleBarPerMv * mv;
}
inline bool pressureMvInRange(float mv, const PressureElectricalRange& range) {
    return mv >= range.minMv && mv <= range.maxMv;
}

class PressureSensor {
public:
    virtual ~PressureSensor() = default;
    // Samples the sensor and returns pressure in bar.
    virtual float readBar() = 0;
    // True if the most recent sample lay inside the valid electrical range.
    virtual bool inValidElectricalRange() const = 0;
};

#ifndef NATIVE_TEST
// ADC-backed implementation (firmware only).
class PressureSensorHw : public PressureSensor {
public:
    static constexpr uint8_t kDefaultOversamples = 8;

    // adcPin must be an ADC1 pin (ADC2 conflicts with Wi-Fi). oversamples is clamped to 1..64.
    PressureSensorHw(uint8_t adcPin, const PressureCalibration& cal,
                     const PressureElectricalRange& range,
                     uint8_t oversamples = kDefaultOversamples);

    void begin();
    void setCalibration(const PressureCalibration& cal) { cal_ = cal; }
    const PressureCalibration& calibration() const { return cal_; }

    float readBar() override;
    bool inValidElectricalRange() const override { return inRange_; }
    float lastMillivolts() const { return lastMv_; }

private:
    uint8_t pin_;
    PressureCalibration cal_;
    PressureElectricalRange range_;
    uint8_t oversamples_;
    float lastMv_ = 0.0f;
    bool inRange_ = false;  // invalid until the first sample
};
#endif

}  // namespace espresso
