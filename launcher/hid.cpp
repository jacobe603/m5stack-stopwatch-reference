#include "hid.h"
#include "ble_core.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>

namespace hid {

namespace {

// Standard boot-protocol keyboard: 8-byte input report
// [modifiers][reserved][key1..key6], plus a 1-byte LED output report.
const uint8_t REPORT_MAP[] = {
  0x05, 0x01,        // Usage Page (Generic Desktop)
  0x09, 0x06,        // Usage (Keyboard)
  0xA1, 0x01,        // Collection (Application)
  0x85, 0x01,        //   Report ID (1)
  0x05, 0x07,        //   Usage Page (Keyboard/Keypad)
  0x19, 0xE0,        //   Usage Minimum (Left Control)
  0x29, 0xE7,        //   Usage Maximum (Right GUI)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x08,        //   Report Count (8)
  0x81, 0x02,        //   Input (Data,Var,Abs)   - modifier byte
  0x95, 0x01,        //   Report Count (1)
  0x75, 0x08,        //   Report Size (8)
  0x81, 0x01,        //   Input (Const)          - reserved byte
  0x95, 0x05,        //   Report Count (5)
  0x75, 0x01,        //   Report Size (1)
  0x05, 0x08,        //   Usage Page (LEDs)
  0x19, 0x01,        //   Usage Minimum (Num Lock)
  0x29, 0x05,        //   Usage Maximum (Kana)
  0x91, 0x02,        //   Output (Data,Var,Abs)  - LED report
  0x95, 0x01,        //   Report Count (1)
  0x75, 0x03,        //   Report Size (3)
  0x91, 0x01,        //   Output (Const)         - LED padding
  0x95, 0x06,        //   Report Count (6)
  0x75, 0x08,        //   Report Size (8)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x65,        //   Logical Maximum (101)
  0x05, 0x07,        //   Usage Page (Keyboard/Keypad)
  0x19, 0x00,        //   Usage Minimum (0)
  0x29, 0x65,        //   Usage Maximum (101)
  0x81, 0x00,        //   Input (Data,Array)     - up to 6 concurrent keys
  0xC0               // End Collection
};

constexpr uint8_t REPORT_ID = 1;
constexpr uint8_t MOD_SHIFT = 0x02;

// Inter-key delay. Hosts drop keys sent faster than they poll, and a login
// field that silently loses characters is worse than a slow one. 20 ms is
// deliberately conservative: a 20-character string still types in under a
// second, and dropped characters are the failure that actually matters.
constexpr uint32_t KEY_DELAY_MS = 20;

// Let the connection settle before the first keystroke. The first report after
// a period of idleness is the one most likely to be missed.
constexpr uint32_t FIRST_KEY_SETTLE_MS = 40;

NimBLEServer*         g_server = nullptr;
NimBLEHIDDevice*      g_hid    = nullptr;
NimBLECharacteristic* g_input  = nullptr;
bool                  g_running   = false;
volatile bool         g_connected = false;

// Connection state comes from blecore, NOT from our own NimBLEServerCallbacks.
// The server has one callbacks slot and setCallbacks() replaces it, so owning
// it here meant whichever peripheral built second silently disabled this one -
// which is how adding the Claude buddy killed the keyboard. blecore owns it and
// fans out; re-advertising after a disconnect is handled there too.
void onConnChange(bool connected) { g_connected = connected; }

// ASCII -> HID usage code. Returns 0 for characters this keyboard cannot type,
// and sets `shift` for the shifted variants.
uint8_t usageFor(char c, bool& shift) {
  shift = false;
  if (c >= 'a' && c <= 'z') return 0x04 + (c - 'a');
  if (c >= 'A' && c <= 'Z') { shift = true; return 0x04 + (c - 'A'); }
  if (c >= '1' && c <= '9') return 0x1E + (c - '1');
  if (c == '0') return 0x27;

  switch (c) {
    case ' ':  return 0x2C;
    case '\n': return 0x28;   // Enter
    case '\t': return 0x2B;   // Tab
    case '-':  return 0x2D;
    case '=':  return 0x2E;
    case '[':  return 0x2F;
    case ']':  return 0x30;
    case '\\': return 0x31;
    case ';':  return 0x33;
    case '\'': return 0x34;
    case '`':  return 0x35;
    case ',':  return 0x36;
    case '.':  return 0x37;
    case '/':  return 0x38;
  }

  // Shifted punctuation shares the unshifted key's usage code.
  shift = true;
  switch (c) {
    case '!': return 0x1E;
    case '@': return 0x1F;
    case '#': return 0x20;
    case '$': return 0x21;
    case '%': return 0x22;
    case '^': return 0x23;
    case '&': return 0x24;
    case '*': return 0x25;
    case '(': return 0x26;
    case ')': return 0x27;
    case '_': return 0x2D;
    case '+': return 0x2E;
    case '{': return 0x2F;
    case '}': return 0x30;
    case '|': return 0x31;
    case ':': return 0x33;
    case '"': return 0x34;
    case '~': return 0x35;
    case '<': return 0x36;
    case '>': return 0x37;
    case '?': return 0x38;
  }

  shift = false;
  return 0;
}

bool sendReport(uint8_t modifiers, uint8_t usage) {
  if (!g_input || !g_connected) return false;
  uint8_t report[8] = { modifiers, 0, usage, 0, 0, 0, 0, 0 };
  g_input->setValue(report, sizeof(report));
  g_input->notify();
  return true;
}

// A keystroke is press followed by release. Skipping the release leaves the
// host repeating the key forever.
bool tapKey(uint8_t modifiers, uint8_t usage) {
  if (!sendReport(modifiers, usage)) return false;
  delay(KEY_DELAY_MS);
  sendReport(0, 0);
  delay(KEY_DELAY_MS);
  return true;
}

}  // namespace

// Runs inside blecore::acquire(), before the server starts. Must not start the
// server itself - blecore does that once, after every builder has run.
void buildGatt(void* serverPtr) {
  g_server = (NimBLEServer*)serverPtr;
  g_hid = new NimBLEHIDDevice(g_server);
  g_input = g_hid->getInputReport(REPORT_ID);

  g_hid->setManufacturer("M5Stack");
  g_hid->setPnp(0x02, 0x303A, 0x1001, 0x0110);   // USB SIG vendor, Espressif VID/PID
  g_hid->setHidInfo(0x00, 0x01);                 // country 0, remote-wake capable
  g_hid->setReportMap((uint8_t*)REPORT_MAP, sizeof(REPORT_MAP));
  g_hid->setBatteryLevel(100);
}

void registerGatt() {
  blecore::registerGatt(buildGatt);
  blecore::registerConn(onConnChange);
}

void begin() {
  if (g_running) return;
  blecore::acquire();   // builds the GATT database if this is the first user

  // A host may already be attached - see the same note in buddy.cpp. Without
  // this, opening the keyboard app while something else already holds a link
  // shows ADVERTISING forever and typeText() refuses to send.
  g_connected = blecore::connCount() > 0;

  // Advertising is built centrally so the HID and Claude-buddy payloads share
  // one 31-byte budget instead of overwriting each other. See ble_core.h.
  g_running = true;
  blecore::advertiseHid(true);
}

void end() {
  if (!g_running) return;
  g_running = false;
  blecore::advertiseHid(false);
  g_connected = false;
  blecore::release();

  // Only forget these if the stack actually went down, since that is the only
  // case where the next acquire() rebuilds them - acquire() returns early while
  // another BLE user holds the stack up, running no builders at all. Nulling
  // unconditionally left the keyboard unable to type after an off/on cycle.
  if (!blecore::up()) {
    g_input  = nullptr;
    g_hid    = nullptr;
    g_server = nullptr;
  }
}

bool isRunning()   { return g_running; }
bool isConnected() { return g_connected && g_input != nullptr; }

bool typeText(const char* text) {
  if (!isConnected() || !text) return false;
  delay(FIRST_KEY_SETTLE_MS);
  for (const char* p = text; *p; p++) {
    bool shift = false;
    const uint8_t usage = usageFor(*p, shift);
    if (!usage) continue;                        // silently skip untypable chars
    tapKey(shift ? MOD_SHIFT : 0, usage);
  }
  return true;
}

bool pressEnter() { return isConnected() && tapKey(0, 0x28); }
bool pressTab()   { return isConnected() && tapKey(0, 0x2B); }

}  // namespace hid
