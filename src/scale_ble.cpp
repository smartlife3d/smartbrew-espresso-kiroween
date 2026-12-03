// Firmware-only: skipped in native test builds.
#ifndef NATIVE_TEST
#include "scale_ble.h"

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEClient.h>
#include <string>

namespace espresso {

namespace {
constexpr uint32_t kScanSeconds = 3;
constexpr uint32_t kRetryIntervalMs = 5000;
}  // namespace

struct ScaleBle::Impl {
    SemaphoreHandle_t mutex = nullptr;
    ScaleSnapshot snap;                    // guarded by mutex
    mutable ScaleSnapshot lastRead;        // fallback if the mutex is busy
    BLEClient* client = nullptr;
    BLERemoteCharacteristic* writeChar = nullptr;
    std::string target;
    uint32_t lastAttemptMs = 0;
    bool attempted = false;
    uint8_t tareCounter = 0;
    volatile bool connected = false;
};

namespace {
class ClientCb : public BLEClientCallbacks {
public:
    explicit ClientCb(ScaleBle* owner) : owner_(owner) {}
    void onConnect(BLEClient*) override {}
    void onDisconnect(BLEClient*) override { owner_->onDisconnect(); }
private:
    ScaleBle* owner_;
};
ClientCb* gClientCb = nullptr;
}  // namespace

ScaleBle::ScaleBle(const ScaleProtocol& protocol) : impl_(new Impl()), protocol_(protocol) {
    impl_->mutex = xSemaphoreCreateMutex();
}

ScaleBle::~ScaleBle() {
    if (impl_->mutex) vSemaphoreDelete(impl_->mutex);
    delete impl_;
}

void ScaleBle::begin(const char* targetAddress) {
    impl_->target = targetAddress ? targetAddress : "";
    if (!BLEDevice::getInitialized()) BLEDevice::init("");
    if (!gClientCb) gClientCb = new ClientCb(this);
}

void ScaleBle::publish(float grams, bool connected, bool newSample) {
    if (xSemaphoreTake(impl_->mutex, pdMS_TO_TICKS(5)) != pdTRUE) return;
    impl_->snap.connected = connected;
    if (newSample) {
        impl_->snap.grams = grams;
        impl_->snap.timestampMs = millis();
    }
    xSemaphoreGive(impl_->mutex);
}

ScaleSnapshot ScaleBle::snapshot() const {
    // The Control_Loop must never block: on contention return the previous copy.
    if (xSemaphoreTake(impl_->mutex, 0) == pdTRUE) {
        impl_->lastRead = impl_->snap;
        xSemaphoreGive(impl_->mutex);
    }
    return impl_->lastRead;
}

void ScaleBle::onNotify(const uint8_t* data, size_t len) {
    float grams = 0.0f;
    if (protocol_.decodeWeight(data, len, &grams)) publish(grams, true, true);
}

void ScaleBle::onDisconnect() {
    impl_->connected = false;
    impl_->writeChar = nullptr;
    publish(0.0f, false, false);
}

bool ScaleBle::connectOnce() {
    const BLEUUID serviceUuid(protocol_.serviceUuid);
    BLEAddress address(String(impl_->target.empty() ? "00:00:00:00:00:00" : impl_->target.c_str()));

    if (impl_->target.empty()) {
        BLEScan* scan = BLEDevice::getScan();
        scan->setActiveScan(true);
        BLEScanResults* results = scan->start(kScanSeconds, false);
        bool found = false;
        for (int i = 0; results && i < results->getCount(); ++i) {
            BLEAdvertisedDevice dev = results->getDevice(i);
            if (dev.haveServiceUUID() && dev.isAdvertisingService(serviceUuid)) {
                address = dev.getAddress();
                found = true;
                break;
            }
        }
        scan->clearResults();
        if (!found) return false;
    }

    if (impl_->client == nullptr) {
        impl_->client = BLEDevice::createClient();
        impl_->client->setClientCallbacks(gClientCb);
    }
    if (!impl_->client->connect(address)) return false;

    BLERemoteService* svc = impl_->client->getService(serviceUuid);
    BLERemoteCharacteristic* notifyChar =
        svc ? svc->getCharacteristic(BLEUUID(protocol_.notifyCharUuid)) : nullptr;
    BLERemoteCharacteristic* writeChar =
        svc ? svc->getCharacteristic(BLEUUID(protocol_.writeCharUuid)) : nullptr;
    if (!notifyChar || !notifyChar->canNotify() || !writeChar) {
        impl_->client->disconnect();
        return false;
    }
    notifyChar->registerForNotify([this](BLERemoteCharacteristic*, uint8_t* data, size_t len,
                                         bool) { this->onNotify(data, len); });
    impl_->writeChar = writeChar;
    impl_->connected = true;
    publish(0.0f, true, false);
    return true;
}

void ScaleBle::poll() {
    if (impl_->connected) return;
    const uint32_t now = millis();
    if (impl_->attempted && now - impl_->lastAttemptMs < kRetryIntervalMs) return;
    impl_->attempted = true;
    impl_->lastAttemptMs = now;
    connectOnce();
}

bool ScaleBle::tare() {
    if (!impl_->connected || impl_->writeChar == nullptr) return false;
    uint8_t buf[8];
    const size_t n = protocol_.buildTare(buf, impl_->tareCounter++);
    impl_->writeChar->writeValue(buf, n, false);
    return true;
}

}  // namespace espresso
#endif
