// Simulation mode: a full shot through the real ControlLoop against the simulated machine.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <cstdio>
#include "../../src/button_relay.cpp"
#include "../../src/control_loop.cpp"
#include "../../src/control_math.cpp"
#include "../../src/pid.cpp"
#include "../../src/prebrew_check.cpp"
#include "../../src/predictive_cutoff.cpp"
#include "../../src/profile.cpp"
#include "../../src/pump_model.cpp"
#include "../../src/ramp.cpp"
#include "../../src/safety.cpp"
#include "../../src/sim_machine.cpp"
#include "../../src/profile_store_memory.h"

using namespace espresso;

static uint32_t gNow = 0;
static uint32_t testClock() { return gNow; }

TEST_CASE("demo profile is valid") { CHECK(validate(simDemoProfile()).ok); }

TEST_CASE("simulated shot reaches target yield with predictive cutoff") {
    SimMachine m;
    SimPumpDriver pump(m, testClock);
    SimPressureSensor pressure(m, testClock);
    SimScale scale(m, testClock);
    ButtonRelay relay;
    relay.begin(-1, -1);
    InMemoryProfileStore store;
    REQUIRE(store.save(simDemoProfile()));
    REQUIRE(store.setActive("sim-demo"));

    ControlLoop loop({pump, pressure, relay, scale, store});
    gNow = 1000;
    loop.begin(gNow);
    for (int i = 0; i < 100; ++i) { gNow += 10; loop.tick(gNow); }  // idle, settle sensors
    REQUIRE(loop.commands().post(CommandType::StartShot));

    float peak = 0;
    bool ran = false;
    for (int i = 0; i < 15000; ++i) {  // up to 150 s including settling
        gNow += 10;
        loop.tick(gNow);
        if (loop.state() == ShotPhase::Running) { ran = true; peak = std::max(peak, m.pressureBar()); }
        if (ran && loop.state() == ShotPhase::Idle) break;
    }
    REQUIRE(ran);
    CHECK(loop.state() == ShotPhase::Idle);
    CHECK(!pump.isArmed());
    CHECK(peak > 8.0f);
    CHECK(peak < 11.0f);
    auto recs = store.listShotRecords();
    REQUIRE(recs.size() == 1);
    const auto& r = recs[0];
    std::printf("sim shot: %.1f s, final %.1f g, peak %.2f bar, reason %d\n", r.durationMs / 1000.0,
                r.finalYieldGrams, peak, (int)r.endReason);
    CHECK(r.endReason == ShotEndReason::PredictiveCutoff);
    CHECK(r.durationMs > 20000);
    CHECK(r.durationMs < 45000);
    CHECK(r.finalYieldGrams == doctest::Approx(36.0).epsilon(0.1));
}
