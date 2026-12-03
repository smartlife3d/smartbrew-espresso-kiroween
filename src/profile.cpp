#include "profile.h"

#include <cstdio>

#include "ramp.h"

namespace espresso {

namespace {

bool compare(Comparison cmp, float measured, float threshold) {
    return cmp == Comparison::GreaterEqual ? measured >= threshold : measured <= threshold;
}

bool triggerMet(const ExitTrigger& t, const SensorSnapshot& s, uint32_t msIntoPhase) {
    switch (t.type) {
        case TriggerType::Time:
            return compare(t.comparison, static_cast<float>(msIntoPhase), t.value);
        case TriggerType::Pressure:
            return compare(t.comparison, s.pressureBar, t.value);
        case TriggerType::Flow:
            return compare(t.comparison, s.flowEstimateMlS, t.value);
        case TriggerType::Weight:
            return compare(t.comparison, s.weightGrams, t.value);
    }
    return false;
}

std::string phaseLabel(const Phase& p, size_t index) {
    std::string label = "Phase " + std::to_string(index + 1);
    if (!p.name.empty()) label += " '" + p.name + "'";
    return label;
}

std::string fmt(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(v));
    return buf;
}

struct Range {
    float lo;
    float hi;
    const char* what;
    const char* unit;
};

ValidationResult fail(std::string msg) {
    ValidationResult r;
    r.ok = false;
    r.error = std::move(msg);
    return r;
}

}  // namespace

PhaseTarget currentTarget(const Profile& profile, int phaseIndex, uint32_t msIntoPhase) {
    PhaseTarget out;
    if (phaseIndex < 0 || static_cast<size_t>(phaseIndex) >= profile.phases.size()) return out;
    const Phase& p = profile.phases[static_cast<size_t>(phaseIndex)];
    out.type = p.type;
    if (p.type == PhaseType::Pause) return out;
    out.value = shapeRamp(p.rampShape, p.targetStart, p.targetEnd, msIntoPhase, p.rampDurationMs);
    return out;
}

bool exitTriggered(const Phase& phase, const SensorSnapshot& snapshot, uint32_t msIntoPhase) {
    for (const ExitTrigger& t : phase.exitTriggers) {
        if (triggerMet(t, snapshot, msIntoPhase)) return true;
    }
    return false;
}

PhaseStep evaluatePhase(const Profile& profile, int phaseIndex, const SensorSnapshot& snapshot,
                        uint32_t msIntoPhase) {
    if (phaseIndex < 0 || static_cast<size_t>(phaseIndex) >= profile.phases.size()) {
        return PhaseStep::EndShot;
    }
    const size_t idx = static_cast<size_t>(phaseIndex);
    if (!exitTriggered(profile.phases[idx], snapshot, msIntoPhase)) return PhaseStep::Continue;
    return idx + 1 < profile.phases.size() ? PhaseStep::NextPhase : PhaseStep::EndShot;
}

ValidationResult validate(const Profile& profile, const TargetLimits& limits) {
    const size_t n = profile.phases.size();
    if (n < static_cast<size_t>(kMinPhases) || n > static_cast<size_t>(kMaxPhases)) {
        return fail("Profile has " + std::to_string(n) + " phases; the limit is " +
                    std::to_string(kMinPhases) + " to " + std::to_string(kMaxPhases) + " phases");
    }

    for (size_t i = 0; i < n; ++i) {
        const Phase& p = profile.phases[i];

        if (i + 1 < n && p.exitTriggers.empty()) {
            return fail(phaseLabel(p, i) + " has no exit trigger and is not the last phase");
        }

        if (p.type == PhaseType::Pause) continue;

        Range r{};
        switch (p.type) {
            case PhaseType::Pressure:
                r = {limits.pressureMinBar, limits.pressureMaxBar, "pressure", "bar"};
                break;
            case PhaseType::Flow:
                r = {limits.flowMinMlS, limits.flowMaxMlS, "flow", "ml/s"};
                break;
            default:
                r = {limits.powerMinPercent, limits.powerMaxPercent, "power", "%"};
                break;
        }

        const struct {
            const char* field;
            float value;
        } targets[] = {{"targetStart", p.targetStart}, {"targetEnd", p.targetEnd}};
        for (const auto& t : targets) {
            // Negated form also rejects NaN.
            if (!(t.value >= r.lo && t.value <= r.hi)) {
                return fail(phaseLabel(p, i) + ": " + t.field + " " + fmt(t.value) + " " + r.unit +
                            " is outside the " + r.what + " limit of " + fmt(r.lo) + " to " +
                            fmt(r.hi) + " " + r.unit);
            }
        }
    }
    return ValidationResult();
}

}  // namespace espresso
