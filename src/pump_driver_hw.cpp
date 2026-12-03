// Firmware-only Pump_Driver: zero-cross interrupt, hardware-timer TRIAC firing.
// Skipped on native builds.
#if defined(ARDUINO) && !defined(NATIVE_TEST)

#include "pump_driver.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_timer.h>
#include <esp_rom_sys.h>
#include <driver/gpio.h>
#include <math.h>

namespace {

constexpr size_t kRingSize = 16;           // power of two
constexpr uint32_t kTimerHz = 1000000;     // 1 tick = 1 us
constexpr uint32_t kDefaultHalfPeriodUs = 10000;
constexpr uint32_t kMinHalfPeriodUs = 7000;    // above ~70 Hz half-cycle rate guard
constexpr uint32_t kMaxHalfPeriodUs = 14000;
constexpr uint32_t kMinDelayUs = 300;      // latency margin after zero-cross
constexpr uint32_t kGuardUs = 800;         // do not fire this close to the next zero-cross

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

// Configuration copied in begin().
int g_gatePin = -1;
int g_gateActive = 1;
int g_gateInactive = 0;
uint32_t g_gatePulseUs = 100;
uint8_t g_zcPerCycle = 2;

hw_timer_t* g_timer = nullptr;

// State shared with the ISRs.
volatile bool g_armed = false;             // boots disarmed
volatile bool g_firePending = false;
volatile uint8_t g_percent = 0;            // requested power, whole percent
volatile int64_t g_lastSetPowerUs = 0;

// Zero-cross timestamp ring buffer (written only by the zero-cross ISR).
volatile int64_t g_ring[kRingSize];
volatile uint32_t g_ringHead = 0;          // total number of edges recorded
volatile int64_t g_lastZcUs = 0;
volatile uint32_t g_halfPeriodUs = kDefaultHalfPeriodUs;

// Delay as a fraction of the half-cycle for each whole percent of power (index 0..100).
float g_delayFraction[101];

// RMS power of phase-controlled sine with firing angle a (radians): 1 - a/pi + sin(2a)/(2pi).
float powerAtAngle(float a) {
    return 1.0f - a / (float)M_PI + sinf(2.0f * a) / (2.0f * (float)M_PI);
}

void buildFiringTable() {
    g_delayFraction[0] = 1.0f;
    g_delayFraction[100] = 0.0f;
    for (int p = 1; p < 100; ++p) {
        float target = p / 100.0f;
        float lo = 0.0f, hi = (float)M_PI;  // powerAtAngle is monotonically decreasing
        for (int i = 0; i < 24; ++i) {
            float mid = 0.5f * (lo + hi);
            if (powerAtAngle(mid) > target) lo = mid; else hi = mid;
        }
        g_delayFraction[p] = 0.5f * (lo + hi) / (float)M_PI;
    }
}

inline void IRAM_ATTR gateOff() { gpio_set_level((gpio_num_t)g_gatePin, g_gateInactive); }
inline void IRAM_ATTR gateOn() { gpio_set_level((gpio_num_t)g_gatePin, g_gateActive); }

// Hardware timer ISR: fires the gate pulse if still armed.
void IRAM_ATTR onFireTimer() {
    if (g_armed && g_firePending) {
        gateOn();
        esp_rom_delay_us(g_gatePulseUs);
        gateOff();
    }
    g_firePending = false;
}

// Zero-cross ISR.
void IRAM_ATTR onZeroCross() {
    const int64_t now = esp_timer_get_time();

    const int64_t prev = g_lastZcUs;
    g_lastZcUs = now;
    g_ring[g_ringHead & (kRingSize - 1)] = now;
    g_ringHead = g_ringHead + 1;

    if (prev != 0) {
        const int64_t dt = now - prev;
        if (dt >= kMinHalfPeriodUs / 2 && dt <= kMaxHalfPeriodUs * 2) {
            // Smooth the measured interval, used only for firing delay scaling.
            const uint32_t half = (uint32_t)dt;
            if (half >= kMinHalfPeriodUs && half <= kMaxHalfPeriodUs) {
                g_halfPeriodUs = (g_halfPeriodUs * 3 + half) / 4;
            }
        }
    }

    if (!g_armed) {
        g_firePending = false;
        gateOff();
        return;
    }

    // Control loop heartbeat (Requirement 9.9): disarm when setPower stops being called.
    if (now - g_lastSetPowerUs > (int64_t)pump_driver::kHeartbeatTimeoutUs) {
        g_armed = false;
        g_firePending = false;
        gateOff();
        return;
    }

    const uint8_t pct = g_percent;
    if (pct == 0) {
        g_firePending = false;
        return;
    }

    const uint32_t half = g_halfPeriodUs;
    uint32_t delay = (uint32_t)(g_delayFraction[pct] * (float)half);
    if (delay < kMinDelayUs) delay = kMinDelayUs;
    if (delay + kGuardUs > half) {
        g_firePending = false;  // too late in the half-cycle, skip
        return;
    }

    g_firePending = true;
    timerWrite(g_timer, 0);
    timerAlarm(g_timer, delay, false, 0);  // one shot
}

}  // namespace

void PumpDriverHw::begin() {
    // Safe state first: gate inactive and disarmed before anything else (Requirement 9.8).
    g_armed = false;
    g_firePending = false;
    g_percent = 0;
    g_gatePin = cfg_.gatePin;
    g_gateActive = cfg_.gateActiveHigh ? 1 : 0;
    g_gateInactive = cfg_.gateActiveHigh ? 0 : 1;
    g_gatePulseUs = cfg_.gatePulseUs;
    g_zcPerCycle = cfg_.zeroCrossPerCycle ? cfg_.zeroCrossPerCycle : 2;

    gpio_set_level((gpio_num_t)g_gatePin, g_gateInactive);
    pinMode(g_gatePin, OUTPUT);
    digitalWrite(g_gatePin, g_gateInactive);

    buildFiringTable();

    g_timer = timerBegin(kTimerHz);
    timerAttachInterrupt(g_timer, &onFireTimer);

    pinMode(cfg_.zeroCrossPin, INPUT);
    attachInterrupt(digitalPinToInterrupt(cfg_.zeroCrossPin), onZeroCross,
                    cfg_.zeroCrossRisingEdge ? RISING : FALLING);
}

void PumpDriverHw::setPower(float percent) {
    const float p = pump_driver::clampPower(percent);
    g_percent = (uint8_t)(p + 0.5f);
    g_lastSetPowerUs = esp_timer_get_time();
}

void PumpDriverHw::arm() {
    g_percent = 0;
    g_lastSetPowerUs = esp_timer_get_time();
    g_firePending = false;
    g_armed = true;
}

void IRAM_ATTR PumpDriverHw::disarm() {
    g_armed = false;
    g_firePending = false;
    g_percent = 0;
    gateOff();
}

bool PumpDriverHw::isArmed() const { return g_armed; }

float PumpDriverHw::lineFrequencyHz() const {
    int64_t copy[kRingSize];
    uint32_t head;
    portENTER_CRITICAL(&g_mux);
    head = g_ringHead;
    for (size_t i = 0; i < kRingSize; ++i) copy[i] = g_ring[i];
    portEXIT_CRITICAL(&g_mux);

    if (head < 3) return 0.0f;
    const uint32_t n = head < kRingSize ? head : (uint32_t)kRingSize;
    const int64_t newest = copy[(head - 1) & (kRingSize - 1)];
    const int64_t oldest = copy[(head - n) & (kRingSize - 1)];
    const int64_t span = newest - oldest;
    if (span <= 0) return 0.0f;
    const float edgePeriodUs = (float)span / (float)(n - 1);
    return 1.0e6f / (edgePeriodUs * (float)g_zcPerCycle);
}

uint32_t PumpDriverHw::usSinceLastZeroCross() const {
    int64_t last;
    portENTER_CRITICAL(&g_mux);
    last = g_lastZcUs;
    portEXIT_CRITICAL(&g_mux);
    if (last == 0) return UINT32_MAX;
    const int64_t dt = esp_timer_get_time() - last;
    if (dt < 0) return 0;
    return dt > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)dt;
}

#endif  // ARDUINO && !NATIVE_TEST
