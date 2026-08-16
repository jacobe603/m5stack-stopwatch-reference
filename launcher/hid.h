// BLE HID keyboard.
//
// Makes the StopWatch appear to Windows (or Android, or anything that accepts
// a BLE keyboard) as a two-button keyboard that can type a stored string.
//
// --- READ THIS BEFORE RELYING ON IT AT THE WINDOWS SIGN-IN SCREEN ----------
//
// Windows does NOT bring the Bluetooth LE stack up early enough to use a BLE
// keyboard at the sign-in screen after a COLD BOOT or REBOOT. The radio and
// the bonding information are not available to the logon desktop until a user
// session exists.
//
// What actually works:
//
//   Reboot -> sign-in screen        NO  (this is the case that motivated it)
//   Sign out -> sign-in screen      Usually yes, the stack is already running
//   Lock (Win+L) -> lock screen     Usually yes
//   Anywhere inside a session       Yes
//
// This is a Windows platform limitation, not something the firmware can fix.
// A USB HID device would work at the sign-in screen - but this board's USB
// port is a native USB-Serial/JTAG peripheral used for flashing, and turning
// it into a USB HID gadget means giving that up.
//
// So: useful as a lock-screen unlock helper and an in-session macro key.
// Not a substitute for typing your username after a reboot.
//
// --- Storing text in firmware ----------------------------------------------
//
// HID_TEXT lives in config.h, which is gitignored. Be aware that anything
// compiled into the binary can be recovered from a flash dump by anyone
// holding the device, and the device will type it to any host it is bonded
// with, on a button press. A username is a reasonable thing to store this way.
// A password is not.

#pragma once

#include <stdint.h>
#include <stddef.h>

namespace hid {

// Registers the GATT builder with blecore. Call once at boot, BEFORE anything
// brings the BLE stack up - see the GATT note in ble_core.h.
void registerGatt();

void begin();          // start advertising as a keyboard
void end();            // stop and release the radio
bool isRunning();
bool isConnected();    // a host is connected AND has subscribed to reports

// Types an ASCII string, one key at a time, with a small inter-key delay.
// Returns false if no host is connected. Newline is sent as Enter and tab as
// Tab, so a stored string can navigate a form.
bool typeText(const char* text);

// Single named keys, for chaining after typeText().
bool pressEnter();
bool pressTab();

}  // namespace hid
