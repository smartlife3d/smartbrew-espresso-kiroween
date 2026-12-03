#include "profile_json_native.h"
#include <ArduinoJson.h>
#include <cstring>

namespace espresso {
namespace {

// Byte source that counts consumed bytes, so a syntax error can be located.
class CountingReader {
public:
    explicit CountingReader(const std::string& s) : s_(s) {}
    int read() { return pos_ < s_.size() ? static_cast<unsigned char>(s_[pos_++]) : -1; }
    size_t readBytes(char* buf, size_t n) {
        size_t avail = s_.size() - pos_;
        if (n > avail) n = avail;
        std::memcpy(buf, s_.data() + pos_, n);
        pos_ += n;
        return n;
    }
    size_t consumed() const { return pos_; }
    size_t size() const { return s_.size(); }

private:
    const std::string& s_;
    size_t pos_ = 0;
};

struct Name {
    const char* text;
    int value;
};

const Name kPhaseTypes[] = {{"pressure", (int)PhaseType::Pressure},
                            {"flow", (int)PhaseType::Flow},
                            {"power", (int)PhaseType::Power},
                            {"pause", (int)PhaseType::Pause}};
const Name kRampShapes[] = {{"step", (int)RampShape::Step},
                            {"linear", (int)RampShape::Linear},
                            {"ease-in", (int)RampShape::EaseIn},
                            {"ease-out", (int)RampShape::EaseOut},
                            {"ease-in-out", (int)RampShape::EaseInOut}};
const Name kTriggerTypes[] = {{"time", (int)TriggerType::Time},
                              {"pressure", (int)TriggerType::Pressure},
                              {"flow", (int)TriggerType::Flow},
                              {"weight", (int)TriggerType::Weight}};
const Name kComparisons[] = {{">=", (int)Comparison::GreaterEqual},
                             {"<=", (int)Comparison::LessEqual}};

template <size_t N>
bool lookup(const Name (&table)[N], const char* s, int& out) {
    for (const Name& n : table) {
        if (std::strcmp(n.text, s) == 0) {
            out = n.value;
            return true;
        }
    }
    return false;
}

template <size_t N>
const char* nameOf(const Name (&table)[N], int v) {
    for (const Name& n : table)
        if (n.value == v) return n.text;
    return table[0].text;
}

struct Ctx {
    std::string error;
    std::vector<std::string>* ignored;
};

bool fail(Ctx& c, const std::string& msg) {
    c.error = msg;
    return false;
}

// Reads an optional string. Returns false (with error) only if present with the wrong type.
bool readString(Ctx& c, JsonObjectConst o, const char* key, const std::string& path, std::string& out) {
    JsonVariantConst v = o[key];
    if (v.isNull()) return true;
    if (!v.is<const char*>()) return fail(c, "field '" + path + key + "' must be a string");
    out = v.as<const char*>();
    return true;
}

bool readNumber(Ctx& c, JsonObjectConst o, const char* key, const std::string& path, float& out) {
    JsonVariantConst v = o[key];
    if (v.isNull()) return true;
    if (!v.is<float>()) return fail(c, "field '" + path + key + "' must be a number");
    out = v.as<float>();
    return true;
}

bool readUint(Ctx& c, JsonObjectConst o, const char* key, const std::string& path, uint32_t& out) {
    JsonVariantConst v = o[key];
    if (v.isNull()) return true;
    if (!v.is<float>() || v.as<double>() < 0.0 || v.as<double>() > 4294967295.0)
        return fail(c, "field '" + path + key + "' must be a non-negative integer");
    out = static_cast<uint32_t>(v.as<double>());
    return true;
}

template <size_t N>
bool readEnum(Ctx& c, JsonObjectConst o, const char* key, const std::string& path, const Name (&table)[N],
              bool required, int& out) {
    JsonVariantConst v = o[key];
    if (v.isNull()) return required ? fail(c, "missing field '" + path + key + "'") : true;
    if (!v.is<const char*>()) return fail(c, "field '" + path + key + "' must be a string");
    if (!lookup(table, v.as<const char*>(), out))
        return fail(c, "field '" + path + key + "' has unknown value '" + v.as<const char*>() + "'");
    return true;
}

void noteUnknown(Ctx& c, JsonObjectConst o, const std::string& path, const char* const* known, size_t n) {
    for (JsonPairConst kv : o) {
        bool isKnown = false;
        for (size_t i = 0; i < n; ++i)
            if (std::strcmp(kv.key().c_str(), known[i]) == 0) isKnown = true;
        if (!isKnown) c.ignored->push_back(path + kv.key().c_str());
    }
}

bool parseTrigger(Ctx& c, JsonVariantConst v, const std::string& path, ExitTrigger& t) {
    if (!v.is<JsonObjectConst>()) return fail(c, "'" + path + "' must be an object");
    JsonObjectConst o = v.as<JsonObjectConst>();
    std::string p = path + ".";
    int e = 0;
    if (!readEnum(c, o, "type", p, kTriggerTypes, true, e)) return false;
    t.type = static_cast<TriggerType>(e);
    e = (int)Comparison::GreaterEqual;
    if (!readEnum(c, o, "comparison", p, kComparisons, false, e)) return false;
    t.comparison = static_cast<Comparison>(e);
    if (o["value"].isNull()) return fail(c, "missing field '" + p + "value'");
    if (!readNumber(c, o, "value", p, t.value)) return false;
    static const char* const known[] = {"type", "comparison", "value"};
    noteUnknown(c, o, p, known, 3);
    return true;
}

bool parsePhase(Ctx& c, JsonVariantConst v, const std::string& path, Phase& ph) {
    if (!v.is<JsonObjectConst>()) return fail(c, "'" + path + "' must be an object");
    JsonObjectConst o = v.as<JsonObjectConst>();
    std::string p = path + ".";
    int e = 0;
    if (!readString(c, o, "name", p, ph.name)) return false;
    if (!readEnum(c, o, "type", p, kPhaseTypes, true, e)) return false;
    ph.type = static_cast<PhaseType>(e);
    if (!readNumber(c, o, "targetStart", p, ph.targetStart)) return false;
    if (!readNumber(c, o, "targetEnd", p, ph.targetEnd)) return false;
    e = (int)RampShape::Linear;
    if (!readEnum(c, o, "rampShape", p, kRampShapes, false, e)) return false;
    ph.rampShape = static_cast<RampShape>(e);
    if (!readUint(c, o, "rampDurationMs", p, ph.rampDurationMs)) return false;
    JsonVariantConst trig = o["exitTriggers"];
    if (!trig.isNull()) {
        if (!trig.is<JsonArrayConst>()) return fail(c, "field '" + p + "exitTriggers' must be an array");
        size_t i = 0;
        for (JsonVariantConst tv : trig.as<JsonArrayConst>()) {
            ExitTrigger t;
            if (!parseTrigger(c, tv, p + "exitTriggers[" + std::to_string(i) + "]", t)) return false;
            ph.exitTriggers.push_back(t);
            ++i;
        }
    }
    static const char* const known[] = {"name",      "type",           "targetStart", "targetEnd",
                                        "rampShape", "rampDurationMs", "exitTriggers"};
    noteUnknown(c, o, p, known, 7);
    return true;
}

bool parseRoot(Ctx& c, JsonVariantConst root, Profile& out) {
    if (!root.is<JsonObjectConst>()) return fail(c, "profile must be a JSON object");
    JsonObjectConst o = root.as<JsonObjectConst>();
    if (!readString(c, o, "id", "", out.id)) return false;
    if (!readString(c, o, "name", "", out.name)) return false;
    if (!readNumber(c, o, "targetYieldGrams", "", out.targetYieldGrams)) return false;
    if (!readNumber(c, o, "dripLagOverrideSeconds", "", out.dripLagOverrideSeconds)) return false;
    JsonVariantConst phases = o["phases"];
    if (phases.isNull()) return fail(c, "missing field 'phases'");
    if (!phases.is<JsonArrayConst>()) return fail(c, "field 'phases' must be an array");
    size_t i = 0;
    for (JsonVariantConst pv : phases.as<JsonArrayConst>()) {
        Phase ph;
        if (!parsePhase(c, pv, "phases[" + std::to_string(i) + "]", ph)) return false;
        out.phases.push_back(std::move(ph));
        ++i;
    }
    static const char* const known[] = {"id", "name", "targetYieldGrams", "dripLagOverrideSeconds", "phases"};
    noteUnknown(c, o, "", known, 5);
    return true;
}

}  // namespace

ProfileParseResult parseNativeProfile(const std::string& json) {
    ProfileParseResult r;
    JsonDocument doc;
    CountingReader reader(json);
    DeserializationError err = deserializeJson(doc, reader);
    if (err) {
        r.syntaxError = true;
        // The parser holds one byte of lookahead, so the offending byte is the one before the
        // read cursor, except at end of input where the position is the input length.
        size_t used = reader.consumed();
        if (err == DeserializationError::IncompleteInput)
            r.errorPosition = reader.size();
        else
            r.errorPosition = used > 0 ? used - 1 : 0;
        r.error = std::string("invalid JSON at position ") + std::to_string(r.errorPosition) + ": " + err.c_str();
        return r;
    }
    Ctx c;
    c.ignored = &r.ignoredFields;
    if (!parseRoot(c, doc.as<JsonVariantConst>(), r.profile)) {
        r.error = c.error;
        r.profile = Profile();
        return r;
    }
    r.ok = true;
    return r;
}

std::string printNativeProfile(const Profile& p) {
    JsonDocument doc;
    doc["id"] = p.id;
    doc["name"] = p.name;
    doc["targetYieldGrams"] = p.targetYieldGrams;
    if (p.dripLagOverrideSeconds < 0.0f)
        doc["dripLagOverrideSeconds"] = nullptr;
    else
        doc["dripLagOverrideSeconds"] = p.dripLagOverrideSeconds;
    JsonArray phases = doc["phases"].to<JsonArray>();
    for (const Phase& ph : p.phases) {
        JsonObject o = phases.add<JsonObject>();
        o["name"] = ph.name;
        o["type"] = nameOf(kPhaseTypes, (int)ph.type);
        o["targetStart"] = ph.targetStart;
        o["targetEnd"] = ph.targetEnd;
        o["rampShape"] = nameOf(kRampShapes, (int)ph.rampShape);
        o["rampDurationMs"] = ph.rampDurationMs;
        JsonArray trig = o["exitTriggers"].to<JsonArray>();
        for (const ExitTrigger& t : ph.exitTriggers) {
            JsonObject to = trig.add<JsonObject>();
            to["type"] = nameOf(kTriggerTypes, (int)t.type);
            to["comparison"] = nameOf(kComparisons, (int)t.comparison);
            to["value"] = t.value;
        }
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

}  // namespace espresso
