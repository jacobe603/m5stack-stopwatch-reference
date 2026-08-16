// Shared NimBLE lifecycle.
//
// Two subsystems want the radio at once and in opposite roles:
//
//   gopro.cpp  is a BLE CENTRAL  (it connects out to a camera)
//   hid.cpp    is a BLE PERIPHERAL (Windows connects in to it)
//
// NimBLE supports both simultaneously, but `NimBLEDevice::init()` and
// `deinit()` are global. Without coordination, closing the GoPro app would
// tear down the stack out from under an active HID link, and vice versa.
//
// So the stack is reference counted: it comes up on the first acquire() and
// only goes down on the last release().

#pragma once

#include <stdint.h>

namespace blecore {

// Idempotent. Initialises NimBLE and applies the shared security policy on the
// first call; afterwards just increments the reference count.
void acquire();

// Decrements. Tears the stack down only when the count reaches zero.
void release();

bool up();

// The configured name, for advertising data. NimBLE puts the device name in
// the GAP service but NOT automatically into the advertisement, so it has to
// be added explicitly or hosts fall back to a generic name.
const char* name();

// --- Advertising ------------------------------------------------------------
// A BLE advertisement is capped at 31 BYTES. Flags cost 3, a 128-bit service
// UUID costs 18, a 16-bit one costs 4, appearance costs 4, and the name costs
// 2 + its length. Asking for a 128-bit UUID plus an 18-character name is 41
// bytes and simply fails - the device advertises nothing usable and no picker
// can see it.
//
// So advertising is built centrally: service UUIDs go in the advertisement and
// the NAME GOES IN THE SCAN RESPONSE, which is a second 31-byte budget. Both
// peripherals register here rather than each stamping on the shared object.
void advertiseHid(bool on);   // HID keyboard: appearance + 0x1812
void advertiseNus(bool on);   // Nordic UART: the Claude buddy service
void refreshAdvertising();

// The name Windows shows in its Bluetooth device list, and the name the GoPro
// sees. Must be set before the first acquire() to take effect.
void setName(const char* name);

}  // namespace blecore
