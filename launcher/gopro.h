// GoPro BLE control (Open GoPro 2.0).
//
// Split from the UI deliberately: the shot counter will eventually call
// gopro::hilight() directly when a save or goal is logged, so the transport
// must not live inside an app's screen code.
//
// Everything here is verified against GoPro's own SDK sources rather than
// blog posts - see ble.md for the provenance of every constant.
//
// THE TRAP, up front: the GoPro will let you connect, discover services and
// write to the command characteristic WITHOUT SECURITY, and silently ignore
// every command. Writes "succeed". Nothing happens. The camera requires an
// encrypted, bonded link, so NimBLE must be told to bond before connecting
// and secureConnection() must be called after. This burned an ESP32-S3 user
// in gopro/OpenGoPro discussion #894 and would have burned us.

#pragma once

#include <Arduino.h>

namespace gopro {

enum State : uint8_t {
  OFF,          // BLE stack not started
  IDLE,         // started, not connected
  SCANNING,
  CONNECTING,
  SECURING,     // bonding / encrypting - the step that must not be skipped
  READY,        // connected, encrypted, characteristics resolved
  FAILED,
};

void begin();          // start the BLE stack
void end();            // disconnect and stop the stack (frees the radio)

void connect();        // async: scan, connect, bond, discover
void disconnect();
void forgetBonds();    // clears stored pairings; needed to re-pair a camera

State       state();
const char* stateText();
const char* peerName();     // "" until a camera is found
const char* lastError();
bool        isReady();

// --- Commands ---
// All return false if the link is not READY. Each is a single TLV write to the
// command characteristic.
bool hilight();             // tag the current moment - the one that matters here
bool shutter(bool on);      // start / stop recording
bool sleep();               // put the camera to sleep

// Call from the LAUNCHER loop, every iteration, regardless of which app is
// active. Sends the keep-alive the camera needs to hold the link open, and
// drives automatic reconnection.
void service();

// Auto-reconnect turns itself on after the first successful link and off on an
// explicit disconnect, so "I meant to disconnect" is never overridden.
bool autoReconnectEnabled();

// One-shot: returns true exactly once after an established link drops. The
// launcher turns this into an alert buzz so a link lost mid-period is noticed
// during the game rather than discovered afterwards.
bool takeLinkLostEvent();

}  // namespace gopro
