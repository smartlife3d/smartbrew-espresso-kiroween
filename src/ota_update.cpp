#include "ota_update.h"

#ifndef NATIVE_TEST

#include <Arduino.h>
#include <Update.h>

#include <cstdlib>

namespace espresso {

struct OtaUpdater::Ctx {
    int status = 200;          // HTTP status to answer with
    const char* message = "";  // error text when status != 200
    bool owner = false;        // this request holds the update lock and the flash writer
    bool finished = false;     // Update.end(true) succeeded
};

namespace {

std::string headerValue(AsyncWebServerRequest* req, const char* name) {
    if (!req->hasHeader(name)) return std::string();
    const String& v = req->getHeader(name)->value();
    return std::string(v.c_str(), v.length());
}

}  // namespace

void OtaUpdater::begin() {
    web_.server().on(
        "/api/update", HTTP_POST, [this](AsyncWebServerRequest* req) { onRequestDone(req); },
        [this](AsyncWebServerRequest* req, const String&, size_t index, uint8_t* data, size_t len,
               bool final) { onUpload(req, index, data, len, final); });
}

void OtaUpdater::safeState() {
    pump_.disarm();
    relay_.openNow();
}

void OtaUpdater::failUpdate(Ctx* ctx, int status, const char* message) {
    if (ctx->status == 200) {
        ctx->status = status;
        ctx->message = message;
    }
    if (ctx->owner) {
        ctx->owner = false;
        safeState();
        if (active_) {  // false when the stall timeout already rolled back
            Update.abort();  // the running image remains the boot image (Req 10.4)
            active_ = false;
            web_.setUpdateInProgress(false);
        }
    }
}

void OtaUpdater::onUpload(AsyncWebServerRequest* req, size_t index, uint8_t* data, size_t len, bool final) {
    Ctx* ctx = static_cast<Ctx*>(req->_tempObject);

    if (index == 0) {
        if (ctx == nullptr) {
            ctx = static_cast<Ctx*>(malloc(sizeof(Ctx)));
            if (ctx == nullptr) return;  // onRequestDone answers 500
            new (ctx) Ctx();
            req->_tempObject = ctx;
        }

        // Req 10.3 and 10.5: token, no Shot, no other update. Refusals touch nothing.
        const std::string token = extractToken(headerValue(req, "Authorization"), headerValue(req, "X-Auth-Token"));
        const GateResult gate = authorizeCommand(GatedCommand::UpdateFirmware, web_.auth(), token,
                                                 control_.latestSnapshot(), web_.updateInProgress());
        if (!isAccepted(gate)) {
            ctx->status = gateHttpStatus(gate);
            ctx->message = gateMessage(gate);
            return;
        }

        // Req 10.2: refuse Shots from now on, then make sure no Shot slipped in meanwhile.
        web_.setUpdateInProgress(true);
        if (control_.latestSnapshot().state != ShotPhase::Idle) {
            web_.setUpdateInProgress(false);
            ctx->status = 409;
            ctx->message = "a shot is running";
            return;
        }

        // Req 10.1: pump disarmed and relay open before any firmware write.
        safeState();
        ctx->owner = true;
        active_ = true;
        lastChunkMs_ = millis();

        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
            failUpdate(ctx, 500, "could not start update (no space for new image?)");
            return;
        }
    }

    if (ctx == nullptr || !ctx->owner) return;  // rejected or already failed: drop the data

    lastChunkMs_ = millis();
    pump_.disarm();  // keep it disarmed for the whole update
    if (len > 0 && Update.write(data, len) != len) {
        failUpdate(ctx, 500, "flash write failed");
        return;
    }
    if (final) {
        if (!Update.end(true)) {
            failUpdate(ctx, 422, "firmware image rejected");
            return;
        }
        ctx->finished = true;
        active_ = false;  // flash is done; updateInProgress stays set until the restart
    }
}

void OtaUpdater::onRequestDone(AsyncWebServerRequest* req) {
    Ctx* ctx = static_cast<Ctx*>(req->_tempObject);
    if (ctx == nullptr) {
        req->send(400, "application/json", errorJson("expected a multipart firmware file").c_str());
        return;
    }
    if (ctx->status != 200) {
        const std::string body = errorJson(ctx->message);
        AsyncWebServerResponse* resp = req->beginResponse(ctx->status, "application/json", body.c_str());
        resp->addHeader("Cache-Control", "no-store");
        req->send(resp);
        return;
    }
    if (!ctx->finished) {
        // The upload ended without a final chunk: treat as failed.
        failUpdate(ctx, 400, "incomplete upload");
        const std::string body = errorJson(ctx->message);
        req->send(ctx->status, "application/json", body.c_str());
        return;
    }
    safeState();
    req->send(200, "application/json", "{\"ok\":true,\"restarting\":true}");
    restartPending_ = true;
    restartAtMs_ = millis() + kOtaRestartDelayMs;
    // updateInProgress stays true: Shots remain refused until the restart.
}

void OtaUpdater::poll(uint32_t nowMs) {
    if (restartPending_ && static_cast<int32_t>(nowMs - restartAtMs_) >= 0) {
        pump_.disarm();
        ESP.restart();
    }
    if (active_ && nowMs - lastChunkMs_ >= kOtaStallTimeoutMs) {
        // Client vanished mid-upload: roll back and allow normal operation again.
        Update.abort();
        safeState();
        active_ = false;
        web_.setUpdateInProgress(false);
    }
}

}  // namespace espresso

#endif  // NATIVE_TEST
