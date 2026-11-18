#include "ble_core.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <string.h>

namespace blecore {

namespace {
int  g_refs = 0;
char g_name[32] = "Goalie StopWatch";
}  // namespace

void setName(const char* name) {
  if (name && *name) snprintf(g_name, sizeof(g_name), "%s", name);
}

void acquire() {
  if (g_refs++ > 0) return;

  NimBLEDevice::init(g_name);
  NimBLEDevice::setPower(3);   // dBm

  // The GoPro refuses to act on commands over an unencrypted link, so the
  // link must bond. Bonding on, MITM off, secure connections on. IO capability
  // "none" means Just Works pairing: this device has no keypad to type a
  // passkey into and no way for the camera to read one back.
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  Serial.println("BLE: stack up (central only)");
}

void release() {
  if (g_refs == 0) return;
  if (--g_refs > 0) return;
  NimBLEDevice::deinit(true);
}

bool up() { return g_refs > 0; }

const char* name() { return g_name; }

}  // namespace blecore
