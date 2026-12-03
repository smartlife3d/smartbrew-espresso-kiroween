#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <algorithm>

#include "../../src/profile_json_meticulous.cpp"

using namespace espresso;

static bool hasIgnored(const ProfileParseResult& r, const char* path) {
    return std::find(r.ignoredFields.begin(), r.ignoredFields.end(), path) != r.ignoredFields.end();
}

static bool samePhase(const Phase& a, const Phase& b) {
    if (a.name != b.name || a.type != b.type || a.targetStart != b.targetStart || a.targetEnd != b.targetEnd ||
        a.rampShape != b.rampShape || a.rampDurationMs != b.rampDurationMs ||
        a.exitTriggers.size() != b.exitTriggers.size())
        return false;
    for (size_t i = 0; i < a.exitTriggers.size(); ++i) {
        const ExitTrigger &x = a.exitTriggers[i], &y = b.exitTriggers[i];
        if (x.type != y.type || x.comparison != y.comparison || x.value != y.value) return false;
    }
    return true;
}

TEST_CASE("meticulous example profile parses, resolves variables, lists unmapped fields") {
    const char* json = R"({
      "name":"E61","id":"abc","author":"meticulous","author_id":"x",
      "display":{"accentColor":"#FF5733"},"temperature":90.5,"final_weight":40.0,
      "variables":[{"name":"Pressure","key":"pressure_1","type":"pressure","value":8}],
      "stages":[
        {"name":"Preinfusion","type":"flow","key":"stage_1",
         "dynamics":{"points":[[0,4]],"over":"time","interpolation":"linear"},
         "exit_triggers":[
           {"type":"time","value":30,"relative":true,"comparison":">="},
           {"type":"weight","value":0.3,"relative":true,"comparison":">="},
           {"type":"pressure","value":"$pressure_1","relative":false,"comparison":">="},
           {"type":"user_interaction","value":1}],
         "limits":[]},
        {"name":"Infusion","type":"pressure","key":"stage_2",
         "dynamics":{"points":[[0,"$pressure_1"],[5,6],[10,3]],"over":"time","interpolation":"curve"},
         "exit_triggers":[],"limits":[{"type":"flow","value":3}]}]})";
    ProfileParseResult r = parseMeticulousProfile(json);
    REQUIRE(r.ok);
    CHECK(r.profile.targetYieldGrams == 40.0f);
    REQUIRE(r.profile.phases.size() == 2);
    const Phase& a = r.profile.phases[0];
    CHECK(a.type == PhaseType::Flow);
    CHECK(a.targetStart == 4.0f);
    CHECK(a.exitTriggers.size() == 3);
    CHECK(a.exitTriggers[0].value == 30000.0f);
    CHECK(a.exitTriggers[2].value == 8.0f);
    const Phase& b = r.profile.phases[1];
    CHECK(b.targetStart == 8.0f);
    CHECK(b.targetEnd == 3.0f);
    CHECK(b.rampDurationMs == 10000);
    CHECK(b.rampShape == RampShape::EaseInOut);
    CHECK(hasIgnored(r, "author"));
    CHECK(hasIgnored(r, "display"));
    CHECK(hasIgnored(r, "temperature"));
    CHECK(hasIgnored(r, "variables"));
    CHECK(hasIgnored(r, "stages[0].exit_triggers[3]"));
    CHECK(hasIgnored(r, "stages[0].exit_triggers[1].relative"));
    CHECK(hasIgnored(r, "stages[1].dynamics.points[1]"));
    CHECK(hasIgnored(r, "stages[1].limits"));
}

TEST_CASE("meticulous print then parse round trip") {
    Profile p;
    p.id = "id-1";
    p.name = "Round trip";
    p.targetYieldGrams = 36.5f;
    p.dripLagOverrideSeconds = 1.25f;
    Phase a;
    a.name = "pre";
    a.type = PhaseType::Flow;
    a.targetStart = 1.5f;
    a.targetEnd = 3.0f;
    a.rampShape = RampShape::EaseOut;
    a.rampDurationMs = 2500;
    a.exitTriggers = {{TriggerType::Time, Comparison::GreaterEqual, 8000.0f},
                      {TriggerType::Pressure, Comparison::LessEqual, 2.5f}};
    Phase b;
    b.name = "hold";
    b.type = PhaseType::Pause;
    b.rampShape = RampShape::Step;
    b.exitTriggers = {{TriggerType::Weight, Comparison::GreaterEqual, 12.5f}};
    Phase c;
    c.name = "main";
    c.type = PhaseType::Pressure;
    c.targetStart = 6.0f;
    c.targetEnd = 9.0f;
    c.rampDurationMs = 4000;
    p.phases = {a, b, c};

    ProfileParseResult r = parseMeticulousProfile(printMeticulousProfile(p));
    REQUIRE(r.ok);
    CHECK(r.ignoredFields.empty());
    CHECK(r.profile.id == p.id);
    CHECK(r.profile.name == p.name);
    CHECK(r.profile.targetYieldGrams == p.targetYieldGrams);
    CHECK(r.profile.dripLagOverrideSeconds == p.dripLagOverrideSeconds);
    REQUIRE(r.profile.phases.size() == 3);
    for (size_t i = 0; i < 3; ++i) CHECK(samePhase(r.profile.phases[i], p.phases[i]));
}

TEST_CASE("meticulous invalid JSON reports a position and bad schema reports an error") {
    ProfileParseResult r = parseMeticulousProfile("{\"name\": }");
    CHECK_FALSE(r.ok);
    CHECK(r.syntaxError);
    CHECK(r.errorPosition == 9);
    ProfileParseResult s = parseMeticulousProfile(R"({"stages":[{"type":"flow","dynamics":{"points":[[0,1]],"over":"weight"}}]})");
    CHECK_FALSE(s.ok);
    CHECK_FALSE(s.syntaxError);
}
