// Simulation mode: a software espresso machine that stands in for the pump, pressure
// transducer, mains zero-cross and BLE scale, so the controller and dashboard can be
// demonstrated with no hardware attached. Pure C++ (host-testable).
//
// Hydraulic model (lumped):
//   pump flow   Qp = gain * power * (1 - P / Pmax)        (vibratory pump curve)
//   puck flow   Qc = P / R(t)                              (puck as a hydraulic resistor)
//   pressure    dP/dt = (Qp - Qc) / C                      (headspace compliance)
// The puck absorbs the first few ml, its resistance rises as it saturates and falls slowly
// as it erodes. Cup weight follows puck outflow through a first-order drip lag.
#pragma once
#include <cstdint>
#include "pressure_sensor.h"
#include "profile.h"
#include "pump_driver.h"
#include "scale_ble.h"

namespace espresso {

struct SimParams {
    float pumpGain = 0.1f;          // ml/s per % at 0 bar (matches the default pump model gain)
    float pumpMaxBar = 16.0f;
    float complianceMlPerBar = 0.6f;
    float puckDryResistance = 1.0f;  // bar*s/ml while the puck is still dry
    float puckResistance = 4.5f;     // bar*s/ml when saturated (about 2 ml/s at 9 bar)
    float puckErosion = 0.25f;       // fraction of resistance lost over kErosionMl
    float erosionMl = 50.0f;
    float absorbedMl = 6.0f;         // water retained by the puck before it drips
    float dripTauS = 0.8f;           // cup weight lag behind puck outflow
    float noiseBar = 0.02f;
    float noiseGrams = 0.05f;
    float lineHz = 50.0f;
};

class SimMachine {
public:
    explicit SimMachine(const SimParams& p = SimParams()) : p_(p) {}

    // Integrates the model up to nowMs (wrap-safe, sub-stepped at 5 ms).
    void advance(uint32_t nowMs);

    void setPower(float percent) { power_ = percent; }
    void setArmed(bool armed);
    bool armed() const { return armed_; }

    // Starts a fresh puck (called when the pump arms after being idle).
    void newPuck();
    void tare() { tareOffset_ = cupGrams_; }

    float pressureBar() const { return pressure_; }
    float cupGrams() const { return cupGrams_ - tareOffset_; }
    float puckFlowMlS() const { return puckFlow_; }
    float noisyPressure();
    float noisyGrams();
    uint32_t lastAdvanceMs() const { return lastMs_; }
    const SimParams& params() const { return p_; }

private:
    void step(float dt);
    float noise(float amplitude);

    SimParams p_;
    bool started_ = false;
    uint32_t lastMs_ = 0;
    uint32_t disarmedAtMs_ = 0;
    bool armed_ = false;
    float power_ = 0.0f;
    float pressure_ = 0.0f;
    float puckFlow_ = 0.0f;
    float puckWaterMl_ = 0.0f;  // total water that entered the puck this shot
    float dripMl_ = 0.0f;       // lagged outflow rate reaching the cup
    float cupGrams_ = 0.0f;
    float tareOffset_ = 0.0f;
    uint32_t rng_ = 0x1234567u;
};

// Clock used by the adapters; millis() on the firmware, a test clock on the host.
using SimClock = uint32_t (*)();

class SimPumpDriver : public IPumpDriver {
public:
    SimPumpDriver(SimMachine& m, SimClock clock) : m_(m), clock_(clock) {}
    void begin() override { m_.setArmed(false); m_.setPower(0); }
    void setPower(float percent) override;
    void arm() override;
    void disarm() override { m_.setArmed(false); m_.setPower(0); }
    bool isArmed() const override { return m_.armed(); }
    float lineFrequencyHz() const override { return m_.params().lineHz; }
    uint32_t usSinceLastZeroCross() const override { return 2000; }

private:
    SimMachine& m_;
    SimClock clock_;
};

class SimPressureSensor : public PressureSensor {
public:
    SimPressureSensor(SimMachine& m, SimClock clock) : m_(m), clock_(clock) {}
    float readBar() override {
        m_.advance(clock_());
        return m_.noisyPressure();
    }
    bool inValidElectricalRange() const override { return true; }

private:
    SimMachine& m_;
    SimClock clock_;
};

class SimScale : public Scale {
public:
    SimScale(SimMachine& m, SimClock clock) : m_(m), clock_(clock) {}
    ScaleSnapshot snapshot() const override;
    bool tare() override {
        m_.advance(clock_());
        m_.tare();
        return true;
    }

private:
    SimMachine& m_;
    SimClock clock_;
};

// A demonstration profile: 3 bar pre-infusion, 9 bar ramp, declining 9 -> 6 bar, 36 g target.
Profile simDemoProfile();

}  // namespace espresso
