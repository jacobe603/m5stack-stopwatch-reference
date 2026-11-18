// Shared NimBLE lifecycle.
//
// The only BLE user is gopro.cpp, a CENTRAL that connects out to a camera.
// The device runs no peripherals and no GATT server, and never advertises.
//
// The stack is still reference counted rather than owned by gopro.cpp, so a
// second BLE user can be added later without the two tearing the stack down
// out from under each other: it comes up on the first acquire() and only goes
// down on the last release().
//
// History: this file used to also serve a BLE HID keyboard and the Claude
// desktop buddy (both peripherals). Those were removed for the hockey build;
// tag `full-launcher-with-buddy-hid` has them, along with the rules for mixing
// a central and peripherals on one stack (GATT registered before the server
// starts, one owner for the server callbacks, the 31-byte advertisement).

#pragma once

#include <stdint.h>

namespace blecore {

// Idempotent. Initialises NimBLE and applies the security policy on the first
// call; afterwards just increments the reference count.
void acquire();

// Decrements. Tears the stack down only when the count reaches zero.
void release();

bool up();

const char* name();

// The name the GoPro sees for this device. Must be set before the first
// acquire() to take effect - NimBLE bakes it in at init().
void setName(const char* name);

}  // namespace blecore
