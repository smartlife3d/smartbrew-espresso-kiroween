// Firmware-only. The whole file is skipped when building for the host.
#if defined(ARDUINO) && !defined(NATIVE_TEST)

#include "wifi_manager.h"

#include <Arduino.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WiFi.h>

namespace espresso {

namespace {
constexpr const char* kNs = "wifi";
constexpr const char* kKeySsid = "ssid";
constexpr const char* kKeyPass = "pass";
}  // namespace

bool WifiManager::saveCredentials(const char* ssid, const char* password) {
    if (ssid == nullptr || ssid[0] == '\0') return false;
    Preferences p;
    if (!p.begin(kNs, false)) return false;
    const bool ok = p.putString(kKeySsid, ssid) > 0 &&
                    (p.putString(kKeyPass, password ? password : "") >= 0);
    p.end();
    return ok;
}

bool WifiManager::hasCredentials() {
    Preferences p;
    if (!p.begin(kNs, true)) return false;
    const bool has = p.getString(kKeySsid, "").length() > 0;
    p.end();
    return has;
}

bool WifiManager::clearCredentials() {
    Preferences p;
    if (!p.begin(kNs, false)) return false;
    const bool ok = p.clear();
    p.end();
    return ok;
}

std::string WifiManager::storedSsid() {
    Preferences p;
    if (!p.begin(kNs, true)) return "";
    const String s = p.getString(kKeySsid, "");
    p.end();
    return s.c_str();
}

void WifiManager::begin() {
    Preferences p;
    String ssid, pass;
    if (p.begin(kNs, true)) {
        ssid = p.getString(kKeySsid, "");
        pass = p.getString(kKeyPass, "");
        p.end();
    }
    if (ssid.length() == 0) {  // 13.1
        startAccessPoint();
        return;
    }
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(kMdnsHostname);
    WiFi.begin(ssid.c_str(), pass.c_str());
    WiFi.setTxPower(WIFI_POWER_8_5dBm);  // this board's RF stage is unreliable at full power
    Serial.printf("[wifi] joining '%s'\n", ssid.c_str());
    joinStartMs_ = millis();
    mode_ = WifiMode::Joining;
}

void WifiManager::poll() {
    if (mode_ != WifiMode::Joining) return;
    switch (decideJoin(WiFi.status() == WL_CONNECTED, millis() - joinStartMs_)) {
        case JoinAction::Connected:  // 13.2
            mode_ = WifiMode::Station;
            Serial.printf("[wifi] connected, ip %s  (http://%s.local/)\n",
                          WiFi.localIP().toString().c_str(), kMdnsHostname);
            startMdns();
            break;
        case JoinAction::FallBackToAp:  // 13.3
            Serial.println("[wifi] join timed out, starting setup access point");
            WiFi.disconnect(true);
            startAccessPoint();
            break;
        case JoinAction::Wait:
            break;
    }
}

void WifiManager::startAccessPoint() {
    WiFi.mode(WIFI_AP_STA);
    // Diagnostic: prove the radio receives by listing nearby networks.
    const int n = WiFi.scanNetworks();
    Serial.printf("[wifi] scan found %d networks\n", n);
    for (int i = 0; i < n && i < 10; ++i)
        Serial.printf("[wifi]   %-32s ch%-2d %d dBm\n", WiFi.SSID(i).c_str(), WiFi.channel(i), WiFi.RSSI(i));
    WiFi.scanDelete();
    const bool ok = WiFi.softAP(kApSsid, nullptr, 6);
    // Lower TX power: some ESP32-S3 boards brown out the RF stage or detune at 20 dBm.
    WiFi.setTxPower(WIFI_POWER_8_5dBm);
    Serial.printf("[wifi] softAP '%s' %s, ip %s, mac %s, tx %d\n", kApSsid, ok ? "started" : "FAILED",
                  WiFi.softAPIP().toString().c_str(), WiFi.softAPmacAddress().c_str(),
                  (int)WiFi.getTxPower());
    mode_ = WifiMode::AccessPoint;
    startMdns();  // also reachable by name from a client on the AP
}

void WifiManager::startMdns() {
    if (mdnsStarted_) MDNS.end();
    mdnsStarted_ = MDNS.begin(kMdnsHostname);
    if (mdnsStarted_) MDNS.addService("http", "tcp", 80);
}

}  // namespace espresso

#endif
