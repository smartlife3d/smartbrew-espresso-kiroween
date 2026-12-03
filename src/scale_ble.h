#pragma once
// Scale client: BLE weight samples published as a snapshot (Requirements 6.1, 8.5).
// The snapshot, abstract interface and packet decoder have no Arduino includes so
// control logic and native tests can use fakes. The BLE implementation is firmware only.
#include <cstddef>
#include <cstdint>

namespace espresso {

// Latest scale state, as read by the Control_Loop.
struct ScaleSnapshot {
    uint32_t timestampMs = 0;  // millis() when the sample was received (0 = never)
    float grams = 0.0f;
    bool connected = false;
};

class Scale {
public:
    virtual ~Scale() = default;
    // Latest snapshot. Never blocks the caller.
    virtual ScaleSnapshot snapshot() const = 0;
    // Sends a tare command. Returns true if the command was written to the scale.
    // Verifying that the weight settled near zero is the Pre-brew_Check's job (8.7).
    virtual bool tare() = 0;
};

// Decent Scale GATT layout (the protocol used for bring-up; others can be added by
// providing another ScaleProtocol).
struct ScaleProtocol {
    const char* serviceUuid;
    const char* notifyCharUuid;  // weight notifications
    const char* writeCharUuid;   // commands (tare)
    // Decodes a notification into grams. Returns false if the packet is not a weight packet.
    bool (*decodeWeight)(const uint8_t* data, size_t len, float* gramsOut);
    // Writes the tare command into out (capacity >= 8); returns its length.
    size_t (*buildTare)(uint8_t* out, uint8_t counter);
};

// Decent Scale: 7-byte packets, 0x03 0xCE <int16 BE weight in 0.1 g> ... <xor>.
inline bool decodeDecentWeight(const uint8_t* data, size_t len, float* gramsOut) {
    if (data == nullptr || gramsOut == nullptr || len < 4) return false;
    if (data[0] != 0x03) return false;
    if (data[1] != 0xCE && data[1] != 0xCA) return false;  // weight (stable / changing)
    const int16_t raw = static_cast<int16_t>((static_cast<uint16_t>(data[2]) << 8) | data[3]);
    *gramsOut = static_cast<float>(raw) / 10.0f;
    return true;
}

// Tare: 0x03 0x0F <counter> 0 0 0 <xor of first six bytes>.
inline size_t buildDecentTare(uint8_t* out, uint8_t counter) {
    out[0] = 0x03;
    out[1] = 0x0F;
    out[2] = counter;
    out[3] = out[4] = out[5] = 0x00;
    out[6] = static_cast<uint8_t>(out[0] ^ out[1] ^ out[2] ^ out[3] ^ out[4] ^ out[5]);
    return 7;
}

inline const ScaleProtocol& decentScaleProtocol() {
    static const ScaleProtocol p = {
        "0000FFF0-0000-1000-8000-00805F9B34FB",
        "0000FFF4-0000-1000-8000-00805F9B34FB",
        "000036F5-0000-1000-8000-00805F9B34FB",
        &decodeDecentWeight,
        &buildDecentTare,
    };
    return p;
}

#ifndef NATIVE_TEST
// Firmware-only BLE implementation. Call begin() once, then poll() periodically from
// the Network task (it may block for a few seconds while scanning/connecting).
class ScaleBle : public Scale {
public:
    // targetAddress: paired scale's MAC ("aa:bb:cc:dd:ee:ff"); empty = first device
    // advertising the protocol's service.
    explicit ScaleBle(const ScaleProtocol& protocol = decentScaleProtocol());
    ~ScaleBle() override;

    void begin(const char* targetAddress = "");
    // Drives reconnection. Cheap when connected or between retries.
    void poll();

    ScaleSnapshot snapshot() const override;
    bool tare() override;

    // Internal: called from BLE callbacks.
    void onNotify(const uint8_t* data, size_t len);
    void onDisconnect();

private:
    bool connectOnce();
    void publish(float grams, bool connected, bool newSample);

    struct Impl;
    Impl* impl_;
    const ScaleProtocol& protocol_;
};
#endif

}  // namespace espresso
