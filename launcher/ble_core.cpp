#include "ble_core.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <string.h>

namespace blecore {

namespace {
constexpr int MAX_GATT = 4;
GattBuilder g_gatt[MAX_GATT] = {nullptr};
int  g_gattCount = 0;
int  g_refs = 0;
char g_name[32] = "Claude StopWatch";
bool g_advHid = false;
bool g_advNus = false;

const NimBLEUUID UUID_HID((uint16_t)0x1812);
const NimBLEUUID UUID_NUS("6e400001-b5a3-f393-e0a9-e50e24dcca9e");
}  // namespace

void setName(const char* name) {
  if (name && *name) snprintf(g_name, sizeof(g_name), "%s", name);
}

void registerGatt(GattBuilder fn) {
  if (!fn || g_gattCount >= MAX_GATT) return;
  for (int i = 0; i < g_gattCount; i++) if (g_gatt[i] == fn) return;  // idempotent
  g_gatt[g_gattCount++] = fn;
}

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
  for (int i = 0; i < g_gattCount; i++) g_gatt[i]((void*)server);
  server->start();
  Serial.printf("BLE: stack up, %d service builder(s) registered\n", g_gattCount);
}

void release() {
  if (g_refs == 0) return;
  if (--g_refs > 0) return;
  g_advHid = g_advNus = false;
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
