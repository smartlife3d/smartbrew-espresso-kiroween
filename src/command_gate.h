#pragma once

// Command gate for the Network task. Pure logic, no Arduino includes.
// Requirements 9.6, 9.8 (fault blocks shots), 10.2 (no shot during update),
// 10.3 (no update during shot), 11.10, 13.4, 13.5 (token-gated commands).
//
// A command is checked here before it is forwarded to the Control_Loop queue.
// A refused command changes no state, except that a Shot-start request in the
// ClearedPendingRecheck fault state follows FaultStateMachine::evaluateShotRequest.

#include <cstdint>
#include <string>

#include "safety.h"

namespace espresso {

enum class GatedCommand : uint8_t { StartShot, ChangeSettings, UpdateFirmware };

enum class GateResult : uint8_t {
    Accepted,
    InvalidToken,     // missing or wrong token (401)
    FaultLatched,     // fault latched or awaiting recheck (Req 9.6, 9.8)
    UpdateInProgress, // firmware update running (Req 10.2)
    ShotRunning,      // shot running (Req 10.3)
    PrebrewFailed     // Pre-brew_Check failed
};

// Single shared-secret token issued after a password check (Req 13.4).
class TokenAuth {
public:
    // Stores the issued token. An empty token means none is issued.
    void setToken(const std::string& token) { token_ = token; }
    void clear() { token_.clear(); }
    // True only when a token is issued and `presented` matches it exactly.
    // Comparison time does not depend on where the strings differ.
    bool isValid(const std::string& presented) const;

private:
    std::string token_;
};

struct GateState {
    bool shotRunning = false;
    bool updateInProgress = false;
    bool prebrewPassed = false;
};

// Decides whether `cmd` may be forwarded. `faults` is only mutated for
// StartShot when the token is valid and no update is running.
GateResult checkCommand(GatedCommand cmd, const TokenAuth& auth, const std::string& presentedToken,
                        const GateState& state, FaultStateMachine& faults);

inline bool isAccepted(GateResult r) { return r == GateResult::Accepted; }

}  // namespace espresso
