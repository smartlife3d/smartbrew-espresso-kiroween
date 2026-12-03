// Hardware pin assignments and board-level constants (ESP32-S3 N16R8).
// This is the single place to change wiring. The README documents these values.
#pragma once

namespace espresso {
namespace pins {
// ---- Pump (TRIAC / dimmer) ----
constexpr int kPumpGate = 4;       // output: TRIAC gate drive
constexpr int kZeroCross = 5;      // input: zero-cross detector
// ---- Brew-button relay ----
constexpr int kBrewRelay = 6;      // output: relay in parallel with the machine's brew button
constexpr bool kBrewRelayActiveHigh = true;
constexpr int kBrewButtonSense = 7;  // input (pull-up): physical brew button, pressed = LOW
// ---- Pressure transducer ----
constexpr int kPressureAdc = 1;     // ADC1_CH0 (ADC2 conflicts with Wi-Fi)
// N16R8: GPIO 26-37 are used by flash/octal PSRAM; avoid 0, 3, 45, 46 (strapping) and 19, 20 (USB).
// ---- Optional physical start input ----
// Momentary switch to GND, pressed = LOW. Set to -1 to disable.
constexpr int kStartInput = -1;
}  // namespace pins

namespace board {
// Pressure transducer: 0.5-4.5 V ratiometric output over 0-16 bar, read through a
// divider that scales 5 V down to the ADC range.
constexpr float kSensorVoltageMinMv = 500.0f;
constexpr float kSensorVoltageSpanMv = 4000.0f;
constexpr float kSensorRangeBar = 16.0f;
constexpr float kDividerRatio = 2.0f / 3.0f;  // Vadc / Vsensor (10k over 20k)
// Electrical window at the ADC pin; outside it is a sensor fault (open or short).
constexpr float kAdcValidMinMv = 250.0f;
constexpr float kAdcValidMaxMv = 3050.0f;
}  // namespace board
}  // namespace espresso
