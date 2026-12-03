// In-memory ProfileStore for host tests and control-loop fakes. Header-only, no Arduino includes.
#pragma once

#include <algorithm>
#include <deque>
#include <map>

#include "profile_store.h"

namespace espresso {

class InMemoryProfileStore : public ProfileStore {
public:
    // Simulates a failing flash write. While set, every mutating call returns false and
    // leaves the stored data unchanged.
    void setWriteFailure(bool fail) { failWrites_ = fail; }
    // Simulates a corrupted or unreadable active Profile entry.
    void setLoadFailure(bool fail) { failLoads_ = fail; }

    bool save(const Profile& profile) override {
        if (failWrites_ || !isValidProfileId(profile.id)) return false;
        const bool exists = profiles_.count(profile.id) != 0;
        if (!exists && profiles_.size() >= kMaxStoredProfiles) return false;
        profiles_[profile.id] = profile;
        return true;
    }

    bool load(const std::string& id, Profile& out) override {
        if (failLoads_) return false;
        auto it = profiles_.find(id);
        if (it == profiles_.end()) return false;
        out = it->second;
        return true;
    }

    bool remove(const std::string& id) override {
        if (failWrites_ || profiles_.count(id) == 0) return false;
        profiles_.erase(id);
        if (activeId_ == id) activeId_.clear();
        return true;
    }

    std::vector<ProfileSummary> list() override {
        std::vector<ProfileSummary> out;
        for (const auto& kv : profiles_) out.push_back({kv.first, kv.second.name});
        return out;
    }

    bool setActive(const std::string& id) override {
        if (failWrites_ || profiles_.count(id) == 0) return false;
        activeId_ = id;
        return true;
    }

    bool loadActive(Profile& out) override {
        if (!activeId_.empty() && load(activeId_, out)) return true;
        out = builtinDefaultProfile();
        return false;
    }

    bool saveDripLag(float seconds) override {
        if (failWrites_) return false;
        dripLag_ = seconds;
        hasDripLag_ = true;
        return true;
    }
    float loadDripLag() override { return hasDripLag_ ? dripLag_ : defaultDripLag(); }

    bool saveGain(float gain) override {
        if (failWrites_) return false;
        gain_ = gain;
        hasGain_ = true;
        return true;
    }
    float loadGain() override { return hasGain_ ? gain_ : defaultGain(); }

    bool appendShotRecord(const ShotRecord& record) override {
        if (failWrites_) return false;
        shots_.push_back(record);
        while (shots_.size() > kShotRecordCapacity) shots_.pop_front();
        return true;
    }

    std::vector<ShotRecord> listShotRecords() override {
        return std::vector<ShotRecord>(shots_.begin(), shots_.end());
    }

private:
    std::map<std::string, Profile> profiles_;
    std::string activeId_;
    float dripLag_ = 0.0f;
    float gain_ = 0.0f;
    bool hasDripLag_ = false;
    bool hasGain_ = false;
    std::deque<ShotRecord> shots_;
    bool failWrites_ = false;
    bool failLoads_ = false;
};

}  // namespace espresso
