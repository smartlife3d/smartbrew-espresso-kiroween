#pragma once

// PID controller. Pure logic, no hardware access.
// - Derivative is computed from the measurement, so setpoint steps do not
//   spike the derivative term (Requirement 5.5).
// - Integral term is clamped to [iMin, iMax] (anti-windup, Requirement 5.6).

struct PidConfig {
    float kp = 0.0f;
    float ki = 0.0f;
    float kd = 0.0f;
    float iMin = -100.0f;  // bounds on the integral term contribution (ki * accumulated error)
    float iMax = 100.0f;
};

class Pid {
public:
    Pid() = default;
    explicit Pid(const PidConfig& cfg);

    void setConfig(const PidConfig& cfg);
    const PidConfig& config() const { return cfg_; }

    // Clears integral and derivative history.
    void reset();

    // Returns kp*error + integral - kd*d(measurement)/dt.
    // dt is in seconds; if dt <= 0 the integral and derivative are left
    // unchanged and only the proportional and current integral terms are used.
    float update(float setpoint, float measurement, float dt);

    // Current integral term (already in output units), always within [iMin, iMax].
    float integral() const { return integral_; }

private:
    PidConfig cfg_{};
    float integral_ = 0.0f;
    float prevMeasurement_ = 0.0f;
    bool hasPrev_ = false;
};
