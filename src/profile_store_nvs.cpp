// Firmware-only. The whole file is skipped when building for the host.
#if defined(ARDUINO) && !defined(NATIVE_TEST)

#include "profile_store_nvs.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Preferences.h>

#include "profile_json_native.h"

namespace espresso {

namespace {

constexpr const char* kNvsNamespace = "smartbrew";
constexpr const char* kKeyActive = "active";
constexpr const char* kKeyDripLag = "dripLag";
constexpr const char* kKeyGain = "gain";
constexpr const char* kKeyShotSeq = "shotSeq";  // total records ever appended (uint32)

constexpr const char* kProfileDir = "/profiles";
constexpr const char* kShotDir = "/shots";

Preferences prefs;

std::string profilePath(const std::string& id) { return std::string(kProfileDir) + "/" + id + ".json"; }
std::string shotPath(uint32_t slot) { return std::string(kShotDir) + "/" + std::to_string(slot) + ".json"; }

// Writes to a temporary file, verifies the byte count after close, then replaces the target.
// Returns true only when the data is fully on flash under the final name.
bool writeFileAtomic(const std::string& path, const std::string& data) {
    const std::string tmp = path + ".tmp";
    {
        File f = LittleFS.open(tmp.c_str(), FILE_WRITE);
        if (!f) return false;
        const size_t written = f.write(reinterpret_cast<const uint8_t*>(data.data()), data.size());
        f.flush();
        f.close();
        if (written != data.size()) {
            LittleFS.remove(tmp.c_str());
            return false;
        }
    }
    if (LittleFS.exists(path.c_str())) LittleFS.remove(path.c_str());
    if (!LittleFS.rename(tmp.c_str(), path.c_str())) {
        LittleFS.remove(tmp.c_str());
        return false;
    }
    return true;
}

bool readFile(const std::string& path, std::string& out) {
    File f = LittleFS.open(path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) return false;
    out.clear();
    out.reserve(f.size());
    while (f.available()) out.push_back(static_cast<char>(f.read()));
    f.close();
    return true;
}

bool endsWith(const std::string& s, const char* suffix) {
    const size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Names of "<id>.json" files in the profile directory (ids, without extension).
std::vector<std::string> storedProfileIds() {
    std::vector<std::string> ids;
    File dir = LittleFS.open(kProfileDir);
    if (!dir || !dir.isDirectory()) return ids;
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        std::string name = f.name();
        const size_t slash = name.find_last_of('/');
        if (slash != std::string::npos) name = name.substr(slash + 1);
        if (!f.isDirectory() && endsWith(name, ".json")) ids.push_back(name.substr(0, name.size() - 5));
    }
    return ids;
}

const char* endReasonName(ShotEndReason r) {
    switch (r) {
        case ShotEndReason::ExitTrigger: return "exit_trigger";
        case ShotEndReason::PredictiveCutoff: return "predictive_cutoff";
        case ShotEndReason::MaxTime: return "max_time";
        case ShotEndReason::UserStop: return "user_stop";
        case ShotEndReason::Fault: return "fault";
        case ShotEndReason::ButtonPress: return "button_press";
    }
    return "exit_trigger";
}

ShotEndReason endReasonFromName(const char* s) {
    if (!s) return ShotEndReason::ExitTrigger;
    const std::string n = s;
    if (n == "predictive_cutoff") return ShotEndReason::PredictiveCutoff;
    if (n == "max_time") return ShotEndReason::MaxTime;
    if (n == "user_stop") return ShotEndReason::UserStop;
    if (n == "fault") return ShotEndReason::Fault;
    if (n == "button_press") return ShotEndReason::ButtonPress;
    return ShotEndReason::ExitTrigger;
}

std::string printShotRecord(const ShotRecord& r) {
    JsonDocument doc;
    doc["id"] = r.id;
    doc["profileId"] = r.profileId;
    doc["profileName"] = r.profileName;
    doc["startedAtMs"] = r.startedAtMs;
    doc["durationMs"] = r.durationMs;
    doc["finalYieldGrams"] = r.finalYieldGrams;
    doc["hadWeightData"] = r.hadWeightData;
    doc["endReason"] = endReasonName(r.endReason);
    doc["faultCode"] = static_cast<int>(r.faultCode);
    JsonArray samples = doc["samples"].to<JsonArray>();
    for (const ShotSample& s : r.samples) {
        JsonObject o = samples.add<JsonObject>();
        o["tMs"] = s.tMs;
        o["pressureBar"] = s.pressureBar;
        o["flowMlS"] = s.flowMlS;
        o["weightG"] = s.weightG;
        o["pumpPercent"] = s.pumpPercent;
        o["phaseIndex"] = s.phaseIndex;
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

bool parseShotRecord(const std::string& json, ShotRecord& r) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return false;
    r = ShotRecord();
    r.id = doc["id"] | "";
    r.profileId = doc["profileId"] | "";
    r.profileName = doc["profileName"] | "";
    r.startedAtMs = doc["startedAtMs"] | 0u;
    r.durationMs = doc["durationMs"] | 0u;
    r.finalYieldGrams = doc["finalYieldGrams"] | 0.0f;
    r.hadWeightData = doc["hadWeightData"] | false;
    r.endReason = endReasonFromName(doc["endReason"] | "");
    r.faultCode = static_cast<FaultCode>(doc["faultCode"] | 0);
    for (JsonObject o : doc["samples"].as<JsonArray>()) {
        ShotSample s;
        s.tMs = o["tMs"] | 0u;
        s.pressureBar = o["pressureBar"] | 0.0f;
        s.flowMlS = o["flowMlS"] | 0.0f;
        s.weightG = o["weightG"] | 0.0f;
        s.pumpPercent = o["pumpPercent"] | 0.0f;
        s.phaseIndex = o["phaseIndex"] | 0;
        r.samples.push_back(s);
    }
    return true;
}

}  // namespace

bool NvsProfileStore::begin() {
    ready_ = false;
    if (!LittleFS.begin(true)) return false;
    if (!prefs.begin(kNvsNamespace, false)) return false;
    if (!LittleFS.exists(kProfileDir) && !LittleFS.mkdir(kProfileDir)) return false;
    if (!LittleFS.exists(kShotDir) && !LittleFS.mkdir(kShotDir)) return false;
    ready_ = true;
    return true;
}

bool NvsProfileStore::save(const Profile& profile) {
    if (!ready_ || !isValidProfileId(profile.id)) return false;
    const std::vector<std::string> ids = storedProfileIds();
    bool exists = false;
    for (const auto& id : ids) exists = exists || id == profile.id;
    if (!exists && ids.size() >= kMaxStoredProfiles) return false;
    return writeFileAtomic(profilePath(profile.id), printNativeProfile(profile));
}

bool NvsProfileStore::load(const std::string& id, Profile& out) {
    if (!ready_ || !isValidProfileId(id)) return false;
    std::string json;
    if (!readFile(profilePath(id), json)) return false;
    ProfileParseResult r = parseNativeProfile(json);
    if (!r.ok) return false;
    out = r.profile;
    return true;
}

bool NvsProfileStore::remove(const std::string& id) {
    if (!ready_ || !isValidProfileId(id)) return false;
    if (!LittleFS.remove(profilePath(id).c_str())) return false;
    if (prefs.getString(kKeyActive, "") == id.c_str()) prefs.remove(kKeyActive);
    return true;
}

std::vector<ProfileSummary> NvsProfileStore::list() {
    std::vector<ProfileSummary> out;
    if (!ready_) return out;
    for (const auto& id : storedProfileIds()) {
        Profile p;
        if (load(id, p)) out.push_back({id, p.name});
    }
    return out;
}

bool NvsProfileStore::setActive(const std::string& id) {
    if (!ready_ || !isValidProfileId(id) || !LittleFS.exists(profilePath(id).c_str())) return false;
    // putString returns the byte count written (0 on failure).
    return prefs.putString(kKeyActive, id.c_str()) == id.size();
}

bool NvsProfileStore::loadActive(Profile& out) {
    if (ready_) {
        const String active = prefs.getString(kKeyActive, "");
        if (active.length() > 0 && load(active.c_str(), out)) return true;
    }
    out = builtinDefaultProfile();
    return false;
}

bool NvsProfileStore::saveDripLag(float seconds) {
    return ready_ && prefs.putFloat(kKeyDripLag, seconds) == sizeof(float);
}

float NvsProfileStore::loadDripLag() {
    return ready_ && prefs.isKey(kKeyDripLag) ? prefs.getFloat(kKeyDripLag, defaultDripLag()) : defaultDripLag();
}

bool NvsProfileStore::saveGain(float gain) {
    return ready_ && prefs.putFloat(kKeyGain, gain) == sizeof(float);
}

float NvsProfileStore::loadGain() {
    return ready_ && prefs.isKey(kKeyGain) ? prefs.getFloat(kKeyGain, defaultGain()) : defaultGain();
}

bool NvsProfileStore::appendShotRecord(const ShotRecord& record) {
    if (!ready_) return false;
    const uint32_t seq = prefs.getUInt(kKeyShotSeq, 0);
    // The record file is written first; the sequence counter only advances once it is on flash,
    // so a failed write leaves the ring buffer unchanged.
    if (!writeFileAtomic(shotPath(seq % kShotRecordCapacity), printShotRecord(record))) return false;
    return prefs.putUInt(kKeyShotSeq, seq + 1) == sizeof(uint32_t);
}

std::vector<ShotRecord> NvsProfileStore::listShotRecords() {
    std::vector<ShotRecord> out;
    if (!ready_) return out;
    const uint32_t seq = prefs.getUInt(kKeyShotSeq, 0);
    const uint32_t count = seq < kShotRecordCapacity ? seq : static_cast<uint32_t>(kShotRecordCapacity);
    for (uint32_t i = seq - count; i < seq; ++i) {
        std::string json;
        ShotRecord r;
        if (readFile(shotPath(i % kShotRecordCapacity), json) && parseShotRecord(json, r)) out.push_back(r);
    }
    return out;
}

}  // namespace espresso

#endif  // ARDUINO && !NATIVE_TEST
