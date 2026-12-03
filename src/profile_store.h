// Profile_Store interface and shared store types. No Arduino includes: builds for firmware and
// native tests. Implementations: InMemoryProfileStore (profile_store_memory.h, host tests) and
// NvsProfileStore (profile_store_nvs.cpp, firmware only).
//
// Contract for every mutating call: it returns true only after the data has been written
// (Req 3.5). On false the previously stored data is unchanged.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "profile.h"
#include "pump_model.h"
#include "types.h"

namespace espresso {

// Minimum Profile capacity is 20 (Req 3.1). Stores accept at least this many.
constexpr size_t kMinStoredProfiles = 20;
constexpr size_t kMaxStoredProfiles = 32;
// Shot_Record ring buffer size (Req 12.4).
constexpr size_t kShotRecordCapacity = 20;
// Profile ids become file names in the NVS/LittleFS store.
constexpr size_t kMaxProfileIdLength = 40;

constexpr const char* kDefaultProfileId = "default";

struct ProfileSummary {
    std::string id;
    std::string name;
};

enum class ShotEndReason : uint8_t {
    ExitTrigger,
    PredictiveCutoff,
    MaxTime,
    UserStop,
    Fault,
    ButtonPress,
};

struct ShotSample {
    uint32_t tMs = 0;
    float pressureBar = 0.0f;
    float flowMlS = 0.0f;
    float weightG = 0.0f;
    float pumpPercent = 0.0f;
    int phaseIndex = 0;
};

struct ShotRecord {
    std::string id;
    std::string profileId;
    std::string profileName;
    uint32_t startedAtMs = 0;
    uint32_t durationMs = 0;
    float finalYieldGrams = 0.0f;
    bool hadWeightData = false;
    ShotEndReason endReason = ShotEndReason::ExitTrigger;
    FaultCode faultCode = FaultCode::None;
    std::vector<ShotSample> samples;
};

// True if the id is non-empty, at most kMaxProfileIdLength characters and uses only
// [A-Za-z0-9_-]. Stores reject other ids so they are safe as file names.
inline bool isValidProfileId(const std::string& id) {
    if (id.empty() || id.size() > kMaxProfileIdLength) return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// Built-in Profile used when the active Profile cannot be loaded (Req 3.4):
// 8 s pre-infusion at 3 bar, then 9 bar until the shot is ended.
inline Profile builtinDefaultProfile() {
    Profile p;
    p.id = kDefaultProfileId;
    p.name = "Default";
    p.targetYieldGrams = 0.0f;
    p.dripLagOverrideSeconds = -1.0f;

    Phase pre;
    pre.name = "Pre-infusion";
    pre.type = PhaseType::Pressure;
    pre.targetStart = 3.0f;
    pre.targetEnd = 3.0f;
    pre.rampShape = RampShape::Linear;
    pre.rampDurationMs = 2000;
    ExitTrigger t;
    t.type = TriggerType::Time;
    t.comparison = Comparison::GreaterEqual;
    t.value = 8000.0f;
    pre.exitTriggers.push_back(t);

    Phase ext;
    ext.name = "Extraction";
    ext.type = PhaseType::Pressure;
    ext.targetStart = 9.0f;
    ext.targetEnd = 9.0f;
    ext.rampShape = RampShape::Linear;
    ext.rampDurationMs = 2000;

    p.phases.push_back(pre);
    p.phases.push_back(ext);
    return p;
}

class ProfileStore {
public:
    virtual ~ProfileStore() = default;

    // Inserts or replaces the Profile with the same id. False if the id is invalid, the store
    // already holds kMaxStoredProfiles other Profiles, or the write fails.
    virtual bool save(const Profile& profile) = 0;
    virtual bool load(const std::string& id, Profile& out) = 0;
    // Deletes a Profile. Clears the active selection if it pointed at this Profile.
    virtual bool remove(const std::string& id) = 0;
    virtual std::vector<ProfileSummary> list() = 0;

    // Persists the active Profile id. False if no stored Profile has this id.
    virtual bool setActive(const std::string& id) = 0;
    // True when the persisted active Profile loaded into out. Otherwise out receives
    // builtinDefaultProfile() and false is returned so the caller can report the failure (Req 3.4).
    virtual bool loadActive(Profile& out) = 0;

    // Learned parameters. load* returns the built-in default when nothing is stored.
    virtual bool saveDripLag(float seconds) = 0;
    virtual float loadDripLag() = 0;
    virtual bool saveGain(float gain) = 0;
    virtual float loadGain() = 0;

    // Appends a record, dropping the oldest once kShotRecordCapacity are held.
    virtual bool appendShotRecord(const ShotRecord& record) = 0;
    // Oldest first, at most kShotRecordCapacity entries.
    virtual std::vector<ShotRecord> listShotRecords() = 0;
};

}  // namespace espresso
