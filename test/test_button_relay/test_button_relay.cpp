#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "../../src/button_relay.cpp"
using namespace espresso;

TEST_CASE("relay is open after begin") {
    ButtonRelay r;
    r.begin(1, 2);
    CHECK_FALSE(r.isClosed());
}

TEST_CASE("pulse closes for default 150 ms without blocking") {
    ButtonRelay r;
    r.begin(1, 2);
    r.pulse(1000);
    CHECK(r.isClosed());
    r.tick(1149);
    CHECK(r.isClosed());
    r.tick(1150);
    CHECK_FALSE(r.isClosed());
}

TEST_CASE("custom duration and millis wraparound") {
    ButtonRelay r;
    r.begin(1, 2);
    r.pulse(0xFFFFFFF0u, 100);
    r.tick(0x20);  // 48 ms elapsed
    CHECK(r.isClosed());
    r.tick(0x54);  // 100 ms elapsed
    CHECK_FALSE(r.isClosed());
}

TEST_CASE("openNow cancels pulse; button state is reported") {
    ButtonRelay r;
    r.begin(1, 2);
    r.pulse(0);
    r.openNow();
    CHECK_FALSE(r.isClosed());
    CHECK_FALSE(r.buttonPressed());
    r.setButtonStateForTest(true);
    CHECK(r.buttonPressed());
}
