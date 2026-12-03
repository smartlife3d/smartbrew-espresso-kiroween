// Safe over-the-air firmware update (Requirements 10.1 - 10.5). Firmware only.
//
// POST /api/update, multipart/form-data with the firmware .bin as the file part, with
// "Authorization: Bearer <token>" (or X-Auth-Token).
//
// Order of events for an accepted update:
//   1. Gate check: valid token, no Shot running, no other update (Req 10.3, 10.5). A refused
//      request changes nothing and a running Shot continues.
//   2. WebServer::setUpdateInProgress(true), so Shot starts are refused (Req 10.2). The Shot state
//      is read again afterwards, so a Shot that began meanwhile is not interrupted.
//   3. Pump_Driver::disarm() and ButtonRelay::openNow() BEFORE any flash write (Req 10.1).
//   4. Update.begin / write / end. The new image becomes bootable only when Update.end(true)
//      verifies it.
//   5. On failure: Update.abort(), the running image stays the boot image (Req 10.4), the pump is
//      disarmed again, and the update flag is cleared. The pump stays disarmed because only the
//      Control_Loop arms it, after a passing Pre-brew_Check.
//   6. On success: reply 200 and restart. The Pump_Driver starts Disarmed after every boot (9.8).
#pragma once

#include "web_server.h"

#ifndef NATIVE_TEST

#include "button_relay.h"
#include "pump_driver.h"

namespace espresso {

constexpr uint32_t kOtaStallTimeoutMs = 15000;  // abort when no data arrives for this long
constexpr uint32_t kOtaRestartDelayMs = 1000;   // lets the HTTP response leave before the restart

class OtaUpdater {
public:
    OtaUpdater(WebServer& web, ControlLoop& control, IPumpDriver& pump, ButtonRelay& relay)
        : web_(web), control_(control), pump_(pump), relay_(relay) {}

    // Registers POST /api/update on web.server().
    void begin();
    // Call from the Network task. Aborts a stalled upload and performs the restart after success.
    void poll(uint32_t nowMs);

private:
    struct Ctx;  // per-request state, malloc'ed into req->_tempObject
    void onUpload(AsyncWebServerRequest* req, size_t index, uint8_t* data, size_t len, bool final);
    void onRequestDone(AsyncWebServerRequest* req);
    void failUpdate(Ctx* ctx, int status, const char* message);
    void safeState();  // pump disarmed, relay open

    WebServer& web_;
    ControlLoop& control_;
    IPumpDriver& pump_;
    ButtonRelay& relay_;
    bool active_ = false;  // an upload owned by this updater is writing flash
    uint32_t lastChunkMs_ = 0;
    bool restartPending_ = false;
    uint32_t restartAtMs_ = 0;
};

}  // namespace espresso

#endif  // NATIVE_TEST
