#include "pid.h"

namespace {
float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}
}  // namespace

Pid::Pid(const PidConfig& cfg) : cfg_(cfg) {}

void Pid::setConfig(const PidConfig& cfg) {
    cfg_ = cfg;
    integral_ = clampf(integral_, cfg_.iMin, cfg_.iMax);
}

void Pid::reset() {
    integral_ = 0.0f;
    prevMeasurement_ = 0.0f;
    hasPrev_ = false;
}

float Pid::update(float setpoint, float measurement, float dt) {
    const float error = setpoint - measurement;
    float derivative = 0.0f;

    if (dt > 0.0f) {
        integral_ = clampf(integral_ + cfg_.ki * error * dt, cfg_.iMin, cfg_.iMax);
        if (hasPrev_) {
            // Derivative on measurement: negative sign because rising
            // measurement should reduce output.
            derivative = -(measurement - prevMeasurement_) / dt;
        }
    }

    prevMeasurement_ = measurement;
    hasPrev_ = true;

    return cfg_.kp * error + integral_ + cfg_.kd * derivative;
}
