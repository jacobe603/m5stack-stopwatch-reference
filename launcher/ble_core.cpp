#include "ble_core.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <string.h>

namespace blecore {

namespace {
constexpr int MAX_GATT = 4;
GattBuilder g_gatt[MAX_GATT] = {nullptr};
int  g_gattCount = 0;

constexpr int MAX_CONN_CB = 4;
ConnHandler g_conn[MAX_CONN_CB] = {nullptr};
int  g_connCount = 0;
int  g_links = 0;             // centrals currently attached

int  g_refs = 0;
char g_name[32] = "Claude StopWatch";
bool g_advHid = false;
bool g_advNus = false;

const NimBLEUUID UUID_HID((uint16_t)0x1812);
const NimBLEUUID UUID_NUS("6e400001-b5a3-f393-e0a9-e50e24dcca9e");

void fanout(bool connected) {
  for (int i = 0; i < g_connCount; i++) g_conn[i](connected);
}

// The single owner of the server callbacks - see the note in ble_core.h.
class ServerCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, NimBLEConnInfo&) override {
    g_links++;
    Serial.printf("BLE: central connected (%d link(s))\n", g_links);
    fanout(true);
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int reason) override {
    if (g_links > 0) g_links--;
    Serial.printf("BLE: central disconnected, reason=%d (%d link(s))\n",
                  reason, g_links);
    fanout(g_links > 0);
    // Advertising stops on connect and has to be restarted, or the device
    // becomes invisible after its first host ever disconnects. Done once here
    // rather than in each peripheral, which is the same de-duplication as the
    // callbacks themselves.
    if (g_links == 0) refreshAdvertising();
  }
};
ServerCB g_serverCB;
}  // namespace

void setName(const char* name) {
  if (name && *name) snprintf(g_name, sizeof(g_name), "%s", name);
}

void registerGatt(GattBuilder fn) {
  if (!fn || g_gattCount >= MAX_GATT) return;
  for (int i = 0; i < g_gattCount; i++) if (g_gatt[i] == fn) return;  // idempotent
  g_gatt[g_gattCount++] = fn;
}

void registerConn(ConnHandler fn) {
  if (!fn || g_connCount >= MAX_CONN_CB) return;
  for (int i = 0; i < g_connCount; i++) if (g_conn[i] == fn) return;  // idempotent
  g_conn[g_connCount++] = fn;
}

int connCount() { return g_links; }

void acquire() {
  if (g_refs++ > 0) return;

  NimBLEDevice::init(g_name);
  NimBLEDevice::setPower(3);   // dBm

  // One security policy serves both roles:
  //   - the GoPro refuses to act on commands over an unencrypted link
  //   - Windows expects a bonded HID keyboard so it reconnects on its own
  // Bonding on, MITM off, secure connections on. IO capability "none" means
  // Just Works pairing, since this device has no keypad to type a passkey into
  // and no way for a host to read one back.
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  // Build the WHOLE GATT database, then start the server once. Every
  // peripheral's services exist from this moment regardless of which app the
  // user opens - advertising, not registration, is what controls visibility.
  NimBLEServer* server = NimBLEDevice::createServer();
  // Set BEFORE the builders run, so a builder that calls setCallbacks() itself
  // is an obvious break rather than a silent one.
  server->setCallbacks(&g_serverCB, false);
  g_links = 0;
  for (int i = 0; i < g_gattCount; i++) g_gatt[i]((void*)server);
  server->start();
  Serial.printf("BLE: stack up, %d service builder(s) registered\n", g_gattCount);
}

void release() {
  if (g_refs == 0) return;
  if (--g_refs > 0) return;
  g_advHid = g_advNus = false;
  g_links = 0;
  NimBLEDevice::deinit(true);
}

bool up() { return g_refs > 0; }

const char* name() { return g_name; }

void advertiseHid(bool on) { g_advHid = on; refreshAdvertising(); }
void advertiseNus(bool on) { g_advNus = on; refreshAdvertising(); }

void refreshAdvertising() {
  if (g_refs == 0) return;
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->stop();

  if (!g_advHid && !g_advNus) return;

  // Advertisement: flags + service UUIDs (+ appearance for HID).
  // Budget: 3 + 4(appearance) + 4(0x1812) + 18(NUS 128-bit) = 29 of 31.
  NimBLEAdvertisementData advData;
  advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  if (g_advHid) {
    advData.setAppearance(0x03C1);        // keyboard, so Windows shows the right icon
    advData.addServiceUUID(UUID_HID);
  }
  if (g_advNus) advData.addServiceUUID(UUID_NUS);

  // Scan response carries the name - its own 31-byte budget, so a long name
  // cannot squeeze out the service UUID that makes the device findable.
  NimBLEAdvertisementData scanData;
  scanData.setName(g_name);

  adv->setAdvertisementData(advData);
  adv->setScanResponseData(scanData);

  const bool ok = adv->start();
  Serial.printf("BLE adv: hid=%d nus=%d name='%s' start=%s\n",
                (int)g_advHid, (int)g_advNus, g_name, ok ? "OK" : "FAILED");
}

}  // namespace blecore
