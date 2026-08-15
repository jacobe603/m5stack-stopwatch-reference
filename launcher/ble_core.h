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

// The name Windows shows in its Bluetooth device list, and the name the GoPro
// sees. Must be set before the first acquire() to take effect.
void setName(const char* name);

}  // namespace blecore
