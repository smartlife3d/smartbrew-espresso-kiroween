#include "profile_json_meticulous.h"
#include <ArduinoJson.h>
#include <cmath>
#include <cstring>
#include <utility>

namespace espresso {
namespace {

constexpr const char* kDefaultAuthor = "smartbrew-espresso";
constexpr const char* kDefaultAuthorId = "00000000-0000-0000-0000-000000000000";
constexpr double kDefaultTemperature = 93.0;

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

// Stage types in the Meticulous schema. Pause is printed as "power" plus x_pause.
const Name kStageTypes[] = {{"pressure", (int)PhaseType::Pressure},
                            {"flow", (int)PhaseType::Flow},
                            {"power", (int)PhaseType::Power}};
const Name kRampShapes[] = {{"step", (int)RampShape::Step},
                            {"linear", (int)RampShape::Linear},
                            {"ease-in", (int)RampShape::EaseIn},
                            {"ease-out", (int)RampShape::EaseOut},
                            {"ease-in-out", (int)RampShape::EaseInOut}};
// Trigger types with an equivalent in the Controller.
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
    std::vector<std::string>* ignored = nullptr;
    std::vector<std::pair<std::string, double>> vars;
};

bool fail(Ctx& c, const std::string& msg) {
    c.error = msg;
    return false;
}

void ignore(Ctx& c, const std::string& path) { c.ignored->push_back(path); }

// Reads a number or a "$variable" reference.
bool resolveNumber(Ctx& c, JsonVariantConst v, const std::string& path, double& out) {
    if (v.is<const char*>()) {
        const char* s = v.as<const char*>();
        if (s[0] == '$') {
            for (const auto& kv : c.vars) {
                if (kv.first == s + 1) {
                    out = kv.second;
                    return true;
                }
            }
            return fail(c, "'" + path + "' references unknown variable '" + s + "'");
        }
        return fail(c, "'" + path + "' must be a number or a $variable reference");
    }
    if (!v.is<double>()) return fail(c, "'" + path + "' must be a number or a $variable reference");
    out = v.as<double>();
    return true;
}

bool readOptString(Ctx& c, JsonObjectConst o, const char* key, const std::string& path, std::string& out) {
    JsonVariantConst v = o[key];
    if (v.isNull()) return true;
    if (!v.is<const char*>()) return fail(c, "field '" + path + key + "' must be a string");
    out = v.as<const char*>();
    return true;
}

void noteUnknown(Ctx& c, JsonObjectConst o, const std::string& path, const char* const* known, size_t n) {
    for (JsonPairConst kv : o) {
        bool isKnown = false;
        for (size_t i = 0; i < n; ++i)
            if (std::strcmp(kv.key().c_str(), known[i]) == 0) isKnown = true;
        if (!isKnown) ignore(c, path + kv.key().c_str());
    }
}

float toFloat(double d) { return static_cast<float>(d); }

bool parseTrigger(Ctx& c, JsonVariantConst v, const std::string& path, ExitTrigger& t, bool& keep) {
    keep = false;
    if (!v.is<JsonObjectConst>()) return fail(c, "'" + path + "' must be an object");
    JsonObjectConst o = v.as<JsonObjectConst>();
    std::string p = path + ".";
    JsonVariantConst typeV = o["type"];
    if (typeV.isNull()) return fail(c, "missing field '" + p + "type'");
    if (!typeV.is<const char*>()) return fail(c, "field '" + p + "type' must be a string");
    int e = 0;
    if (o["value"].isNull()) return fail(c, "missing field '" + p + "value'");
    double value = 0.0;
    bool supported = lookup(kTriggerTypes, typeV.as<const char*>(), e);
    if (!supported) {
        // piston_position, power, user_interaction: no equivalent. Skip the whole trigger.
        ignore(c, path);
        return true;
    }
    if (!resolveNumber(c, o["value"], p + "value", value)) return false;
    t.type = static_cast<TriggerType>(e);
    t.value = t.type == TriggerType::Time ? toFloat(value * 1000.0) : toFloat(value);

    t.comparison = Comparison::GreaterEqual;
    JsonVariantConst cmp = o["comparison"];
    if (!cmp.isNull()) {
        if (!cmp.is<const char*>()) return fail(c, "field '" + p + "comparison' must be a string");
        if (!lookup(kComparisons, cmp.as<const char*>(), e))
            return fail(c, "field '" + p + "comparison' has unknown value '" + cmp.as<const char*>() + "'");
        t.comparison = static_cast<Comparison>(e);
    }

    // The Controller evaluates time against the phase start and everything else as absolute
    // sensor values. A "relative" flag that differs from what the printer writes is not mapped.
    JsonVariantConst rel = o["relative"];
    if (!rel.isNull()) {
        if (!rel.is<bool>()) return fail(c, "field '" + p + "relative' must be a boolean");
        bool expected = t.type == TriggerType::Time;
        if (rel.as<bool>() != expected) ignore(c, p + "relative");
    }
    static const char* const known[] = {"type", "value", "relative", "comparison"};
    noteUnknown(c, o, p, known, 4);
    keep = true;
    return true;
}

bool parseStage(Ctx& c, JsonVariantConst v, const std::string& path, Phase& ph) {
    if (!v.is<JsonObjectConst>()) return fail(c, "'" + path + "' must be an object");
    JsonObjectConst o = v.as<JsonObjectConst>();
    std::string p = path + ".";
    if (!readOptString(c, o, "name", p, ph.name)) return false;

    JsonVariantConst typeV = o["type"];
    if (typeV.isNull()) return fail(c, "missing field '" + p + "type'");
    if (!typeV.is<const char*>()) return fail(c, "field '" + p + "type' must be a string");
    int e = 0;
    if (!lookup(kStageTypes, typeV.as<const char*>(), e))
        return fail(c, "field '" + p + "type' has unknown value '" + typeV.as<const char*>() + "'");
    ph.type = static_cast<PhaseType>(e);
    JsonVariantConst pause = o["x_pause"];
    if (!pause.isNull()) {
        if (!pause.is<bool>()) return fail(c, "field '" + p + "x_pause' must be a boolean");
        if (pause.as<bool>()) ph.type = PhaseType::Pause;
    }

    // Dynamics
    JsonVariantConst dv = o["dynamics"];
    if (dv.isNull()) return fail(c, "missing field '" + p + "dynamics'");
    if (!dv.is<JsonObjectConst>()) return fail(c, "field '" + p + "dynamics' must be an object");
    JsonObjectConst d = dv.as<JsonObjectConst>();
    std::string dp = p + "dynamics.";
    JsonVariantConst over = d["over"];
    if (!over.isNull()) {
        if (!over.is<const char*>()) return fail(c, "field '" + dp + "over' must be a string");
        if (std::strcmp(over.as<const char*>(), "time") != 0)
            return fail(c, "field '" + dp + "over' value '" + over.as<const char*>() + "' is not supported (only 'time')");
    }
    JsonVariantConst pts = d["points"];
    if (pts.isNull()) return fail(c, "missing field '" + dp + "points'");
    if (!pts.is<JsonArrayConst>()) return fail(c, "field '" + dp + "points' must be an array");
    JsonArrayConst pa = pts.as<JsonArrayConst>();
    if (pa.size() == 0) return fail(c, "field '" + dp + "points' must not be empty");
    double firstX = 0, firstY = 0, lastX = 0, lastY = 0;
    size_t idx = 0;
    for (JsonVariantConst pt : pa) {
        std::string ptPath = dp + "points[" + std::to_string(idx) + "]";
        if (!pt.is<JsonArrayConst>() || pt.as<JsonArrayConst>().size() != 2)
            return fail(c, "'" + ptPath + "' must be an array of two values");
        JsonArrayConst pair = pt.as<JsonArrayConst>();
        double x = 0, y = 0;
        if (!resolveNumber(c, pair[0], ptPath + "[0]", x)) return false;
        if (!resolveNumber(c, pair[1], ptPath + "[1]", y)) return false;
        if (idx == 0) {
            firstX = x;
            firstY = y;
        }
        lastX = x;
        lastY = y;
        if (idx > 0 && idx + 1 < pa.size()) ignore(c, ptPath);  // intermediate point
        ++idx;
    }
    ph.targetStart = toFloat(firstY);
    ph.targetEnd = toFloat(lastY);
    double durMs = (lastX - firstX) * 1000.0;
    if (pa.size() == 1) durMs = 0.0;
    if (!(durMs >= 0.0) || durMs > 4294967295.0)
        return fail(c, "field '" + dp + "points' must have non-decreasing x values within range");
    ph.rampDurationMs = static_cast<uint32_t>(std::llround(durMs));

    ph.rampShape = RampShape::Linear;
    JsonVariantConst interp = d["interpolation"];
    if (!interp.isNull()) {
        if (!interp.is<const char*>()) return fail(c, "field '" + dp + "interpolation' must be a string");
        const char* s = interp.as<const char*>();
        if (std::strcmp(s, "none") == 0)
            ph.rampShape = RampShape::Step;
        else if (std::strcmp(s, "linear") == 0)
            ph.rampShape = RampShape::Linear;
        else if (std::strcmp(s, "curve") == 0)
            ph.rampShape = RampShape::EaseInOut;
        else
            return fail(c, "field '" + dp + "interpolation' has unknown value '" + s + "'");
    }
    JsonVariantConst shape = d["x_ramp_shape"];
    if (!shape.isNull()) {
        if (!shape.is<const char*>()) return fail(c, "field '" + dp + "x_ramp_shape' must be a string");
        if (!lookup(kRampShapes, shape.as<const char*>(), e))
            return fail(c, "field '" + dp + "x_ramp_shape' has unknown value '" + shape.as<const char*>() + "'");
        ph.rampShape = static_cast<RampShape>(e);
    }
    static const char* const dynKnown[] = {"points", "over", "interpolation", "x_ramp_shape"};
    noteUnknown(c, d, dp, dynKnown, 4);

    // Exit triggers
    JsonVariantConst trig = o["exit_triggers"];
    if (!trig.isNull()) {
        if (!trig.is<JsonArrayConst>()) return fail(c, "field '" + p + "exit_triggers' must be an array");
        size_t i = 0;
        for (JsonVariantConst tv : trig.as<JsonArrayConst>()) {
            ExitTrigger t;
            bool keep = false;
            if (!parseTrigger(c, tv, p + "exit_triggers[" + std::to_string(i) + "]", t, keep)) return false;
            if (keep) ph.exitTriggers.push_back(t);
            ++i;
        }
    }

    // Limits have no equivalent.
    JsonVariantConst limits = o["limits"];
    if (!limits.isNull()) {
        if (!limits.is<JsonArrayConst>()) return fail(c, "field '" + p + "limits' must be an array");
        if (limits.as<JsonArrayConst>().size() > 0) ignore(c, p + "limits");
    }

    static const char* const known[] = {"name", "key", "type", "dynamics", "exit_triggers", "limits", "x_pause"};
    noteUnknown(c, o, p, known, 7);
    return true;
}

bool parseRoot(Ctx& c, JsonVariantConst root, Profile& out) {
    if (!root.is<JsonObjectConst>()) return fail(c, "profile must be a JSON object");
    JsonObjectConst o = root.as<JsonObjectConst>();
    if (!readOptString(c, o, "id", "", out.id)) return false;
    if (!readOptString(c, o, "name", "", out.name)) return false;

    JsonVariantConst fw = o["final_weight"];
    if (!fw.isNull()) {
        if (!fw.is<double>()) return fail(c, "field 'final_weight' must be a number");
        out.targetYieldGrams = toFloat(fw.as<double>());
    }
    JsonVariantConst dl = o["x_drip_lag_override_s"];
    if (!dl.isNull()) {
        if (!dl.is<double>()) return fail(c, "field 'x_drip_lag_override_s' must be a number");
        out.dripLagOverrideSeconds = toFloat(dl.as<double>());
    }

    // Variables are resolved while parsing and not kept.
    JsonVariantConst vars = o["variables"];
    if (!vars.isNull()) {
        if (!vars.is<JsonArrayConst>()) return fail(c, "field 'variables' must be an array");
        for (JsonVariantConst vv : vars.as<JsonArrayConst>()) {
            if (!vv.is<JsonObjectConst>()) continue;
            JsonObjectConst vo = vv.as<JsonObjectConst>();
            if (vo["key"].is<const char*>() && vo["value"].is<double>())
                c.vars.emplace_back(vo["key"].as<const char*>(), vo["value"].as<double>());
        }
        if (vars.as<JsonArrayConst>().size() > 0) ignore(c, "variables");
    }

    // Schema boilerplate the printer writes is not reported while unchanged.
    JsonVariantConst a = o["author"];
    if (!a.isNull() && !(a.is<const char*>() && std::strcmp(a.as<const char*>(), kDefaultAuthor) == 0))
        ignore(c, "author");
    JsonVariantConst ai = o["author_id"];
    if (!ai.isNull() && !(ai.is<const char*>() && std::strcmp(ai.as<const char*>(), kDefaultAuthorId) == 0))
        ignore(c, "author_id");
    JsonVariantConst t = o["temperature"];
    if (!t.isNull() && !(t.is<double>() && t.as<double>() == kDefaultTemperature)) ignore(c, "temperature");

    JsonVariantConst stages = o["stages"];
    if (stages.isNull()) return fail(c, "missing field 'stages'");
    if (!stages.is<JsonArrayConst>()) return fail(c, "field 'stages' must be an array");
    size_t i = 0;
    for (JsonVariantConst sv : stages.as<JsonArrayConst>()) {
        Phase ph;
        if (!parseStage(c, sv, "stages[" + std::to_string(i) + "]", ph)) return false;
        out.phases.push_back(std::move(ph));
        ++i;
    }
    static const char* const known[] = {"version", "id",    "name",      "final_weight",          "stages",
                                        "variables", "author", "author_id", "temperature",
                                        "x_drip_lag_override_s"};
    noteUnknown(c, o, "", known, 10);
    return true;
}

}  // namespace

ProfileParseResult parseMeticulousProfile(const std::string& json) {
    ProfileParseResult r;
    JsonDocument doc;
    CountingReader reader(json);
    DeserializationError err = deserializeJson(doc, reader);
    if (err) {
        r.syntaxError = true;
        // Same position convention as the native parser: the parser holds one byte of
        // lookahead, and at end of input the position is the input length.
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
        r.ignoredFields.clear();
        return r;
    }
    r.ok = true;
    return r;
}

std::string printMeticulousProfile(const Profile& p) {
    JsonDocument doc;
    doc["version"] = 1;
    doc["name"] = p.name;
    doc["id"] = p.id;
    doc["author"] = kDefaultAuthor;
    doc["author_id"] = kDefaultAuthorId;
    doc["temperature"] = kDefaultTemperature;
    doc["final_weight"] = p.targetYieldGrams > 0.0f ? p.targetYieldGrams : 0.0f;
    if (p.dripLagOverrideSeconds >= 0.0f) doc["x_drip_lag_override_s"] = p.dripLagOverrideSeconds;
    doc["variables"].to<JsonArray>();
    JsonArray stages = doc["stages"].to<JsonArray>();
    size_t n = 0;
    for (const Phase& ph : p.phases) {
        JsonObject s = stages.add<JsonObject>();
        s["name"] = ph.name;
        s["key"] = "stage_" + std::to_string(++n);
        bool pause = ph.type == PhaseType::Pause;
        s["type"] = pause ? "power" : nameOf(kStageTypes, (int)ph.type);
        if (pause) s["x_pause"] = true;

        JsonObject d = s["dynamics"].to<JsonObject>();
        JsonArray pts = d["points"].to<JsonArray>();
        JsonArray p0 = pts.add<JsonArray>();
        p0.add(0);
        p0.add(ph.targetStart);
        JsonArray p1 = pts.add<JsonArray>();
        p1.add(static_cast<double>(ph.rampDurationMs) / 1000.0);
        p1.add(ph.targetEnd);
        d["over"] = "time";
        switch (ph.rampShape) {
            case RampShape::Step:
                d["interpolation"] = "none";
                break;
            case RampShape::Linear:
                d["interpolation"] = "linear";
                break;
            default:
                d["interpolation"] = "curve";
                d["x_ramp_shape"] = nameOf(kRampShapes, (int)ph.rampShape);
                break;
        }

        JsonArray trig = s["exit_triggers"].to<JsonArray>();
        for (const ExitTrigger& t : ph.exitTriggers) {
            JsonObject to = trig.add<JsonObject>();
            bool isTime = t.type == TriggerType::Time;
            to["type"] = nameOf(kTriggerTypes, (int)t.type);
            if (isTime)
                to["value"] = static_cast<double>(t.value) / 1000.0;
            else
                to["value"] = t.value;
            to["relative"] = isTime;
            to["comparison"] = nameOf(kComparisons, (int)t.comparison);
        }
        s["limits"].to<JsonArray>();
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

}  // namespace espresso
