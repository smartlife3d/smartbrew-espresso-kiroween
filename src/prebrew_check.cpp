#include "prebrew_check.h"

#include <cmath>

namespace espresso {

namespace {
PrebrewResult fail(PrebrewItem item, bool pending = false) {
    PrebrewResult r;
    r.passed = false;
    r.failed = item;
    r.tarePending = pending;
    return r;
}
}  // namespace

PrebrewResult runPrebrewCheck(const SensorSnapshot& snap, const Profile& profile,
                              uint32_t tareElapsedMs, const PrebrewConfig& cfg) {
    const float f = snap.lineFrequencyHz;
    if (!(f >= cfg.minFrequencyHz && f <= cfg.maxFrequencyHz)) {
        return fail(PrebrewItem::MainsFrequency);
    }

    const float p = snap.pressureBar;
    if (!snap.pressureInValidRange || !(p >= 0.0f && p <= cfg.maxRestPressureBar)) {
        return fail(PrebrewItem::Pressure);
    }

    if (profile.targetYieldGrams > 0.0f) {
        if (!snap.scaleConnected) return fail(PrebrewItem::ScaleConnected);

        const bool inTolerance = std::fabs(snap.weightGrams) <= cfg.tareToleranceG;
        if (!inTolerance || tareElapsedMs > cfg.tareTimeoutMs) {
            return fail(PrebrewItem::Tare, !inTolerance && tareElapsedMs < cfg.tareTimeoutMs);
        }
    }

    PrebrewResult ok;
    ok.passed = true;
    return ok;
}

const char* prebrewItemName(PrebrewItem item) {
    switch (item) {
        case PrebrewItem::MainsFrequency: return "mains_frequency";
        case PrebrewItem::Pressure: return "pressure";
        case PrebrewItem::ScaleConnected: return "scale_connected";
        case PrebrewItem::Tare: return "tare";
        default: return "none";
    }
}

}  // namespace espresso
