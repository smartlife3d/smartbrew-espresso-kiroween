// Top-level wiring (Requirements 3.3, 12.5, 13.6).
//
// Core 1: Control_Loop task (100 Hz, highest priority), started by startControlLoopTask().
// Core 0: Network task (Wi-Fi, web server, OTA, BLE scale). It never calls into the pump.
// The pump driver starts DISARMED and is armed only by the Control_Loop after a passing
// Pre-brew_Check (Req 9.8).
#ifndef NATIVE_TEST
#include <Arduino.h>
#include <Preferences.h>
#include <string>
#include "button_relay.h"
#include "control_loop.h"
#include "ota_update.h"
#include "pins.h"
#include "pressure_sensor.h"
#include "profile_store_nvs.h"
#include "pump_driver.h"
#include "scale_ble.h"
#ifdef SMARTBREW_SIM
#include "sim_machine.h"
#endif
#include "web_server.h"
#include "wifi_manager.h"
#include <WiFi.h>

using namespace espresso;

#ifndef SMARTBREW_DEFAULT_PASSWORD
#define SMARTBREW_DEFAULT_PASSWORD "smartbrew"
#endif

namespace {
constexpr uint32_t kNetworkPollMs = 20;  // <= 50 ms for WebServer::poll
constexpr uint32_t kStartDebounceMs = 50;

PumpDriverConfig makePumpConfig() {
    PumpDriverConfig c;
    c.gatePin = pins::kPumpGate;
    c.zeroCrossPin = pins::kZeroCross;
    return c;
}

PressureCalibration makePressureCalibration() {
    // bar = (mv / divider - sensorMin) * range / span
    PressureCalibration c;
    c.scaleBarPerMv = board::kSensorRangeBar / board::kSensorVoltageSpanMv / board::kDividerRatio;
    c.offsetBar = -board::kSensorVoltageMinMv * board::kSensorRangeBar / board::kSensorVoltageSpanMv;
    return c;
}

#ifdef SMARTBREW_SIM
// Simulation mode: no pump, sensor, relay or scale hardware. A software machine model
// stands in for all of them so the dashboard can be demonstrated on a bare board.
uint32_t simClock() { return millis(); }
SimMachine simMachine;
SimPumpDriver pump(simMachine, simClock);
SimPressureSensor pressure(simMachine, simClock);
SimScale scale(simMachine, simClock);
#else
PumpDriverHw pump(makePumpConfig());
PressureSensorHw pressure(pins::kPressureAdc, makePressureCalibration(),
                          PressureElectricalRange{board::kAdcValidMinMv, board::kAdcValidMaxMv});
ScaleBle scale;
#endif
ButtonRelay relay;
NvsProfileStore store;
ControlLoop control(ControlDeps{pump, pressure, relay, scale, store});
WifiManager wifi;
WebServer* web = nullptr;
OtaUpdater* ota = nullptr;

// Dashboard password from NVS, falling back to the build default.
std::string loadPassword() {
    Preferences prefs;
    std::string pw = SMARTBREW_DEFAULT_PASSWORD;
    if (prefs.begin("sb_cfg", true)) {
        String s = prefs.getString("webpw", "");
        if (s.length() > 0) pw = s.c_str();
        prefs.end();
    }
    return pw;
}

void pollStartInput(uint32_t now) {
#ifdef SMARTBREW_SIM
    return;
#endif
    if (pins::kStartInput < 0) return;
    static bool stable = false, lastRaw = false;
    static uint32_t changedMs = 0;
    const bool raw = digitalRead(pins::kStartInput) == LOW;
    if (raw != lastRaw) {
        lastRaw = raw;
        changedMs = now;
    } else if (raw != stable && static_cast<uint32_t>(now - changedMs) >= kStartDebounceMs) {
        stable = raw;
        if (stable) control.commands().post(CommandType::StartShot);
    }
}


// Serial console for setup without the dashboard (115200 baud, newline-terminated):
//   wifi <ssid> <password>      store a home network and restart (quote an SSID with spaces)
//   wifi forget                 clear it and restart into the setup hotspot
//   wifi status                 print the current Wi-Fi state
void pollSerialConsole() {
    static String line;
    while (Serial.available() > 0) {
        const char c = static_cast<char>(Serial.read());
        if (c != '\n' && c != '\r') {
            if (line.length() < 200) line += c;
            continue;
        }
        String cmd = line;
        line = "";
        cmd.trim();
        if (cmd.length() == 0) continue;
        if (cmd == "wifi status") {
            Serial.printf("[console] mode=%d status=%d stored='%s' sta_ip=%s ap_ip=%s\n",
                          (int)WiFi.getMode(), (int)WiFi.status(), WifiManager::storedSsid().c_str(),
                          WiFi.localIP().toString().c_str(), WiFi.softAPIP().toString().c_str());
        } else if (cmd == "wifi forget") {
            WifiManager::clearCredentials();
            Serial.println("[console] cleared, restarting");
            delay(200);
            ESP.restart();
        } else if (cmd.startsWith("wifi ")) {
            String rest = cmd.substring(5);
            rest.trim();
            String ssid, pass;
            if (rest.startsWith("\"")) {
                const int end = rest.indexOf('"', 1);
                if (end < 0) { Serial.println("[console] missing closing quote"); continue; }
                ssid = rest.substring(1, end);
                pass = rest.substring(end + 1);
            } else {
                const int sp = rest.indexOf(' ');
                ssid = sp < 0 ? rest : rest.substring(0, sp);
                pass = sp < 0 ? String() : rest.substring(sp + 1);
            }
            pass.trim();
            if (ssid.length() == 0 || !WifiManager::saveCredentials(ssid.c_str(), pass.c_str())) {
                Serial.println("[console] could not save");
                continue;
            }
            Serial.printf("[console] saved '%s', restarting\n", ssid.c_str());
            delay(200);
            ESP.restart();
        } else {
            Serial.println("[console] commands: wifi <ssid> <password> | wifi forget | wifi status");
        }
    }
}

void networkTask(void*) {
    Serial.println("[net] wifi.begin");
    wifi.begin();
#if !defined(SMARTBREW_NO_BLE) && !defined(SMARTBREW_SIM)
    Serial.println("[net] scale.begin");
    scale.begin();
#endif
    Serial.println("[net] web.begin");
    web->begin();
    ota->begin();  // after web->begin()
    Serial.println("[net] running");
    for (;;) {
        const uint32_t now = millis();
        wifi.poll();
#if !defined(SMARTBREW_NO_BLE) && !defined(SMARTBREW_SIM)
        scale.poll();  // may block for a few seconds while scanning
#endif
        static uint32_t lastLog = 0;
        if (now - lastLog > 5000) {
            lastLog = now;
            Serial.printf("[net] mode=%d ap_clients=%d\n", (int)WiFi.getMode(), WiFi.softAPgetStationNum());
        }
        web->poll(now);
        ota->poll(now);
        pollStartInput(now);
        pollSerialConsole();
        vTaskDelay(pdMS_TO_TICKS(kNetworkPollMs));
    }
}
}  // namespace

void setup() {
    Serial.begin(115200);
    // Safe outputs first: pump disarmed, relay open.
    pump.begin();
    pump.disarm();
#ifdef SMARTBREW_SIM
    Serial.println("*** SIMULATION MODE: no hardware is driven ***");
    relay.begin(-1, -1);  // no relay or button pins
#else
    relay.begin(pins::kBrewRelay, pins::kBrewButtonSense, pins::kBrewRelayActiveHigh, true);
    pressure.begin();
    if (pins::kStartInput >= 0) pinMode(pins::kStartInput, INPUT_PULLUP);
#endif

    // Profile store (also mounts LittleFS). The control loop falls back to the built-in default
    // profile when the active one cannot be loaded (Req 3.3).
    if (!store.begin()) Serial.println("Profile store unavailable, using defaults");
#ifdef SMARTBREW_SIM
    // Seed a demo profile with a target yield so the predictive cutoff can be shown.
    {
        Profile existing;
        if (!store.load("sim-demo", existing)) {
            const Profile demo = simDemoProfile();
            if (store.save(demo)) store.setActive(demo.id);
        }
    }
#endif

    WebServerConfig wcfg;
    wcfg.password = loadPassword();
    web = new WebServer(control, store, wcfg);
    ota = new OtaUpdater(*web, control, pump, relay);

    // Core 1: control loop (loads the active profile in begin()).
    if (!startControlLoopTask(control)) {
        Serial.println("Failed to start control task");
        pump.disarm();
    }
    // Core 0: network and BLE.
    if (xTaskCreatePinnedToCore(networkTask, "network", 12288, nullptr, 1, nullptr, 0) != pdPASS) {
        Serial.println("Failed to start network task");
    }
}

void loop() {
    // All work happens in the pinned tasks.
    vTaskDelay(pdMS_TO_TICKS(1000));
}
#endif
