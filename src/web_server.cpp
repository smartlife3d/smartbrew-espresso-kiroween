#include "web_server.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "prebrew_check.h"
#include "profile_json_meticulous.h"
#include "profile_json_native.h"

#ifndef NATIVE_TEST
#include <LittleFS.h>
#include <WiFi.h>
#include "wifi_manager.h"
#include <esp_random.h>

#include <memory>
#endif

namespace espresso {

// ---------------------------------------------------------------------------------------------
// Pure helpers (host-testable)
// ---------------------------------------------------------------------------------------------

bool parseProfileFormat(const std::string& name, ProfileFormat& out) {
    if (name.empty() || name == "native") {
        out = ProfileFormat::Native;
        return true;
    }
    if (name == "meticulous") {
        out = ProfileFormat::Meticulous;
        return true;
    }
    return false;
}

std::string extractToken(const std::string& authorizationHeader, const std::string& xAuthToken) {
    static const char kPrefix[] = "Bearer ";
    const size_t n = sizeof(kPrefix) - 1;
    if (authorizationHeader.size() > n && authorizationHeader.compare(0, n, kPrefix) == 0) {
        return authorizationHeader.substr(n);
    }
    return xAuthToken;
}

GateResult authorizeCommand(GatedCommand cmd, const TokenAuth& auth, const std::string& presentedToken,
                            const ControlSnapshot& snap, bool updateInProgress) {
    GateState gs;
    gs.shotRunning = snap.state != ShotPhase::Idle;
    gs.updateInProgress = updateInProgress;
    gs.prebrewPassed = true;  // the Control_Loop runs the real check, see header

    FaultStateMachine faults;  // throwaway copy of the Control_Loop fault state
    if (snap.faultState != FaultState::None) {
        faults.latch(snap.faultCode != FaultCode::None ? snap.faultCode : FaultCode::Watchdog);
        if (snap.faultState == FaultState::ClearedPendingRecheck) faults.requestClear();
    }
    return checkCommand(cmd, auth, presentedToken, gs, faults);
}

int gateHttpStatus(GateResult result) {
    switch (result) {
        case GateResult::Accepted: return 200;
        case GateResult::InvalidToken: return 401;
        case GateResult::FaultLatched:
        case GateResult::UpdateInProgress:
        case GateResult::ShotRunning:
        case GateResult::PrebrewFailed: return 409;
    }
    return 400;
}

const char* gateMessage(GateResult result) {
    switch (result) {
        case GateResult::Accepted: return "accepted";
        case GateResult::InvalidToken: return "missing or invalid token";
        case GateResult::FaultLatched: return "a fault is latched; clear it first";
        case GateResult::UpdateInProgress: return "firmware update in progress";
        case GateResult::ShotRunning: return "a shot is running";
        case GateResult::PrebrewFailed: return "pre-brew check failed";
    }
    return "refused";
}

ProfileImport importProfile(const std::string& body, ProfileFormat format, const std::string& forcedId,
                            const std::string& generatedId) {
    ProfileImport out;
    if (body.empty()) {
        out.error = "empty request body";
        return out;
    }
    ProfileParseResult r = (format == ProfileFormat::Meticulous) ? parseMeticulousProfile(body)
                                                                 : parseNativeProfile(body);
    if (!r.ok) {
        out.error = r.error;
        out.hasPosition = r.syntaxError;
        out.errorPosition = r.errorPosition;
        out.status = r.syntaxError ? 400 : 422;
        return out;
    }
    out.profile = r.profile;
    out.ignoredFields = r.ignoredFields;
    if (!forcedId.empty()) {
        out.profile.id = forcedId;
    } else if (out.profile.id.empty()) {
        out.profile.id = generatedId;
    }
    if (!isValidProfileId(out.profile.id)) {
        out.error = "invalid profile id (use 1-40 characters of A-Z a-z 0-9 _ -)";
        out.status = 422;
        return out;
    }
    const ValidationResult v = validate(out.profile);
    if (!v.ok) {
        out.error = v.error;
        out.status = 422;
        return out;
    }
    out.ok = true;
    out.status = 200;
    return out;
}

std::string exportProfile(const Profile& profile, ProfileFormat format) {
    return format == ProfileFormat::Meticulous ? printMeticulousProfile(profile)
                                               : printNativeProfile(profile);
}

const char* shotPhaseName(ShotPhase s) {
    switch (s) {
        case ShotPhase::Idle: return "idle";
        case ShotPhase::Preparing: return "preparing";
        case ShotPhase::Running: return "running";
        case ShotPhase::Settling: return "settling";
    }
    return "idle";
}

const char* faultCodeName(FaultCode c) {
    switch (c) {
        case FaultCode::None: return "none";
        case FaultCode::OverPressure: return "over_pressure";
        case FaultCode::SensorOutOfRange: return "sensor_out_of_range";
        case FaultCode::ZeroCrossLost: return "zero_cross_lost";
        case FaultCode::MaxShotTime: return "max_shot_time";
        case FaultCode::Watchdog: return "watchdog";
    }
    return "none";
}

const char* faultStateName(FaultState s) {
    switch (s) {
        case FaultState::None: return "none";
        case FaultState::Latched: return "latched";
        case FaultState::ClearedPendingRecheck: return "cleared_pending_recheck";
    }
    return "none";
}

const char* startRejectionName(StartRejection r) {
    switch (r) {
        case StartRejection::None: return "none";
        case StartRejection::Busy: return "busy";
        case StartRejection::FaultLatched: return "fault_latched";
        case StartRejection::InvalidProfile: return "invalid_profile";
        case StartRejection::PrebrewFailed: return "prebrew_failed";
    }
    return "none";
}

const char* shotEndReasonName(ShotEndReason r) {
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

namespace {

// ArduinoJson writes non-finite floats as null; keep the numbers we build by hand valid too.
float finiteOrZero(float v) { return std::isfinite(v) ? v : 0.0f; }

void fillSnapshot(JsonObject o, const ControlSnapshot& s) {
    o["sequence"] = s.sequence;
    o["timestampMs"] = s.timestampMs;
    o["state"] = shotPhaseName(s.state);
    o["phaseIndex"] = s.phaseIndex;
    o["elapsedMs"] = s.elapsedMs;
    o["pressureBar"] = finiteOrZero(s.pressureBar);
    o["flowMlS"] = finiteOrZero(s.flowEstimateMlS);
    o["weightG"] = finiteOrZero(s.weightGrams);
    o["pumpPercent"] = finiteOrZero(s.pumpPercent);
    o["scaleConnected"] = s.scaleConnected;
    o["armed"] = s.armed;
    o["faultState"] = faultStateName(s.faultState);
    o["faultCode"] = faultCodeName(s.faultCode);
    o["lastRejection"] = startRejectionName(s.lastRejection);
    o["prebrewFailedItem"] = prebrewItemName(s.prebrewFailedItem);
    o["profileLoadFailed"] = s.profileLoadFailed;
    o["shotsCompleted"] = s.shotsCompleted;
#ifdef SMARTBREW_SIM
    o["simulated"] = true;
#else
    o["simulated"] = false;
#endif
    o["lastRecordPersisted"] = s.lastRecordPersisted;
    o["lastEndReason"] = shotEndReasonName(s.lastEndReason);
    o["finalYieldG"] = finiteOrZero(s.finalYieldGrams);
    o["dripLagS"] = finiteOrZero(s.dripLagSeconds);
    o["pumpGain"] = finiteOrZero(s.pumpGain);
    o["profileId"] = static_cast<const char*>(s.profileId);
}

void fillRecordHead(JsonObject o, const ShotRecord& r) {
    o["id"] = r.id;
    o["profileId"] = r.profileId;
    o["profileName"] = r.profileName;
    o["startedAtMs"] = r.startedAtMs;
    o["durationMs"] = r.durationMs;
    o["finalYieldGrams"] = finiteOrZero(r.finalYieldGrams);
    o["hadWeightData"] = r.hadWeightData;
    o["endReason"] = shotEndReasonName(r.endReason);
    if (r.faultCode == FaultCode::None) {
        o["faultCode"] = nullptr;
    } else {
        o["faultCode"] = faultCodeName(r.faultCode);
    }
}

}  // namespace

std::string snapshotJson(const ControlSnapshot& snap) {
    JsonDocument doc;
    doc["type"] = "snapshot";
    fillSnapshot(doc.as<JsonObject>(), snap);
    std::string out;
    serializeJson(doc, out);
    return out;
}

std::string errorJson(const std::string& message) {
    JsonDocument doc;
    doc["ok"] = false;
    doc["error"] = message;
    std::string out;
    serializeJson(doc, out);
    return out;
}

std::string profileListJson(const std::vector<ProfileSummary>& list, const std::string& activeId) {
    JsonDocument doc;
    doc["active"] = activeId;
    JsonArray arr = doc["profiles"].to<JsonArray>();
    for (const auto& p : list) {
        JsonObject o = arr.add<JsonObject>();
        o["id"] = p.id;
        o["name"] = p.name;
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

std::string shotRecordJson(const ShotRecord& rec, bool withSamples) {
    JsonDocument doc;
    fillRecordHead(doc.to<JsonObject>(), rec);
    std::string out;
    serializeJson(doc, out);
    if (!withSamples) return out;

    // Samples are written by hand: a JsonDocument for up to 1200 objects would double the heap use.
    out.pop_back();  // trailing '}'
    out += ",\"samples\":[";
    char buf[160];
    for (size_t i = 0; i < rec.samples.size(); ++i) {
        const ShotSample& s = rec.samples[i];
        const int n = snprintf(buf, sizeof(buf),
                               "%s{\"tMs\":%lu,\"pressureBar\":%.2f,\"flowMlS\":%.2f,\"weightG\":%.1f,"
                               "\"pumpPercent\":%.1f,\"phaseIndex\":%d}",
                               i == 0 ? "" : ",", static_cast<unsigned long>(s.tMs),
                               finiteOrZero(s.pressureBar), finiteOrZero(s.flowMlS),
                               finiteOrZero(s.weightG), finiteOrZero(s.pumpPercent), s.phaseIndex);
        if (n > 0) out.append(buf, std::min<size_t>(static_cast<size_t>(n), sizeof(buf) - 1));
    }
    out += "]}";
    return out;
}

std::string shotListJson(const std::vector<ShotRecord>& records) {
    JsonDocument doc;
    JsonArray arr = doc["shots"].to<JsonArray>();
    // Newest first for the dashboard.
    for (size_t i = records.size(); i > 0; --i) {
        JsonObject o = arr.add<JsonObject>();
        fillRecordHead(o, records[i - 1]);
        o["sampleCount"] = records[i - 1].samples.size();
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

std::string importResultJson(const Profile& profile, const std::vector<std::string>& ignored) {
    JsonDocument doc;
    doc["ok"] = true;
    doc["id"] = profile.id;
    doc["name"] = profile.name;
    JsonArray arr = doc["ignoredFields"].to<JsonArray>();
    for (const auto& f : ignored) arr.add(f);
    std::string out;
    serializeJson(doc, out);
    return out;
}

// ---------------------------------------------------------------------------------------------
// Firmware only: HTTP and WebSocket server
// ---------------------------------------------------------------------------------------------
#ifndef NATIVE_TEST

namespace {

std::string toStd(const String& s) { return std::string(s.c_str(), s.length()); }

std::string header(AsyncWebServerRequest* req, const char* name) {
    if (!req->hasHeader(name)) return std::string();
    return toStd(req->getHeader(name)->value());
}

std::string queryParam(AsyncWebServerRequest* req, const char* name) {
    if (!req->hasParam(name)) return std::string();
    return toStd(req->getParam(name)->value());
}

// Request bodies are collected in _tempObject (freed by the library with the request).
std::string bodyOf(AsyncWebServerRequest* req) {
    if (req->_tempObject == nullptr) return std::string();
    return std::string(static_cast<const char*>(req->_tempObject), req->contentLength());
}

void collectBody(AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (total == 0 || total > kMaxRequestBodyBytes) return;  // route() answers 413 for oversize
    if (index == 0 && req->_tempObject == nullptr) {
        req->_tempObject = malloc(total + 1);
        if (req->_tempObject == nullptr) return;
    }
    if (req->_tempObject == nullptr || index + len > total) return;
    memcpy(static_cast<uint8_t*>(req->_tempObject) + index, data, len);
    if (index + len == total) static_cast<char*>(req->_tempObject)[total] = '\0';
}

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        if (j > i) out.push_back(path.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

}  // namespace

WebServer::WebServer(ControlLoop& control, ProfileStore& store, const WebServerConfig& cfg)
    : control_(control), store_(store), cfg_(cfg), server_(cfg.port), ws_("/ws") {}

bool WebServer::begin() {
    const bool fsOk = LittleFS.begin(false);  // never format: that would erase Profiles/records

    ws_.onEvent([this](AsyncWebSocket*, AsyncWebSocketClient* client, AwsEventType type, void*, uint8_t*,
                       size_t) {
        // Resync: every new Client gets the current state at once (Req 11.7).
        if (type == WS_EVT_CONNECT) {
            const std::string json = snapshotJson(control_.latestSnapshot());
            client->text(json.c_str());
        }
    });
    server_.addHandler(&ws_);

    server_.onRequestBody(collectBody);
    server_.onNotFound([this](AsyncWebServerRequest* req) { route(req); });

    if (fsOk) {
        server_.serveStatic("/", LittleFS, "/").setDefaultFile("index.html").setCacheControl("no-cache");
    }
    server_.begin();
    return fsOk;
}

void WebServer::poll(uint32_t nowMs) {
    if (restartPending_ && static_cast<int32_t>(nowMs - restartAtMs_) >= 0) {
        Serial.println("[wifi] settings changed, restarting");
        delay(100);
        ESP.restart();  // the pump driver starts disarmed after boot (Req 9.8)
    }
    ws_.cleanupClients();
    const ControlSnapshot snap = control_.latestSnapshot();
    notifyChanges(snap);
    const uint32_t interval = snap.state == ShotPhase::Idle ? kWsIdleIntervalMs : kWsActiveIntervalMs;
    if (nowMs - lastBroadcastMs_ >= interval) {
        lastBroadcastMs_ = nowMs;
        broadcastSnapshot(snap);
    }
}

void WebServer::broadcastSnapshot(const ControlSnapshot& snap) {
    if (ws_.count() == 0 || !ws_.availableForWriteAll()) return;  // slow Clients lose frames
    const std::string json = snapshotJson(snap);
    ws_.textAll(json.c_str());
}

void WebServer::notifyChanges(const ControlSnapshot& snap) {
    std::vector<std::string> events;
    if (haveLast_) {
        if (snap.faultState != lastFaultState_ || snap.faultCode != lastFaultCode_) {
            JsonDocument d;
            d["type"] = "event";
            d["event"] = "fault";
            d["state"] = faultStateName(snap.faultState);
            d["code"] = faultCodeName(snap.faultCode);
            std::string s;
            serializeJson(d, s);
            events.push_back(s);
        }
        if (snap.lastRejection != lastRejection_ || snap.prebrewFailedItem != lastPrebrewItem_) {
            JsonDocument d;
            d["type"] = "event";
            d["event"] = "prebrew";
            d["rejection"] = startRejectionName(snap.lastRejection);
            d["failedItem"] = prebrewItemName(snap.prebrewFailedItem);
            std::string s;
            serializeJson(d, s);
            events.push_back(s);
        }
        if (snap.profileLoadFailed && !lastProfileLoadFailed_) {
            JsonDocument d;
            d["type"] = "event";
            d["event"] = "profile_load_failed";  // Req 3.4
            std::string s;
            serializeJson(d, s);
            events.push_back(s);
        }
        if (snap.shotsCompleted != lastShotsCompleted_) {
            JsonDocument d;
            d["type"] = "event";
            d["event"] = "shot_end";
            d["endReason"] = shotEndReasonName(snap.lastEndReason);
            d["finalYieldG"] = finiteOrZero(snap.finalYieldGrams);
            d["persisted"] = snap.lastRecordPersisted;
            std::string s;
            serializeJson(d, s);
            events.push_back(s);
        }
    }
    haveLast_ = true;
    lastFaultState_ = snap.faultState;
    lastFaultCode_ = snap.faultCode;
    lastRejection_ = snap.lastRejection;
    lastPrebrewItem_ = snap.prebrewFailedItem;
    lastProfileLoadFailed_ = snap.profileLoadFailed;
    lastShotsCompleted_ = snap.shotsCompleted;
    if (ws_.count() == 0) return;
    for (const auto& e : events) ws_.textAll(e.c_str());
}

void WebServer::sendJson(AsyncWebServerRequest* req, int code, std::string json) {
    auto data = std::make_shared<std::string>(std::move(json));
    AsyncWebServerResponse* resp = req->beginChunkedResponse(
        "application/json", [data](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
            if (index >= data->size()) return 0;
            const size_t n = std::min(maxLen, data->size() - index);
            memcpy(buf, data->data() + index, n);
            return n;
        });
    resp->setCode(code);
    resp->addHeader("Cache-Control", "no-store");
    req->send(resp);
}

void WebServer::sendError(AsyncWebServerRequest* req, int code, const std::string& message) {
    sendJson(req, code, errorJson(message));
}

std::string WebServer::newToken() {
    static const char hex[] = "0123456789abcdef";
    std::string t;
    for (int i = 0; i < 4; ++i) {
        const uint32_t r = esp_random();
        for (int b = 0; b < 8; ++b) t += hex[(r >> (4 * b)) & 0xF];
    }
    return t;
}

std::string WebServer::newProfileId() {
    for (;;) {
        char buf[24];
        snprintf(buf, sizeof(buf), "p%08lx%02lx", static_cast<unsigned long>(esp_random()),
                 static_cast<unsigned long>(idCounter_++ & 0xFF));
        Profile tmp;
        if (!store_.load(buf, tmp)) return buf;
    }
}

bool WebServer::authorize(AsyncWebServerRequest* req, GatedCommand kind, const ControlSnapshot& snap) {
    const std::string token = extractToken(header(req, "Authorization"), header(req, "X-Auth-Token"));
    const GateResult r = authorizeCommand(kind, auth_, token, snap, updateInProgress_);
    if (isAccepted(r)) return true;
    sendError(req, gateHttpStatus(r), gateMessage(r));
    return false;
}

void WebServer::sendCommand(AsyncWebServerRequest* req, GatedCommand kind, CommandType cmd, bool needIdle) {
    const ControlSnapshot snap = control_.latestSnapshot();
    if (!authorize(req, kind, snap)) return;
    if (needIdle && snap.state != ShotPhase::Idle) {
        sendError(req, 409, "not allowed while a shot is in progress");
        return;
    }
    if (!control_.commands().post(cmd)) {
        sendError(req, 503, "controller busy, retry");
        return;
    }
    sendJson(req, 200, "{\"ok\":true}");
}

void WebServer::handleLogin(AsyncWebServerRequest* req, const std::string& body) {
    const uint32_t now = millis();
    if (failedLogins_ >= 5 && static_cast<int32_t>(now - lockoutUntilMs_) < 0) {
        sendError(req, 429, "too many attempts, wait a few seconds");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok || !doc["password"].is<const char*>()) {
        sendError(req, 400, "expected {\"password\": \"...\"}");
        return;
    }
    // Reuse the constant-time comparison from TokenAuth. An empty configured password never matches.
    TokenAuth pw;
    pw.setToken(cfg_.password);
    if (!pw.isValid(doc["password"].as<std::string>())) {
        if (++failedLogins_ >= 5) {
            lockoutUntilMs_ = now + 10000;
            failedLogins_ = 5;
        }
        sendError(req, 401, "wrong password");
        return;
    }
    failedLogins_ = 0;
    if (token_.empty()) {
        token_ = newToken();
        auth_.setToken(token_);
    }
    JsonDocument out;
    out["token"] = token_;
    std::string s;
    serializeJson(out, s);
    sendJson(req, 200, s);
}

void WebServer::handleProfiles(AsyncWebServerRequest* req, const std::vector<std::string>& seg,
                               const std::string& body) {
    const WebRequestMethodComposite m = req->method();
    const ControlSnapshot snap = control_.latestSnapshot();

    // Reads and writes both touch the non-thread-safe store, so they wait for idle.
    if (snap.state != ShotPhase::Idle) {
        sendError(req, 409, "not available while a shot is in progress");
        return;
    }

    ProfileFormat fmt = ProfileFormat::Native;
    if (!parseProfileFormat(queryParam(req, "format"), fmt)) {
        sendError(req, 400, "format must be \"native\" or \"meticulous\"");
        return;
    }

    // /api/profiles
    if (seg.size() == 2) {
        if (m == HTTP_GET) {
            sendJson(req, 200, profileListJson(store_.list(), snap.profileId));
            return;
        }
        if (m == HTTP_POST) {
            if (!authorize(req, GatedCommand::ChangeSettings, snap)) return;
            const ProfileImport imp = importProfile(body, fmt, "", newProfileId());
            if (!imp.ok) {
                JsonDocument d;
                d["ok"] = false;
                d["error"] = imp.error;
                if (imp.hasPosition) d["position"] = imp.errorPosition;
                std::string s;
                serializeJson(d, s);
                sendJson(req, imp.status, s);
                return;
            }
            if (!store_.save(imp.profile)) {
                sendError(req, 507, "could not store profile (store full or write failed)");
                return;
            }
            if (imp.profile.id == snap.profileId) control_.commands().post(CommandType::ReloadProfile);
            sendJson(req, 201, importResultJson(imp.profile, imp.ignoredFields));
            return;
        }
        sendError(req, 405, "method not allowed");
        return;
    }

    const std::string& id = seg[2];
    if (!isValidProfileId(id)) {
        sendError(req, 400, "invalid profile id");
        return;
    }

    // /api/profiles/{id}
    if (seg.size() == 3) {
        if (m == HTTP_GET) {
            Profile p;
            if (!store_.load(id, p)) {
                sendError(req, 404, "profile not found");
                return;
            }
            sendJson(req, 200, exportProfile(p, fmt));
            return;
        }
        if (m == HTTP_PUT) {
            if (!authorize(req, GatedCommand::ChangeSettings, snap)) return;
            const ProfileImport imp = importProfile(body, fmt, id, id);
            if (!imp.ok) {
                JsonDocument d;
                d["ok"] = false;
                d["error"] = imp.error;
                if (imp.hasPosition) d["position"] = imp.errorPosition;
                std::string s;
                serializeJson(d, s);
                sendJson(req, imp.status, s);
                return;
            }
            if (!store_.save(imp.profile)) {
                sendError(req, 507, "could not store profile (store full or write failed)");
                return;
            }
            if (id == snap.profileId) control_.commands().post(CommandType::ReloadProfile);
            sendJson(req, 200, importResultJson(imp.profile, imp.ignoredFields));
            return;
        }
        if (m == HTTP_DELETE) {
            if (!authorize(req, GatedCommand::ChangeSettings, snap)) return;
            Profile p;
            if (!store_.load(id, p)) {
                sendError(req, 404, "profile not found");
                return;
            }
            if (!store_.remove(id)) {
                sendError(req, 500, "could not delete profile");
                return;
            }
            if (id == snap.profileId) control_.commands().post(CommandType::ReloadProfile);
            sendJson(req, 200, "{\"ok\":true}");
            return;
        }
        sendError(req, 405, "method not allowed");
        return;
    }

    // /api/profiles/{id}/select
    if (seg.size() == 4 && seg[3] == "select") {
        if (m != HTTP_POST) {
            sendError(req, 405, "method not allowed");
            return;
        }
        if (!authorize(req, GatedCommand::ChangeSettings, snap)) return;
        Profile p;
        if (!store_.load(id, p)) {
            sendError(req, 404, "profile not found");
            return;
        }
        if (!store_.setActive(id)) {
            sendError(req, 500, "could not persist selection");
            return;
        }
        if (!control_.commands().post(CommandType::ReloadProfile)) {
            // Roll back so the persisted selection and the running Profile stay in step.
            if (snap.profileId[0] != '\0') store_.setActive(snap.profileId);
            sendError(req, 503, "controller busy, retry");
            return;
        }
        sendJson(req, 200, "{\"ok\":true}");
        return;
    }
    sendError(req, 404, "not found");
}

void WebServer::handleShots(AsyncWebServerRequest* req, const std::vector<std::string>& seg) {
    if (req->method() != HTTP_GET) {
        sendError(req, 405, "method not allowed");
        return;
    }
    if (control_.latestSnapshot().state != ShotPhase::Idle) {
        sendError(req, 409, "not available while a shot is in progress");
        return;
    }
    const std::vector<ShotRecord> records = store_.listShotRecords();
    if (seg.size() == 2) {
        sendJson(req, 200, shotListJson(records));
        return;
    }
    if (seg.size() == 3) {
        for (const auto& r : records) {
            if (r.id == seg[2]) {
                sendJson(req, 200, shotRecordJson(r, true));
                return;
            }
        }
        sendError(req, 404, "shot record not found");
        return;
    }
    sendError(req, 404, "not found");
}

// GET  /api/wifi          current mode, stored SSID, connection and IP
// GET  /api/wifi/scan     nearby networks (async scan; 202 while running)
// POST /api/wifi          {"ssid","password"} store home network and restart (auth)
// POST /api/wifi/forget   clear stored network and restart into setup AP (auth)
void WebServer::handleWifi(AsyncWebServerRequest* req, const std::vector<std::string>& seg,
                           const std::string& body) {
    const WebRequestMethodComposite m = req->method();
    if (seg.size() == 2 && m == HTTP_GET) {
        JsonDocument d;
        const wifi_mode_t mode = WiFi.getMode();
        const bool sta = WiFi.status() == WL_CONNECTED;
        d["mode"] = sta ? "station" : ((mode & WIFI_AP) ? "access_point" : "off");
        d["storedSsid"] = WifiManager::storedSsid();
        d["connected"] = sta;
        d["ssid"] = sta ? WiFi.SSID().c_str() : "";
        d["ip"] = sta ? WiFi.localIP().toString().c_str() : WiFi.softAPIP().toString().c_str();
        d["rssi"] = sta ? WiFi.RSSI() : 0;
        d["hostname"] = std::string(kMdnsHostname) + ".local";
        std::string out;
        serializeJson(d, out);
        return sendJson(req, 200, out);
    }
    if (seg.size() == 3 && seg[2] == "scan" && m == HTTP_GET) {
        const int16_t n = WiFi.scanComplete();
        if (n == WIFI_SCAN_RUNNING) return sendJson(req, 202, "{\"scanning\":true}");
        if (n < 0) {  // not started or failed: start one and ask the Client to poll
            WiFi.scanNetworks(true /*async*/);
            return sendJson(req, 202, "{\"scanning\":true}");
        }
        JsonDocument d;
        JsonArray arr = d["networks"].to<JsonArray>();
        for (int i = 0; i < n; ++i) {
            const String ssid = WiFi.SSID(i);
            if (ssid.length() == 0) continue;
            bool dup = false;  // keep the strongest entry per SSID
            for (JsonObject o : arr) {
                if (ssid == o["ssid"].as<const char*>()) { dup = true; break; }
            }
            if (dup) continue;
            JsonObject o = arr.add<JsonObject>();
            o["ssid"] = ssid.c_str();
            o["rssi"] = WiFi.RSSI(i);
            o["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
        }
        WiFi.scanDelete();  // the next request starts a fresh scan
        std::string out;
        serializeJson(d, out);
        return sendJson(req, 200, out);
    }
    if (m != HTTP_POST) return sendError(req, 405, "method not allowed");
    Serial.printf("[wifi] POST %s body=%u bytes\n", req->url().c_str(), (unsigned)body.size());
    const ControlSnapshot snap = control_.latestSnapshot();
    if (!authorize(req, GatedCommand::ChangeSettings, snap)) {
        Serial.println("[wifi] rejected: not authorized");
        return;
    }
    if (snap.state != ShotPhase::Idle) {
        return sendError(req, 409, "not allowed while a shot is in progress");
    }
    if (seg.size() == 3 && seg[2] == "forget") {
        if (!WifiManager::clearCredentials()) return sendError(req, 500, "could not clear settings");
    } else if (seg.size() == 2) {
        JsonDocument doc;
        if (deserializeJson(doc, body) != DeserializationError::Ok || !doc["ssid"].is<const char*>()) {
            Serial.println("[wifi] rejected: bad JSON body");
            return sendError(req, 400, "expected {\"ssid\": \"...\", \"password\": \"...\"}");
        }
        const std::string ssid = doc["ssid"].as<std::string>();
        const std::string pass = doc["password"].is<const char*>() ? doc["password"].as<std::string>() : "";
        if (ssid.empty() || ssid.size() > 32) return sendError(req, 400, "SSID must be 1 to 32 characters");
        if (!pass.empty() && (pass.size() < 8 || pass.size() > 63)) {
            return sendError(req, 400, "password must be empty or 8 to 63 characters");
        }
        if (!WifiManager::saveCredentials(ssid.c_str(), pass.c_str())) {
            Serial.println("[wifi] rejected: NVS write failed");
            return sendError(req, 500, "could not store Wi-Fi settings");
        }
        Serial.printf("[wifi] saved network '%s'\n", ssid.c_str());
    } else {
        return sendError(req, 404, "not found");
    }
    restartAtMs_ = millis() + 1500;
    restartPending_ = true;
    sendJson(req, 200, "{\"ok\":true,\"restarting\":true}");
}

void WebServer::route(AsyncWebServerRequest* req) {
    const std::string path = toStd(req->url());
    const std::vector<std::string> seg = splitPath(path);
    if (seg.empty() || seg[0] != "api") {
        sendError(req, 404, "not found");
        return;
    }
    if (req->contentLength() > kMaxRequestBodyBytes) {
        sendError(req, 413, "request body too large");
        return;
    }
    const std::string body = bodyOf(req);
    const WebRequestMethodComposite m = req->method();
    const std::string& a = seg.size() > 1 ? seg[1] : std::string();

    if (a == "login" && seg.size() == 2) {
        if (m == HTTP_GET) {  // lets the dashboard check whether its stored token is still valid
            const std::string t = extractToken(header(req, "Authorization"), header(req, "X-Auth-Token"));
            return sendJson(req, 200, auth_.isValid(t) ? "{\"loggedIn\":true}" : "{\"loggedIn\":false}");
        }
        if (m != HTTP_POST) return sendError(req, 405, "method not allowed");
        return handleLogin(req, body);
    }
    if (a == "state" && seg.size() == 2) {
        if (m != HTTP_GET) return sendError(req, 405, "method not allowed");
        return sendJson(req, 200, snapshotJson(control_.latestSnapshot()));
    }
    if (a == "profiles") return handleProfiles(req, seg, body);
    if (a == "shots") return handleShots(req, seg);
    if (a == "wifi") return handleWifi(req, seg, body);

    if (m != HTTP_POST) return sendError(req, 405, "method not allowed");
    if (a == "shot" && seg.size() == 3 && seg[2] == "start") {
        return sendCommand(req, GatedCommand::StartShot, CommandType::StartShot, false);
    }
    if (a == "shot" && seg.size() == 3 && seg[2] == "stop") {
        // Stopping is never gated: a Client must always be able to end a Shot.
        if (!control_.commands().post(CommandType::StopShot)) {
            return sendError(req, 503, "controller busy, retry");
        }
        return sendJson(req, 200, "{\"ok\":true}");
    }
    if (a == "tare" && seg.size() == 2) {
        return sendCommand(req, GatedCommand::ChangeSettings, CommandType::Tare, true);
    }
    if (a == "fault" && seg.size() == 3 && seg[2] == "clear") {
        return sendCommand(req, GatedCommand::ChangeSettings, CommandType::ClearFault, false);
    }
    if (a == "calibration" && seg.size() == 3 && seg[2] == "reset") {
        return sendCommand(req, GatedCommand::ChangeSettings, CommandType::ResetCalibration, true);
    }
    sendError(req, 404, "not found");
}

#endif  // NATIVE_TEST

}  // namespace espresso
