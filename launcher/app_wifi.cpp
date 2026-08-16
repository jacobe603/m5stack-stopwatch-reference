// Wi-Fi + network time.
//
// Purpose: get the RTC set from an authoritative source so every other app can
// timestamp things without a network. Once the RTC is right it stays right
// through power cuts (verified: the RX8130CE keeps time across a full
// shutdown), so this app is something you run occasionally, not every session.
//
// Time model - the important design decision here:
//   The RTC stores UTC. Local time is derived at display time from a POSIX TZ
//   rule that includes daylight-saving transitions. That means DST is handled
//   correctly year-round with no re-sync and no timezone database on the
//   device. Anything that stores a timestamp should store UTC.
//
// Controls:
//   BtnA (left / thumb)   click -> connect and sync
//   BtnB (right)          click -> disconnect and power the radio down
//   Both buttons held           -> exit to launcher
//
// Wi-Fi is left OFF unless you ask for it. The radio is the single largest
// current draw available on this board and the battery is 450 mAh.

#include "apps.h"
#include "ui.h"

#include <WiFi.h>
#include <time.h>
#include <esp_sntp.h>

#if __has_include("config.h")
  #include "config.h"
#endif

// Compile cleanly without config.h so a fresh clone builds and runs.
#ifndef WIFI_SSID
  #define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
  #define WIFI_PASS ""
#endif
#ifndef NTP_SERVER_1
  #define NTP_SERVER_1 "time.nist.gov"
#endif
#ifndef NTP_SERVER_2
  #define NTP_SERVER_2 "pool.ntp.org"
#endif
#ifndef TZ_POSIX
  #define TZ_POSIX "UTC0"
#endif

namespace {

enum Stage : uint8_t {
  IDLE,
  CONNECTING,
  SYNCING,
  DONE,
  FAILED,
  NOT_CONFIGURED,
};

Stage    g_stage = IDLE;
uint32_t g_stageStart = 0;
char     g_detail[48] = "";
bool     g_dirty = true;
uint32_t g_lastDraw = 0;

constexpr uint32_t CONNECT_TIMEOUT_MS = 20000;
constexpr uint32_t SYNC_TIMEOUT_MS    = 20000;

bool configured() {
  return WIFI_SSID[0] != '\0';
}

void setStage(Stage s, const char* detail = "") {
  g_stage = s;
  g_stageStart = millis();
  snprintf(g_detail, sizeof(g_detail), "%s", detail);
  g_dirty = true;
}

void startConnect() {
  if (!configured()) {
    setStage(NOT_CONFIGURED, "copy config.h.example");
    ui::buzz(ui::BUZZ_LONG);
    return;
  }
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  setStage(CONNECTING, WIFI_SSID);
  ui::buzz(ui::BUZZ_TICK);
}

void radioOff() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  setStage(IDLE, "radio off");
  ui::buzz(ui::BUZZ_TICK);
}

// Push the freshly synced system clock into the RTC, as UTC.
void writeRtcFromSystem() {
  const time_t now = time(nullptr);
  struct tm utc;
  gmtime_r(&now, &utc);
  M5.Rtc.setDateTime(&utc);

  struct tm lt;
  localtime_r(&now, &lt);
  snprintf(g_detail, sizeof(g_detail), "%02d:%02d:%02d local",
           lt.tm_hour, lt.tm_min, lt.tm_sec);
}

void serviceConnecting() {
  if (WiFi.status() == WL_CONNECTED) {
    // Clear any COMPLETED left over from an earlier sync this boot, or the
    // second sync would "succeed" instantly on the first one's result - the
    // same false success this app just had to have fixed.
    esp_sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
    // configTzTime installs the TZ rule AND starts SNTP in one call.
    configTzTime(TZ_POSIX, NTP_SERVER_1, NTP_SERVER_2);
    setStage(SYNCING, NTP_SERVER_1);
    return;
  }
  if (millis() - g_stageStart > CONNECT_TIMEOUT_MS) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    setStage(FAILED, "no connection");
    ui::buzz(ui::BUZZ_LONG);
  }
}

void serviceSyncing() {
  // Ask SNTP whether it actually replied. DO NOT infer success from the clock
  // "looking recent" - that was the original check (now > 2020) and it was
  // silently wrong, because the system clock is seeded from the RTC at boot.
  // A device whose RTC had lost its mind and read 2092 passed that test on the
  // first iteration: the app wrote the bogus time straight back to the RTC,
  // reported TIME SET, and powered the radio down without ever waiting for a
  // packet. A sync that cannot fail is not a sync.
  if (esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
    writeRtcFromSystem();
    g_stage = DONE;
    g_dirty = true;
    // Radio off the moment it is no longer needed.
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    ui::buzz(ui::BUZZ_DOUBLE);
    ui::flash(ui::COL_SAVE);
    return;
  }
  if (millis() - g_stageStart > SYNC_TIMEOUT_MS) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    setStage(FAILED, "no NTP reply");
    ui::buzz(ui::BUZZ_LONG);
  }
}

void draw() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("WI-FI  /  TIME", 84, ui::COL_DIM, &fonts::Font2, 1);

  const char*  headline = "";
  uint16_t     colour   = ui::COL_TEXT;
  switch (g_stage) {
    case IDLE:           headline = "READY";       colour = ui::COL_DIM;    break;
    case CONNECTING:     headline = "CONNECTING";  colour = ui::COL_WARN;   break;
    case SYNCING:        headline = "SYNCING";     colour = ui::COL_WARN;   break;
    case DONE:           headline = "TIME SET";    colour = ui::COL_SAVE;   break;
    case FAILED:         headline = "FAILED";      colour = ui::COL_GOAL;   break;
    case NOT_CONFIGURED: headline = "NO CONFIG";   colour = ui::COL_GOAL;   break;
  }
  ui::text(headline, 150, colour, &fonts::Font4, 1);
  if (g_detail[0]) ui::text(g_detail, 188, ui::COL_DIM, &fonts::Font2, 1);

  // Current local time, big. This is the whole point of the app.
  const time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char clock[16];
  snprintf(clock, sizeof(clock), "%02d:%02d", lt.tm_hour, lt.tm_min);
  ui::bigNumber(clock, 258, (lt.tm_year + 1900) >= 2020 ? ui::COL_TEXT : 0x39C7, 2);

  char datebuf[32];
  snprintf(datebuf, sizeof(datebuf), "%04d-%02d-%02d",
           lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
  ui::text(datebuf, 312, ui::COL_DIM, &fonts::Font2, 1);

  if (g_stage == CONNECTING || g_stage == SYNCING) {
    ui::text("working...", 356, ui::COL_WARN, &fonts::Font2, 1);
  } else {
    ui::text("LEFT SYNC   RIGHT RADIO OFF", 356, 0x39C7, &fonts::Font2, 1);
  }

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

void onEnter() {
  g_stage = configured() ? IDLE : NOT_CONFIGURED;
  g_detail[0] = '\0';
  if (!configured()) snprintf(g_detail, sizeof(g_detail), "copy config.h.example");
  g_dirty = true;
  g_lastDraw = 0;
}

void onLoop() {
  switch (g_stage) {
    case CONNECTING: serviceConnecting(); break;
    case SYNCING:    serviceSyncing();    break;
    default: break;
  }

  const bool busy = (g_stage == CONNECTING || g_stage == SYNCING);
  if (!busy) {
    if (M5.BtnA.wasClicked()) startConnect();
    if (M5.BtnB.wasClicked()) radioOff();
  }

  if (g_dirty || millis() - g_lastDraw >= 1000) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Never leave the radio up after the app closes.
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

}  // namespace

const App APP_WIFI = {
  "WI-FI TIME",
  "sync RTC from NIST",
  ui::COL_WARN,
  onEnter,
  onLoop,
  onExit,
};
