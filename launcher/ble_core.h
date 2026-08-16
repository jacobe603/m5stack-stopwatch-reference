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

// --- GATT database ----------------------------------------------------------
// NimBLE requires every service to exist BEFORE NimBLEServer::start(). A
// service added afterwards may never be registered, and the symptom is nasty:
// the peer connects, discovery succeeds, and the characteristic is simply
// absent - "Characteristic 6e400003-... was not found!". It is intermittent,
// because whether it works depends on which app happened to open first.
//
// So services do not build themselves lazily. Each peripheral registers a
// builder at boot, and acquire() runs every builder and starts the server
// exactly once. Registration must happen before the first acquire().
class NimBLEServerFwd;
typedef void (*GattBuilder)(void* server);   // void* to keep NimBLE out of this header
void registerGatt(GattBuilder fn);

// --- Connection callbacks ---------------------------------------------------
// NimBLEServer holds exactly ONE callbacks pointer, and setCallbacks() REPLACES
// it rather than chaining. Two peripherals each calling it means the second one
// to build silently disables the first: the host connects, that peripheral's
// onConnect never fires, and it reports "not connected" forever while the link
// is plainly up. The keyboard died exactly this way when the Claude buddy was
// added, because buddy's builder runs second.
//
// So the server callbacks have ONE owner - this file - and everyone else
// registers a handler here. `connected` is whether ANY central is attached,
// which is what both peripherals actually mean: they share the one link.
typedef void (*ConnHandler)(bool connected);
void registerConn(ConnHandler fn);

// How many centrals are currently attached.
int connCount();

// The name Windows shows in its Bluetooth device list, and the name the GoPro
// sees. Must be set before the first acquire() to take effect.
void setName(const char* name);

}  // namespace blecore
