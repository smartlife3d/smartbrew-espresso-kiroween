// Meticulous profile JSON parser and printer (ArduinoJson).
// Format: https://github.com/MeticulousHome/espresso-profile-schema
// No Arduino includes: builds for firmware and for native tests.
//
// Mapping to the Controller Profile model:
//   name, id            <-> Profile::name, Profile::id
//   final_weight (g)    <-> Profile::targetYieldGrams (absent or 0 means no target yield)
//   stages[]            <-> Profile::phases
//   stage.name/type     <-> Phase::name/type (pressure, flow, power)
//   dynamics.points     <-> targetStart (first y), targetEnd (last y), rampDurationMs
//                           (last x minus first x, seconds). Only "over": "time" is supported.
//   dynamics.interpolation <-> rampShape: none = Step, linear = Linear, curve = EaseInOut
//   exit_triggers[]     <-> Phase::exitTriggers (time in seconds there, ms here).
//                           Types piston_position, power and user_interaction have no
//                           equivalent and are listed as ignored.
//   "$key" values are resolved against the top-level "variables" array.
//
// Controller-only information is carried in extension fields that the printer writes and the
// parser reads back, so print -> parse is lossless:
//   "x_drip_lag_override_s" (profile), "x_pause": true (stage; Pause is printed as a power
//   stage), "x_ramp_shape" (dynamics; exact ease-in / ease-out / ease-in-out shape).
//
// Fields with no equivalent (author, display, limits, intermediate dynamics points, ...) are
// returned in ProfileParseResult::ignoredFields. The boilerplate that the printer writes to
// satisfy the schema (author, author_id, temperature) is not reported when it is unchanged.
#pragma once
#include <string>
#include "profile_json_native.h"  // ProfileParseResult
namespace espresso {

// Parses the Meticulous format. Does not run validate().
ProfileParseResult parseMeticulousProfile(const std::string& json);

// Prints the Meticulous format (compact JSON). Always succeeds.
std::string printMeticulousProfile(const Profile& profile);

}  // namespace espresso
