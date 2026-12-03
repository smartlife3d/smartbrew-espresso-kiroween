#include "button_relay.h"
#ifndef NATIVE_TEST
#include <Arduino.h>
#endif

namespace espresso {

void ButtonRelay::writeRelay(bool close) {
    closed_ = close;
#ifndef NATIVE_TEST
    if (relayPin_ >= 0) digitalWrite(relayPin_, (close == relayActiveHigh_) ? HIGH : LOW);
#endif
}

void ButtonRelay::begin(int relayPin, int buttonPin, bool relayActiveHigh, bool buttonActiveLow) {
    relayPin_ = relayPin;
    buttonPin_ = buttonPin;
    relayActiveHigh_ = relayActiveHigh;
    buttonActiveLow_ = buttonActiveLow;
    closed_ = false;
#ifndef NATIVE_TEST
    // Latch the open level before switching to output so the pin never glitches closed.
    if (relayPin_ >= 0) {
        pinMode(relayPin_, OUTPUT);
        digitalWrite(relayPin_, relayActiveHigh_ ? LOW : HIGH);
    }
    if (buttonPin_ >= 0) pinMode(buttonPin_, buttonActiveLow_ ? INPUT_PULLUP : INPUT_PULLDOWN);
#endif
}

void ButtonRelay::pulse(uint32_t nowMs, uint32_t durationMs) {
    durationMs_ = durationMs == 0 ? kDefaultButtonPulseMs : durationMs;
    startMs_ = nowMs;
    writeRelay(true);
}

void ButtonRelay::tick(uint32_t nowMs) {
    if (closed_ && pulseElapsed(startMs_, durationMs_, nowMs)) writeRelay(false);
}

void ButtonRelay::openNow() { writeRelay(false); }

bool ButtonRelay::buttonPressed() const {
#ifdef NATIVE_TEST
    return testButton_;
#else
    if (buttonPin_ < 0) return false;
    return (digitalRead(buttonPin_) == LOW) == buttonActiveLow_;
#endif
}

}  // namespace espresso
