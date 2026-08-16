// Session log download over Wi-Fi.
//
// Joins the network in config.h, runs a small web server, and puts its IP on
// the screen. Browse to it from a laptop and every session CSV is one click
// away. This is the "sync the counts to the video" path: the GoPro HiLights
// give you jump points, and these files say what each one was.
//
// Read-only on purpose. There is no delete button, because the one irreversible
// thing this app could offer is destroying a game you have not exported yet.
//
// Controls:
//   BtnA (left / thumb)   click -> connect and serve
//   BtnB (right)          click -> stop serving, radio off
//   Both buttons held           -> exit to launcher
//
// The radio is the largest current draw on a 450 mAh battery, so it comes up
// only when asked and goes down on exit - same policy as the Wi-Fi time app.

#include "apps.h"
#include "ui.h"
#include "logfile.h"

#include <WiFi.h>
#include <WebServer.h>
#include <FFat.h>

#if __has_include("config.h")
  #include "config.h"
#endif
#ifndef WIFI_SSID
  #define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
  #define WIFI_PASS ""
#endif

namespace {

enum Stage : uint8_t {
  IDLE,
  CONNECTING,
  SERVING,
  FAILED,
  NOT_CONFIGURED,
  NO_STORAGE,
};

Stage      g_stage = IDLE;
uint32_t   g_stageStart = 0;
char       g_detail[48] = "";
bool       g_dirty = true;
uint32_t   g_lastDraw = 0;
bool       g_serverUp = false;
WebServer  g_server(80);

constexpr uint32_t CONNECT_TIMEOUT_MS = 20000;

bool configured() { return WIFI_SSID[0] != '\0'; }

void setStage(Stage s, const char* detail = "") {
  g_stage = s;
  g_stageStart = millis();
  snprintf(g_detail, sizeof(g_detail), "%s", detail);
  g_dirty = true;
}

// --- Web server ------------------------------------------------------------

void handleIndex() {
  String html = F(
      "<!doctype html><meta charset=utf-8>"
      "<meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>StopWatch session logs</title><style>"
      "body{font-family:system-ui,-apple-system,sans-serif;margin:2rem auto;max-width:44rem;"
      "background:#111;color:#eee;line-height:1.5}"
      "h1{font-size:1.4rem;margin:0 0 .25rem}p{color:#999;margin:.25rem 0 1.5rem}"
      "table{border-collapse:collapse;width:100%}"
      "td,th{text-align:left;padding:.45rem .75rem .45rem 0;border-bottom:1px solid #282828}"
      "th{color:#888;font-weight:600;font-size:.85rem}"
      "a{color:#5cc8ff}code{color:#aaa}</style>"
      "<h1>Session logs</h1>"
      "<p>One CSV per session. Columns: <code>utc, local, session_clock, session_ms, "
      "goalie, event, saves, goals, poss_us_ms, poss_them_ms</code></p>"
      "<table><tr><th>File<th>Size</tr>");

  File dir = FFat.open("/");
  int n = 0;
  if (dir) {
    File f = dir.openNextFile();
    while (f) {
      if (!f.isDirectory()) {
        const String nm = String(f.name());
        html += "<tr><td><a href=\"/";
        html += nm;
        html += "\">";
        html += nm;
        html += "</a><td>";
        html += String((unsigned)f.size());
        html += " B</tr>";
        n++;
      }
      f.close();
      f = dir.openNextFile();
    }
    dir.close();
  }
  html += "</table>";
  if (n == 0) html += F("<p>No sessions recorded yet.</p>");
  g_server.send(200, "text/html", html);
}

void handleFile() {
  String path = g_server.uri();

  // The device is on a home LAN with nothing secret on it, but a request for
  // "/../.." should still get a flat no rather than whatever it resolves to.
  if (path.indexOf("..") >= 0) {
    g_server.send(400, "text/plain", "bad path");
    return;
  }
  if (!FFat.exists(path)) {
    g_server.send(404, "text/plain", "not found");
    return;
  }

  File f = FFat.open(path, FILE_READ);
  if (!f) {
    g_server.send(500, "text/plain", "open failed");
    return;
  }
  // Content-Disposition so the browser saves it under its real name instead of
  // rendering a wall of CSV in a tab.
  g_server.sendHeader("Content-Disposition",
                      "attachment; filename=\"" + path.substring(1) + "\"");
  g_server.streamFile(f, "text/csv");
  f.close();
}

void serverUp() {
  g_server.on("/", handleIndex);
  g_server.onNotFound(handleFile);
  g_server.begin();
  g_serverUp = true;
}

void serverDown() {
  if (!g_serverUp) return;
  g_server.stop();
  g_serverUp = false;
}

// --- Wi-Fi -----------------------------------------------------------------

void startConnect() {
  if (!logfile::begin()) {
    setStage(NO_STORAGE, "FFat would not mount");
    ui::buzz(ui::BUZZ_LONG);
    return;
  }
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

void stopAll() {
  serverDown();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  setStage(IDLE, "radio off");
  ui::buzz(ui::BUZZ_TICK);
}

void serviceConnecting() {
  if (WiFi.status() == WL_CONNECTED) {
    serverUp();
    setStage(SERVING, WiFi.localIP().toString().c_str());
    ui::buzz(ui::BUZZ_DOUBLE);
    ui::flash(ui::COL_SAVE);
    return;
  }
  if (millis() - g_stageStart > CONNECT_TIMEOUT_MS) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    setStage(FAILED, "no connection");
    ui::buzz(ui::BUZZ_LONG);
  }
}

// --- Drawing ---------------------------------------------------------------

void draw() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("SESSION LOGS", 84, ui::COL_DIM, &fonts::Font2, 1);

  const char* headline = "";
  uint16_t    colour   = ui::COL_TEXT;
  switch (g_stage) {
    case IDLE:           headline = "READY";      colour = ui::COL_DIM;  break;
    case CONNECTING:     headline = "CONNECTING"; colour = ui::COL_WARN; break;
    case SERVING:        headline = "SERVING";    colour = ui::COL_SAVE; break;
    case FAILED:         headline = "FAILED";     colour = ui::COL_GOAL; break;
    case NOT_CONFIGURED: headline = "NO CONFIG";  colour = ui::COL_GOAL; break;
    case NO_STORAGE:     headline = "NO STORAGE"; colour = ui::COL_GOAL; break;
  }
  ui::text(headline, 140, colour, &fonts::Font4, 1);

  if (g_stage == SERVING) {
    // The address is the only thing you actually need off this screen, so it
    // gets the room. Font4 keeps a full dotted quad inside the circle.
    ui::text("http://", 190, ui::COL_DIM, &fonts::Font2, 1);
    ui::text(g_detail, 222, ui::COL_ACCENT, &fonts::Font4, 1);
  } else if (g_detail[0]) {
    ui::text(g_detail, 190, ui::COL_DIM, &fonts::Font2, 1);
  }

  // Counted once - this walks the directory, and draw() runs every second.
  const int nf = logfile::fileCount();
  char files[32];
  snprintf(files, sizeof(files), "%d session%s stored", nf, nf == 1 ? "" : "s");
  ui::text(files, 286, ui::COL_TEXT, &fonts::Font2, 1);

  const size_t used = logfile::bytesUsed(), total = logfile::bytesTotal();
  if (total) {
    char store[40];
    snprintf(store, sizeof(store), "%u KB of %u MB used",
             (unsigned)(used / 1024), (unsigned)(total / (1024 * 1024)));
    ui::text(store, 312, 0x39C7, &fonts::Font2, 1);
  }

  if (g_stage == CONNECTING) {
    ui::text("working...", 356, ui::COL_WARN, &fonts::Font2, 1);
  } else if (g_stage == SERVING) {
    ui::text("RIGHT  STOP SERVING", 356, 0x39C7, &fonts::Font2, 1);
  } else {
    ui::text("LEFT SERVE   RIGHT RADIO OFF", 356, 0x39C7, &fonts::Font2, 1);
  }

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

// --- App lifecycle ---------------------------------------------------------

void onEnter() {
  g_stage = IDLE;
  g_detail[0] = '\0';
  if (!logfile::begin())    setStage(NO_STORAGE, "FFat would not mount");
  else if (!configured())   setStage(NOT_CONFIGURED, "copy config.h.example");
  g_dirty = true;
  g_lastDraw = 0;
}

void onLoop() {
  if (g_stage == CONNECTING) serviceConnecting();
  if (g_serverUp) g_server.handleClient();

  if (g_stage != CONNECTING) {
    if (M5.BtnA.wasClicked() && g_stage != SERVING) startConnect();
    if (M5.BtnB.wasClicked()) stopAll();
  }

  // Once a second is enough - nothing here changes faster, and a full redraw
  // pushes the whole 438 KB framebuffer.
  if (g_dirty || millis() - g_lastDraw >= 1000) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Never leave the radio or the server up behind a closed app.
  serverDown();
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

}  // namespace

const App APP_LOGS = {
  "SESSION LOGS",
  "download CSV over Wi-Fi",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
