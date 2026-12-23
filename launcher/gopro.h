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
void disconnect();     // stops auto-reconnect until the next connect(); the
                       // saved camera is kept
void forgetBonds();    // clears stored pairings AND the saved camera; needed to
                       // pair a different camera

// Call once from setup(), after FFat is mounted. Starts the persistent link
// log (/ble.log - see "Link log" below) with a boot line: boot number, reset
// reason, the saved camera. Does NOT touch the radio.
//
// THE DEVICE DOES NOT CONNECT AT POWER-ON (changed 2026-12-05). It used to,
// and reconnecting WAKES a powered-off HERO11, so every device power-up
// switched the camera on. Connecting is now always a button press in the
// GoPro app. Once a link has succeeded, a drop mid-game still reconnects by
// itself until disconnect() or a power-off.
// Once a camera is saved, connect attempts accept only that camera. A GoPro at
// another address is tried only on a button press (or when its advert carries
// our serial's digits) and kept only if its full serial matches the saved one
// - see "Adopting" in gopro.cpp.
void bootLog();
bool hasSavedCamera();

// True when the camera will not take us back and retrying as-is will not fix
// it: it refused to encrypt (lost its key, or the keys disagree), or it was
// seen but refused 3 attempts in a row. The fix is on the CAMERA: put it in
// pairing mode (Connections > Connect Device), and the next attempt pairs
// fresh. NOT "Reset Connections" - that also unpairs the phone. Cleared on
// success.
bool needsPairing();

// True after 2 attempts in a row that heard NO GoPro at all, with a camera
// saved. After a battery pull the HERO11's Bluetooth can stay off while its menu
// says Wireless Connections On; restarting the camera fixes it, pairing intact
// (2026-12-23, 2 of 2). Different advice from needsPairing(). Cleared on success.
bool cameraSilent();

// Battery-swap wait, started when the camera switches itself off. Seconds left
// before the battery may come out, 0 = safe now, -1 = nothing to say (the camera
// has not switched off since the last connect). See g_camOffAt in gopro.cpp.
int swapWaitSeconds();
// One-shot: true once when that wait ends. The launcher buzzes it in any app.
bool takeSwapReadyEvent();

// --- Link log ---------------------------------------------------------------
// Everything the link does, appended to /ble.log on FFat so a failure at the
// rink can be read afterwards: boots and reset reasons, each connect attempt
// and how it ended, scan candidates, encryption results and error codes, bond
// store changes, disconnect reasons and link durations, and the camera's
// model / firmware / serial on each link. Rotates to /ble-old.log at 128 KB.
// Pull it with: python tools/pulllogs.py --port COM7 --ble
// Lines are also echoed to serial as "[gopro] ...".
void linkLog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// USB serial "BLEINFO": the saved camera, bond store and link state, now.
void serialInfo();

State       state();
const char* stateText();
const char* peerName();     // "" until a camera is found
const char* lastError();
bool        isReady();

// --- Commands ---
// All return false if the link is not READY. Each is a single TLV write to the
// command characteristic.
//
// THERE IS DELIBERATELY NO STOP. Set Shutter is explicit on/off rather than a
// toggle, so a device that only ever sends ON cannot stop a recording however
// confused it gets about the camera's state - and stopping the camera by
// accident mid-game costs the whole period. Stop on the camera body.
// NOTE what the return value means: the BLE write was acknowledged by the
// stack. It is NOT evidence the camera did anything - an unencrypted link
// accepts writes and ignores them, which is the trap documented at the top of
// this file. For HiLight, wait for hilightAck() below.
// Tag the current moment - the one that matters here. Pass tagId to have THIS
// tag's answer reported by takeTagResult(); it receives a fresh id (never 0).
// sentMs receives millis() at the PRESS. The tag is QUEUED: it goes out now,
// or - if the camera's ~0.75 s lockout since the last HiLight would refuse it
// - as soon as that has passed, and a refused tag is retried (gopro.cpp,
// "HiLight pacing and retry"). So every tag gets its own marker, up to a few
// seconds late in a scramble; TagResult::sentMs says when the one that landed
// was sent. Returns false only when the link is not READY (nothing queued).
bool hilight(uint32_t* tagId = nullptr, uint32_t* sentMs = nullptr);

// This power-on's number (NVS, counted by bootLog()). millis() restarts on
// every power-on, so a device time means nothing without it.
uint32_t bootNumber();
bool startRecording();      // Set Shutter ON. Never OFF - see above.
bool sleep();               // put the camera to sleep

// --- Did the HiLight actually land? ----------------------------------------
// The camera answers every command on the Command Response characteristic with
// [len][cmd id][status], status 0 == accepted. That reply is the only real
// confirmation a tag was taken; everything before it is us talking to
// ourselves. hilight() starts a PENDING, and this resolves within a BLE round
// trip (tens of ms) or times out.
enum Ack : uint8_t {
  ACK_NONE,      // nothing sent yet this link
  ACK_PENDING,   // sent, waiting for the camera
  ACK_OK,        // the camera accepted it
  ACK_REJECTED,  // the camera answered with a non-zero status
  ACK_TIMEOUT,   // no answer at all - link is up but the camera is not talking
  ACK_COVERED,   // NO LONGER PRODUCED (2026-12-05): refusals are retried now.
                 // Kept so old readers of the enum still compile.
};
Ack     hilightAck();
uint8_t hilightAckStatus();   // the camera's status byte when ACK_REJECTED

// Tags the CAMERA confirmed since begin() - deliberately NOT reset on a
// reconnect, because a link that drops mid-game must not zero the number you
// are comparing against the footage. If the footage has fewer HiLights than
// this, the camera deduped or dropped them and the device is not at fault.
uint32_t hilightsConfirmed();

// One-shot, same contract as takeLinkLostEvent(): true exactly once after a
// HiLight fails to land. The launcher turns it into an alert buzz so a tag
// lost during a game is felt at the time, not discovered in the edit.
bool takeHilightFailEvent();

// The answer to ONE tracked tag (see hilight(tagId)), oldest first. Unlike
// hilightAck(), which only knows about the latest tag, this cannot confuse two
// quick shots: the camera answers commands in the order they were sent, so
// each answer is matched to the oldest tag still waiting. result is ACK_OK,
// ACK_REJECTED (refused on every retry; status = the camera's byte) or
// ACK_TIMEOUT (no answer within 2 s of a send, never sent in time, or the link
// dropped first). Returns false when nothing is waiting.
struct TagResult {
  uint32_t id;
  Ack      result;
  uint8_t  status;
  uint32_t sentMs;   // millis() of the send that produced this answer - where
                     // the marker sits. Differs from the press when it waited.
};
bool takeTagResult(TagResult& out);

// --- What the camera says it is doing --------------------------------------
// Not what we asked it to do. The device registers for status pushes on the
// Query characteristic, so this is the camera's own report; it stays UNKNOWN
// until the camera has actually said something, and returns to UNKNOWN the
// moment the link drops. Never render a guess as if it were this.
enum Rec : uint8_t {
  REC_UNKNOWN,   // no link, or the camera has not reported yet
  REC_STOPPED,
  REC_ACTIVE,
};
Rec recording();

// --- Camera health: will it last the game? ---------------------------------
// Same contract as recording(): the camera's own report, pushed on change,
// and "unknown" (-1 / false / "") until it has said something or after the
// link drops. Verified on a HERO11 Black - see ble.md, "Camera health".
int     batteryPct();         // 0-100, -1 unknown
int32_t videoSecondsLeft();   // recording time left at current settings, -1 unknown
int     storageStatus();      // 0 OK, 1 full, 2 removed, 3 format error, 4 busy,
                              // 8 swapped; -1 unknown
bool    overheating();
bool    tooCold();

// "" when nothing is wrong with the card or temperature; otherwise a short
// label for the screen ("CARD FULL", "NO CARD", "HOT", "COLD", ...).
const char* healthProblem();

// True when anything is at or past its LOW threshold (battery <= 20%, video
// <= 20 min) or healthProblem() is non-empty. For colouring a status line.
bool healthLow();

// One-shot, same contract as takeLinkLostEvent(): true once each time a
// health condition gets WORSE - battery 20% then 10%, video 20 min then 5 min,
// a card problem, overheating, too cold. A condition that has buzzed stays
// quiet until it clears, including across a reconnect.
bool takeHealthAlertEvent();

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
