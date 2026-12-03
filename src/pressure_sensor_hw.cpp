// Firmware-only: skipped in native test builds.
#ifndef NATIVE_TEST
#include "pressure_sensor.h"

#include <Arduino.h>

namespace espresso {

PressureSensorHw::PressureSensorHw(uint8_t adcPin, const PressureCalibration& cal,
                                   const PressureElectricalRange& range, uint8_t oversamples)
    : pin_(adcPin),
      cal_(cal),
      range_(range),
      oversamples_(oversamples < 1 ? 1 : (oversamples > 64 ? 64 : oversamples)) {}

void PressureSensorHw::begin() {
    pinMode(pin_, INPUT);
    analogSetPinAttenuation(pin_, ADC_11db);
}

float PressureSensorHw::readBar() {
    // Average calibrated millivolt readings (uses the chip's eFuse ADC calibration).
    uint32_t sum = 0;
    for (uint8_t i = 0; i < oversamples_; ++i) {
        sum += analogReadMilliVolts(pin_);
    }
    lastMv_ = static_cast<float>(sum) / static_cast<float>(oversamples_);
    inRange_ = pressureMvInRange(lastMv_, range_);
    return pressureMvToBar(lastMv_, cal_);
}

}  // namespace espresso
#endif
