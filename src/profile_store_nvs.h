// Firmware-only ProfileStore: Profile and Shot_Record JSON in LittleFS, scalars in NVS.
// Not compiled for the native test environment.
#pragma once

#include "profile_store.h"

namespace espresso {

class NvsProfileStore : public ProfileStore {
public:
    // Mounts LittleFS (formatting on first use) and opens the NVS namespace.
    // False means the store is unusable; every call then fails or returns defaults.
    bool begin();

    bool save(const Profile& profile) override;
    bool load(const std::string& id, Profile& out) override;
    bool remove(const std::string& id) override;
    std::vector<ProfileSummary> list() override;

    bool setActive(const std::string& id) override;
    bool loadActive(Profile& out) override;

    bool saveDripLag(float seconds) override;
    float loadDripLag() override;
    bool saveGain(float gain) override;
    float loadGain() override;

    bool appendShotRecord(const ShotRecord& record) override;
    std::vector<ShotRecord> listShotRecords() override;

private:
    bool ready_ = false;
};

}  // namespace espresso
