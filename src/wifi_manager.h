#pragma once
// Wi-Fi manager: join stored credentials, fall back to an access point, advertise mDNS
// (Requirements 13.1, 13.2, 13.3). Runs only in the Network task and never touches the
// Control_Loop (13.6). The join-timeout decision is pure logic; the radio code is firmware only.
#include <cstdint>
#include <string>

namespace espresso {

constexpr uint32_t kWifiJoinTimeoutMs = 30000;
constexpr const char* kMdnsHostname = "smartbrew";  // reachable as smartbrew.local
constexpr const char* kApSsid = "SmartBrew-Setup";

enum class WifiMode : uint8_t {
    Idle,        // begin() not yet called
    Joining,     // station join in progress
    Station,     // joined the configured network
    AccessPoint  // configuration access point is running
};

// Pure decision for one poll step while Joining.
enum class JoinAction : uint8_t { Wait, Connected, FallBackToAp };

// elapsedMs: time since the join attempt started (unsigned subtraction, wrap-safe).
inline JoinAction decideJoin(bool connected, uint32_t elapsedMs) {
    if (connected) return JoinAction::Connected;
    return elapsedMs >= kWifiJoinTimeoutMs ? JoinAction::FallBackToAp : JoinAction::Wait;
}

#ifndef NATIVE_TEST
class WifiManager {
public:
    // Starts joining stored credentials, or the access point when none are stored (13.1, 13.2).
    // Non-blocking.
    void begin();
    // Drives the 30 s join timeout and AP fallback (13.3). Cheap; call from the Network task.
    void poll();

    WifiMode mode() const { return mode_; }

    // Stores credentials (empty ssid is rejected). Takes effect on the next begin().
    static bool saveCredentials(const char* ssid, const char* password);
    static bool hasCredentials();
    // Removes stored credentials; the next begin() starts the setup access point.
    static bool clearCredentials();
    // SSID of the stored network ("" when none).
    static std::string storedSsid();

private:
    void startAccessPoint();
    void startMdns();

    volatile WifiMode mode_ = WifiMode::Idle;
    uint32_t joinStartMs_ = 0;
    bool mdnsStarted_ = false;
};
#endif

}  // namespace espresso
