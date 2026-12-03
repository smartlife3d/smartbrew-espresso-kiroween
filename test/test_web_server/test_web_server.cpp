#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "../../src/command_gate.cpp"
#include "../../src/prebrew_check.cpp"
#include "../../src/profile.cpp"
#include "../../src/profile_json_native.cpp"
#include "../../src/pump_model.cpp"
#include "../../src/ramp.cpp"
#include "../../src/safety.cpp"
#include "../../src/web_server.cpp"

using namespace espresso;

static ControlSnapshot idleSnap() { return ControlSnapshot{}; }

TEST_CASE("gate refuses without a valid token and leaves nothing changed") {
    TokenAuth auth;
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "x", idleSnap(), false) == GateResult::InvalidToken);
    auth.setToken("abc");
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "abd", idleSnap(), false) == GateResult::InvalidToken);
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "abc", idleSnap(), false) == GateResult::Accepted);
}

TEST_CASE("gate maps snapshot state to refusals") {
    TokenAuth auth;
    auth.setToken("t");
    ControlSnapshot s;
    s.state = ShotPhase::Running;
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "t", s, false) == GateResult::ShotRunning);
    CHECK(authorizeCommand(GatedCommand::UpdateFirmware, auth, "t", s, false) == GateResult::ShotRunning);
    s = idleSnap();
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "t", s, true) == GateResult::UpdateInProgress);
    s.faultState = FaultState::Latched;
    s.faultCode = FaultCode::OverPressure;
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "t", s, false) == GateResult::FaultLatched);
    s.faultState = FaultState::ClearedPendingRecheck;
    CHECK(authorizeCommand(GatedCommand::StartShot, auth, "t", s, false) == GateResult::Accepted);
    CHECK(gateHttpStatus(GateResult::InvalidToken) == 401);
    CHECK(gateHttpStatus(GateResult::FaultLatched) == 409);
}

TEST_CASE("extractToken prefers the Bearer header") {
    CHECK(extractToken("Bearer abc", "zzz") == "abc");
    CHECK(extractToken("", "zzz") == "zzz");
    CHECK(extractToken("Basic abc", "") == "");
}

TEST_CASE("importProfile rejects bad input without producing a profile") {
    ProfileImport bad = importProfile("{not json", ProfileFormat::Native, "", "gen1");
    CHECK_FALSE(bad.ok);
    CHECK(bad.hasPosition);
    CHECK(bad.status == 400);
    CHECK_FALSE(importProfile("", ProfileFormat::Native, "", "gen1").ok);

    // Valid JSON, no phases: validation error.
    ProfileImport invalid = importProfile("{\"name\":\"x\",\"phases\":[]}", ProfileFormat::Native, "", "gen1");
    CHECK_FALSE(invalid.ok);
}

TEST_CASE("importProfile accepts an exported profile and applies ids") {
    const Profile def = builtinDefaultProfile();
    const std::string json = exportProfile(def, ProfileFormat::Native);
    ProfileImport r = importProfile(json, ProfileFormat::Native, "mine", "gen1");
    REQUIRE(r.ok);
    CHECK(r.profile.id == "mine");
    CHECK(importProfile(json, ProfileFormat::Native, "bad id!", "gen1").ok == false);

    ProfileImport m = importProfile(exportProfile(def, ProfileFormat::Meticulous), ProfileFormat::Meticulous, "", "gen2");
    REQUIRE(m.ok);
    CHECK_FALSE(m.profile.id.empty());
}

TEST_CASE("snapshot JSON carries the live fields") {
    ControlSnapshot s;
    s.state = ShotPhase::Running;
    s.pressureBar = 9.0f;
    const std::string j = snapshotJson(s);
    CHECK(j.find("\"type\":\"snapshot\"") != std::string::npos);
    CHECK(j.find("\"state\":\"running\"") != std::string::npos);
    CHECK(j.find("\"pressureBar\":9") != std::string::npos);
}

TEST_CASE("shot record JSON includes samples when asked") {
    ShotRecord r;
    r.id = "s1";
    ShotSample smp;
    smp.tMs = 100;
    r.samples.push_back(smp);
    CHECK(shotRecordJson(r, false).find("samples") == std::string::npos);
    const std::string full = shotRecordJson(r, true);
    CHECK(full.find("\"samples\":[{\"tMs\":100") != std::string::npos);
    CHECK(full.back() == '}');
}
