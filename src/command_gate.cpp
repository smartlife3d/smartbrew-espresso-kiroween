#include "command_gate.h"

namespace espresso {

bool TokenAuth::isValid(const std::string& presented) const {
    if (token_.empty() || presented.size() != token_.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < token_.size(); ++i) {
        diff |= static_cast<unsigned char>(token_[i] ^ presented[i]);
    }
    return diff == 0;
}

GateResult checkCommand(GatedCommand cmd, const TokenAuth& auth, const std::string& presentedToken,
                        const GateState& state, FaultStateMachine& faults) {
    if (!auth.isValid(presentedToken)) return GateResult::InvalidToken;

    switch (cmd) {
        case GatedCommand::ChangeSettings:
            return GateResult::Accepted;

        case GatedCommand::UpdateFirmware:
            if (state.shotRunning) return GateResult::ShotRunning;
            return GateResult::Accepted;

        case GatedCommand::StartShot:
            if (state.updateInProgress) return GateResult::UpdateInProgress;
            if (state.shotRunning) return GateResult::ShotRunning;
            if (faults.state() == FaultState::Latched) return GateResult::FaultLatched;
            if (!faults.evaluateShotRequest(state.prebrewPassed)) {
                return faults.blocksShots() ? GateResult::FaultLatched : GateResult::PrebrewFailed;
            }
            if (!state.prebrewPassed) return GateResult::PrebrewFailed;
            return GateResult::Accepted;
    }
    return GateResult::InvalidToken;
}

}  // namespace espresso
