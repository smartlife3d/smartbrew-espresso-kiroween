#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "../../src/profile.cpp"
#include "../../src/pump_model.cpp"
#include "../../src/ramp.cpp"
#include "../../src/profile_store_memory.h"

using namespace espresso;

static Profile make(const std::string& id) {
    Profile p = builtinDefaultProfile();
    p.id = id;
    p.name = "n-" + id;
    return p;
}

TEST_CASE("built-in default profile is valid") {
    CHECK(validate(builtinDefaultProfile()).ok);
}

TEST_CASE("save, load, list and active selection") {
    InMemoryProfileStore s;
    for (int i = 0; i < 20; ++i) CHECK(s.save(make("p" + std::to_string(i))));
    CHECK(s.list().size() == 20);
    CHECK(s.setActive("p7"));
    Profile out;
    CHECK(s.loadActive(out));
    CHECK(out.id == "p7");
    CHECK_FALSE(s.setActive("missing"));
}

TEST_CASE("loadActive falls back to the default profile") {
    InMemoryProfileStore s;
    Profile out;
    CHECK_FALSE(s.loadActive(out));
    CHECK(out.id == kDefaultProfileId);
    s.save(make("a"));
    s.setActive("a");
    s.setLoadFailure(true);
    CHECK_FALSE(s.loadActive(out));
    CHECK(out.id == kDefaultProfileId);
}

TEST_CASE("failed writes report failure and change nothing") {
    InMemoryProfileStore s;
    s.setWriteFailure(true);
    CHECK_FALSE(s.save(make("a")));
    CHECK_FALSE(s.saveGain(1.0f));
    CHECK_FALSE(s.appendShotRecord(ShotRecord()));
    s.setWriteFailure(false);
    CHECK(s.list().empty());
    CHECK(s.loadGain() == defaultGain());
    CHECK(s.listShotRecords().empty());
}

TEST_CASE("scalars persist and shot ring keeps the most recent 20") {
    InMemoryProfileStore s;
    CHECK(s.loadDripLag() == defaultDripLag());
    CHECK(s.saveDripLag(2.4f));
    CHECK(s.loadDripLag() == 2.4f);
    for (int i = 0; i < 25; ++i) {
        ShotRecord r;
        r.id = std::to_string(i);
        CHECK(s.appendShotRecord(r));
    }
    auto v = s.listShotRecords();
    REQUIRE(v.size() == kShotRecordCapacity);
    CHECK(v.front().id == "5");
    CHECK(v.back().id == "24");
}
