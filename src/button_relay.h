// Brew-button relay driver and physical brew-button input.
// Pulse timing is plain C++ (host-testable); GPIO access is compiled only for the firmware.
#pragma once
#include <cstdint>
namespace espresso {
constexpr uint32_t kDefaultButtonPulseMs = 150;  // Req 1.1 / 1.2

class ButtonRelay {
public:
    // Configures pins and drives the relay open BEFORE enabling the output (Req 1.3).
    // relayActiveHigh: GPIO level that closes the relay. buttonActiveLow: input is pulled up, pressed = LOW.
    void begin(int relayPin, int buttonPin, bool relayActiveHigh = true, bool buttonActiveLow = true);

    // Closes the relay for durationMs starting at nowMs. Non-blocking; opened by tick().
    // A pulse requested while one is active restarts from nowMs. durationMs == 0 uses the default.
    void pulse(uint32_t nowMs, uint32_t durationMs = kDefaultButtonPulseMs);

    // Call every control tick. Opens the relay when the pulse has elapsed.
    void tick(uint32_t nowMs);

    // Opens the relay immediately and cancels any pulse (e.g. before firmware update, Req 10.1).
    void openNow();

    bool isClosed() const { return closed_; }

    // True while the physical brew button is pressed (Req 1.4). Reads the pin on firmware;
    // on host it returns the value set by setButtonStateForTest().
    bool buttonPressed() const;

    // Pure timing helper: true once durationMs has elapsed since startMs (wrap-safe).
    static bool pulseElapsed(uint32_t startMs, uint32_t durationMs, uint32_t nowMs) {
        return static_cast<uint32_t>(nowMs - startMs) >= durationMs;
    }

#ifdef NATIVE_TEST
    void setButtonStateForTest(bool pressed) { testButton_ = pressed; }
#endif

private:
    void writeRelay(bool close);

    int relayPin_ = -1;
    int buttonPin_ = -1;
    bool relayActiveHigh_ = true;
    bool buttonActiveLow_ = true;
    bool closed_ = false;
    uint32_t startMs_ = 0;
    uint32_t durationMs_ = 0;
#ifdef NATIVE_TEST
    bool testButton_ = false;
#endif
};
}  // namespace espresso
