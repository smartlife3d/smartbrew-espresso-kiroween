#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "../../src/control_loop.cpp"
#include "../../src/profile.cpp"
#include "../../src/ramp.cpp"
#include "../../src/pid.cpp"
#include "../../src/pump_model.cpp"
#include "../../src/control_math.cpp"
#include "../../src/predictive_cutoff.cpp"
#include "../../src/safety.cpp"
#include "../../src/prebrew_check.cpp"
#include "../../src/button_relay.cpp"
TEST_CASE("compiles"){ CHECK(true); }
#include "../../src/profile_store_memory.h"
struct FPump : IPumpDriver { bool armed=false; float p=0; void begin() override{} void setPower(float x) override{p=x;} void arm() override{armed=true;} void disarm() override{armed=false;p=0;} bool isArmed() const override{return armed;} float lineFrequencyHz() const override{return 50;} uint32_t usSinceLastZeroCross() const override{return 3000;} };
struct FPress : espresso::PressureSensor { float bar=0; float readBar() override{return bar;} bool inValidElectricalRange() const override{return true;} };
struct FScale : espresso::Scale { espresso::ScaleSnapshot s; espresso::ScaleSnapshot snapshot() const override{return s;} bool tare() override{return true;} };
TEST_CASE("smoke shot"){
  using namespace espresso;
  FPump pump; FPress pr; FScale sc; ButtonRelay relay; relay.begin(-1,-1); InMemoryProfileStore store;
  ControlLoop loop({pump,pr,relay,sc,store}); loop.begin(0);
  loop.commands().post(CommandType::StartShot);
  uint32_t t=10; loop.tick(t);
  CHECK(loop.state()==ShotPhase::Running); CHECK(pump.armed); CHECK(relay.isClosed());
  for(int i=0;i<9500 && loop.state()==ShotPhase::Running;i++){ t+=10; loop.tick(t);}
  CHECK(!pump.armed); CHECK(pump.p==0); REQUIRE(store.listShotRecords().size()==1);
  CHECK(store.listShotRecords()[0].durationMs>=89000);
}
