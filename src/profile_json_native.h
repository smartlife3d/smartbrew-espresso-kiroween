// Native Controller profile JSON parser and printer (ArduinoJson).
// No Arduino includes: builds for firmware and for native tests.
#pragma once
#include <cstddef>
#include <string>
#include <vector>
#include "profile.h"
namespace espresso {

struct ProfileParseResult {
    bool ok = false;
    Profile profile;
    // Empty when ok. Describes the failure.
    std::string error;
    // True when the input is not valid JSON. errorPosition is then the byte offset (0-based)
    // at which the parser stopped. False for valid JSON that does not match the schema.
    bool syntaxError = false;
    size_t errorPosition = 0;
    // Unrecognized fields that were skipped. Top-level fields appear by name, nested ones by
    // path, e.g. "phases[1].color" or "phases[0].exitTriggers[0].note".
    std::vector<std::string> ignoredFields;
};

// Parses the native format. Unknown fields never cause failure; they are listed in ignoredFields.
// Does not run validate(); the caller decides whether to validate.
ProfileParseResult parseNativeProfile(const std::string& json);

// Prints the native format (compact JSON). Always succeeds.
std::string printNativeProfile(const Profile& profile);

}  // namespace espresso
