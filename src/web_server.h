// Web server: REST API, live WebSocket and Dashboard assets (Requirements 3.4, 4.8, 7.7, 11.1,
// 11.4, 11.7-11.10, 13.4, 13.5, 14.3).
//
// The first part of this header is plain C++ (no Arduino includes) so request validation,
// command gating and JSON building can be tested on the host. The HTTP/WebSocket server class is
// firmware only.
//
// Interaction with the rest of the firmware:
//   - Control_Loop: only through ControlLoop::commands() (single-slot mailbox) and
//     ControlLoop::latestSnapshot(). The server never touches pump, relay or sensors.
//   - Profile_Store: profile CRUD, shot records and selection. The store is not thread-safe, so
//     the server only touches it while the snapshot reports ShotPhase::Idle and answers 409
//     otherwise.
//   - Every refused or invalid request leaves all state unchanged (Req 11.10).
//
// REST API (JSON). Mutating routes need "Authorization: Bearer <token>" (or "X-Auth-Token"),
// obtained from POST /api/login. Stop is the one exception: stopping is always allowed.
//   POST   /api/login                    {"password": "..."}            -> {"token": "..."}
//   GET    /api/state                                                   -> live snapshot
//   GET    /api/profiles                                                -> list and active id
//   POST   /api/profiles[?format=]       body = profile JSON            -> import and save (4.8)
//   GET    /api/profiles/{id}[?format=]                                 -> export
//   PUT    /api/profiles/{id}[?format=]  body = profile JSON            -> import, id forced
//   DELETE /api/profiles/{id}
//   POST   /api/profiles/{id}/select                                    -> set active (3.2)
//   GET    /api/shots, GET /api/shots/{id}                              -> Shot_Records
//   POST   /api/shot/start | /api/shot/stop | /api/tare
//   POST   /api/fault/clear | /api/calibration/reset
// format is "native" (default) or "meticulous".
//
// WebSocket /ws: text frames with JSON.
//   {"type":"snapshot", ...}  at >= 5 Hz while a Shot is active (10 Hz), 2 Hz when idle
//   {"type":"event","event":"prebrew"|"fault"|"profile_load_failed"|"shot_end", ...}
// The socket is read-only. All commands go through REST so they share one validation path.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "command_gate.h"
#include "control_loop.h"
#include "profile.h"
#include "profile_store.h"

namespace espresso {

constexpr size_t kMaxRequestBodyBytes = 16384;
constexpr uint32_t kWsActiveIntervalMs = 100;  // 10 Hz while a Shot is active (Req 11.4)
constexpr uint32_t kWsIdleIntervalMs = 500;

enum class ProfileFormat : uint8_t { Native, Meticulous };

// "native" or "meticulous" (case-sensitive). Empty selects Native. False for anything else.
bool parseProfileFormat(const std::string& name, ProfileFormat& out);

// Token from "Authorization: Bearer <t>" or, when that is absent, the X-Auth-Token value.
std::string extractToken(const std::string& authorizationHeader, const std::string& xAuthToken);

// Maps the Control_Loop snapshot onto the command gate. The Pre-brew_Check itself runs inside the
// Control_Loop before the relay closes (Req 8.1, 13.5), so it is assumed passed here and a failure
// is reported through the snapshot and a "prebrew" event. The fault state machine used by the
// gate is a throwaway copy, so the check never changes Control_Loop state.
GateResult authorizeCommand(GatedCommand cmd, const TokenAuth& auth, const std::string& presentedToken,
                            const ControlSnapshot& snap, bool updateInProgress);

int gateHttpStatus(GateResult result);
const char* gateMessage(GateResult result);

struct ProfileImport {
    bool ok = false;
    int status = 400;
    std::string error;
    bool hasPosition = false;  // true for invalid JSON
    size_t errorPosition = 0;
    Profile profile;
    std::vector<std::string> ignoredFields;
};

// Parses and validates a profile body. Nothing is stored. When forcedId is non-empty it replaces
// the id in the body; otherwise an empty id becomes generatedId. Rejects ids that are not
// valid store ids.
ProfileImport importProfile(const std::string& body, ProfileFormat format, const std::string& forcedId,
                            const std::string& generatedId);

std::string exportProfile(const Profile& profile, ProfileFormat format);

// JSON builders.
const char* shotPhaseName(ShotPhase s);
const char* faultCodeName(FaultCode c);
const char* faultStateName(FaultState s);
const char* startRejectionName(StartRejection r);
const char* shotEndReasonName(ShotEndReason r);
std::string snapshotJson(const ControlSnapshot& snap);
std::string errorJson(const std::string& message);
std::string profileListJson(const std::vector<ProfileSummary>& list, const std::string& activeId);
std::string shotRecordJson(const ShotRecord& rec, bool withSamples);
std::string shotListJson(const std::vector<ShotRecord>& records);
std::string importResultJson(const Profile& profile, const std::vector<std::string>& ignored);

#ifndef NATIVE_TEST
}  // namespace espresso

#include <ESPAsyncWebServer.h>

namespace espresso {

struct WebServerConfig {
    // Required for any gated command. Empty means no token can be issued, so gated commands
    // are always refused.
    std::string password;
    uint16_t port = 80;
};

class WebServer {
public:
    WebServer(ControlLoop& control, ProfileStore& store, const WebServerConfig& cfg);

    // Mounts LittleFS, registers routes and the WebSocket, and starts listening.
    bool begin();
    // Call from the Network task (Arduino loop) at least every 50 ms. Broadcasts snapshots and
    // events and drops dead WebSocket clients.
    void poll(uint32_t nowMs);

    // Set by the OTA module (task 14.3) while a firmware update runs (Req 10.2).
    void setUpdateInProgress(bool v) { updateInProgress_ = v; }
    bool updateInProgress() const { return updateInProgress_; }
    // Exposes the underlying server so OTA can register its route.
    AsyncWebServer& server() { return server_; }
    TokenAuth& auth() { return auth_; }

private:
    void route(AsyncWebServerRequest* req);
    void handleLogin(AsyncWebServerRequest* req, const std::string& body);
    void handleProfiles(AsyncWebServerRequest* req, const std::vector<std::string>& seg,
                        const std::string& body);
    void handleShots(AsyncWebServerRequest* req, const std::vector<std::string>& seg);
    void handleWifi(AsyncWebServerRequest* req, const std::vector<std::string>& seg,
                    const std::string& body);
    void sendCommand(AsyncWebServerRequest* req, GatedCommand kind, CommandType cmd, bool needIdle);
    // True when authorized for kind; otherwise sends the error and returns false.
    bool authorize(AsyncWebServerRequest* req, GatedCommand kind, const ControlSnapshot& snap);
    void sendJson(AsyncWebServerRequest* req, int code, std::string json);
    void sendError(AsyncWebServerRequest* req, int code, const std::string& message);
    std::string newToken();
    std::string newProfileId();
    void broadcastSnapshot(const ControlSnapshot& snap);
    void notifyChanges(const ControlSnapshot& snap);

    ControlLoop& control_;
    ProfileStore& store_;
    WebServerConfig cfg_;
    AsyncWebServer server_;
    AsyncWebSocket ws_;
    TokenAuth auth_;
    std::string token_;  // the issued token, shared by all logged-in Clients
    volatile bool updateInProgress_ = false;

    // Login throttling: 5 failures lock logins for 10 s.
    uint8_t failedLogins_ = 0;
    uint32_t lockoutUntilMs_ = 0;

    // Broadcast state.
    uint32_t lastBroadcastMs_ = 0;
    uint32_t lastSeq_ = 0;
    bool haveLast_ = false;
    FaultState lastFaultState_ = FaultState::None;
    FaultCode lastFaultCode_ = FaultCode::None;
    StartRejection lastRejection_ = StartRejection::None;
    PrebrewItem lastPrebrewItem_ = PrebrewItem::None;
    bool lastProfileLoadFailed_ = false;
    uint32_t lastShotsCompleted_ = 0;
    uint32_t idCounter_ = 0;
    // Set after Wi-Fi settings change; poll() restarts once the reply has been sent.
    uint32_t restartAtMs_ = 0;
    bool restartPending_ = false;
};
#endif

}  // namespace espresso
