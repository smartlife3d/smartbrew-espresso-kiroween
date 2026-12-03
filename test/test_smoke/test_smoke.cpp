#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "../../src/types.h"

TEST_CASE("native harness builds and shared types are usable") {
    espresso::SensorSnapshot s;
    CHECK(s.pressureBar == 0.0f);
    CHECK(espresso::FaultCode::None == espresso::FaultCode{});
}
