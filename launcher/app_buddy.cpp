// Claude Hardware Buddy screen.
//
// Three idle pages, cycled with BtnB, plus the prompt state:
//
//   STATUS  live session counts and the desktop's one-line summary.
//   STATS   token counters, large. Labelled ACTIVITY, not usage: the protocol
//           carries no quota, limit, remaining or reset - only output-token
//           counts - so presenting it as "usage limits" would be a lie in the
//           one direction that matters.
//   FEED    the snapshot's `entries` - recent transcript lines, newest first.
//           The only page that says what Claude is DOING rather than how much
//           of it there has been.
//   PROMPT  a permission decision is blocking a session. Big, unmissable, and
//           answerable with the two buttons.
//
// The launcher force-switches to this screen when a prompt arrives, from
// whatever app is open - a prompt you never see is a session sitting blocked.
//
// Controls (idle):
//   BtnA click -> start / stop the BLE service
//   BtnB click -> next page (status <-> activity), matching BtnB in the launcher
//   BtnB hold  -> stop the service
//
// Controls (prompt):
//   BtnA click -> ALLOW ONCE     BtnB click -> DENY
//
// Deliberately NOT a cycle-then-confirm selector like the upstream project.
// With only two outcomes in the protocol ("once" and "deny"), one button each
// is faster and cannot be mis-selected under a stale mental model.

#include "apps.h"
#include "ui.h"
#include "buddy.h"

namespace {

enum Page : uint8_t { PAGE_STATUS = 0, PAGE_STATS, PAGE_LIMITS, PAGE_FEED, PAGE_COUNT };

// Same thresholds the Claude Code status line uses, so the device and the
// terminal never disagree about whether you are in trouble.
uint16_t pctColour(int pct) {
  if (pct >= 80) return ui::COL_GOAL;   // red
  if (pct >= 50) return ui::COL_WARN;   // amber
  return ui::COL_SAVE;                  // green
}

// "5d 14h", "2h 38m", "12m", "now", or "--" when unknown.
void fmtRemain(long s, char* out, size_t n) {
  if (s <  0) { snprintf(out, n, "--");  return; }
  if (s == 0) { snprintf(out, n, "now"); return; }
  const long d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;
  if (d > 0)      snprintf(out, n, "%ldd %ldh", d, h);
  else if (h > 0) snprintf(out, n, "%ldh %ldm", h, m);
  else            snprintf(out, n, "%ldm", m);
}

// A ring gauge: full track, then `pct` of it filled clockwise from 12.
void gauge(int r0, int r1, int pct, uint16_t colour) {
  M5.Display.fillArc(ui::CX, ui::CY, r0, r1, 0, 360, 0x2124);
  if (pct > 0) {
    const int sweep = (pct >= 100) ? 360 : (pct * 360) / 100;
    M5.Display.fillArc(ui::CX, ui::CY, r0, r1, -90, -90 + sweep, colour);
  }
}

Page     g_page = PAGE_STATUS;
bool     g_dirty = true;
uint32_t g_lastDraw = 0;
bool     g_wasPrompt = false;

// Splits a count into a numeric string and a unit, because Font7 - the big
// seven-segment face - has digits, '.', ':' and '-' and no letters at all.
// So "184.5" goes in Font7 and "K" goes in the label underneath.
void formatCount(long v, char* num, size_t numLen, const char** unit) {
  if (v < 0) v = 0;
  if (v >= 1000000L) {
    snprintf(num, numLen, "%ld.%02ld", v / 1000000L, (v % 1000000L) / 10000L);
    *unit = "M";
  } else if (v >= 1000L) {
    snprintf(num, numLen, "%ld.%01ld", v / 1000L, (v % 1000L) / 100L);
    *unit = "K";
  } else {
    snprintf(num, numLen, "%ld", v);
    *unit = "";
  }
}

void drawPrompt() {
  M5.Display.startWrite();
  ui::clear();

  // Amber rim: this screen means something is blocked and waiting on you.
  M5.Display.fillArc(ui::CX, ui::CY, ui::FLASH_R0, ui::FLASH_R1, 0, 360,
                     ui::COL_WARN);

  ui::text("PERMISSION", 96, ui::COL_WARN, &fonts::Font2, 1);
  ui::text(buddy::promptTool(), 140, ui::COL_TEXT, &fonts::Font4, 1);

  // The hint is the actual command. Wrap it across up to three short lines
  // rather than truncating - "rm -rf /tmp" and "rm -rf /" differ at the end.
  const char* hint = buddy::promptHint();
  char line[3][26] = {{0}, {0}, {0}};
  const size_t per = 25;
  for (int i = 0; i < 3; i++) {
    const size_t off = i * per;
    if (off >= strlen(hint)) break;
    strncpy(line[i], hint + off, per);
    line[i][per] = '\0';
  }
  int y = 190;
  for (int i = 0; i < 3 && line[i][0]; i++, y += 22) {
    ui::text(line[i], y, ui::COL_DIM, &fonts::Font2, 1);
  }

  ui::text("LEFT   ALLOW ONCE", 296, ui::COL_SAVE, &fonts::Font4, 1);
  ui::text("RIGHT   DENY", 336, ui::COL_GOAL, &fonts::Font4, 1);

  // The desktop prompt often offers more than two options ("always allow",
  // "reject and tell Claude why"). The BLE API carries only "once" and "deny",
  // so say so here rather than let it look like the device lost the others.
  ui::text("more options on desktop", 376, 0x39C7, &fonts::Font2, 1);

  M5.Display.endWrite();
}

void drawIdle() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("CLAUDE BUDDY", 74, ui::COL_DIM, &fonts::Font2, 1);

  const bool conn  = buddy::isConnected();
  const bool stale = buddy::isStale();
  const char* state = !buddy::isRunning() ? "OFF"
                    : !conn               ? "ADVERTISING"
                    : stale               ? "NO DATA"
                                          : "CONNECTED";
  uint16_t col = !buddy::isRunning() ? ui::COL_DIM
               : (conn && !stale)    ? ui::COL_SAVE
                                     : ui::COL_WARN;
  ui::text(state, 116, col, &fonts::Font4, 1);

  const buddy::Snapshot& s = buddy::snapshot();

  if (conn && !stale) {
    // Sessions: the number worth seeing from across the desk.
    // Font7 at size 2 is 96 px tall, so centred at 196 the digits occupy
    // y 148..244 - everything below has to clear 244, not start at it.
    char big[16];
    snprintf(big, sizeof(big), "%d", s.total);
    ui::bigNumber(big, 196, ui::COL_TEXT, 2);
    ui::text("SESSIONS", 260, ui::COL_DIM, &fonts::Font2, 1);

    char counts[40];
    snprintf(counts, sizeof(counts), "%d running   %d waiting",
             s.running, s.waiting);
    ui::text(counts, 288, s.waiting > 0 ? ui::COL_WARN : ui::COL_DIM,
             &fonts::Font2, 1);

    if (s.msg[0]) ui::text(s.msg, 318, ui::COL_ACCENT, &fonts::Font2, 1);

    if (s.tokensToday > 0) {
      char tok[40];
      if (s.tokensToday >= 1000) {
        snprintf(tok, sizeof(tok), "%ldk tokens today", s.tokensToday / 1000);
      } else {
        snprintf(tok, sizeof(tok), "%ld tokens today", s.tokensToday);
      }
      ui::text(tok, 348, ui::COL_DIM, &fonts::Font2, 1);
    }
  } else {
    ui::text("Claude desktop:", 214, 0x39C7, &fonts::Font2, 1);
    ui::text("Developer menu >", 238, 0x39C7, &fonts::Font2, 1);
    ui::text("Open Hardware Buddy", 260, 0x39C7, &fonts::Font2, 1);
    ui::text("(needs Developer Mode)", 288, 0x39C7, &fonts::Font2, 1);
  }

  ui::text(buddy::isRunning() ? "LEFT STOP   RIGHT NEXT" : "LEFT START  RIGHT NEXT", 378,
           0x39C7, &fonts::Font2, 1);

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

// Activity, NOT a quota. The protocol carries no usage limits - no remaining,
// no reset time, no percentage - so this screen is deliberately labelled as
// what it is. `tokens` is OUTPUT tokens only, excludes input and cache, and
// resets whenever the desktop app restarts. Presenting it as "usage" would
// mislead in the direction that matters.
void drawStats() {
  M5.Display.startWrite();
  ui::clear();

  const buddy::Snapshot& s = buddy::snapshot();
  const bool live = buddy::isConnected() && !buddy::isStale();

  ui::text("ACTIVITY", 74, ui::COL_DIM, &fonts::Font2, 1);

  char num[16];
  const char* unit = "";
  formatCount(s.tokensToday, num, sizeof(num), &unit);

  if (live || s.tokensToday > 0) {
    ui::bigNumber(num, 176, ui::COL_ACCENT, 2);
  } else {
    ui::bigNumber("---", 176, 0x39C7, 2);
  }

  // Digits at 176, size 2 = y 128..224; clear them by 8 px like the others.
  char label[40];
  snprintf(label, sizeof(label), "%s OUTPUT TOKENS TODAY", unit);
  ui::text(label, 240, ui::COL_TEXT, &fonts::Font2, 1);

  M5.Display.drawFastHLine(ui::CX - 110, 262, 220, 0x2104);

  // Session total, secondary.
  formatCount(s.tokens, num, sizeof(num), &unit);
  char line[40];
  snprintf(line, sizeof(line), "%s%s this session", num, unit);
  ui::text(line, 292, ui::COL_DIM, &fonts::Font4, 1);
  ui::text("since desktop app started", 322, 0x39C7, &fonts::Font2, 1);

  // The honest caveat, on screen rather than only in the docs.
  ui::text("output only - not a quota", 358, 0x39C7, &fonts::Font2, 1);
  ui::text("RIGHT  NEXT", 392, 0x39C7, &fonts::Font2, 1);

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

// Subscription rate limits — the only page that shows a real quota rather
// than an activity count. Two concentric rings, which is what a circular
// display is actually good for: outer is the 7-day window, inner the 5-hour.
//
// The gauge bands sit inside the battery arc (BATT_R0 = R-24) and the flash
// ring (FLASH_R0 = R-14) rather than overlapping them — the same disjoint-
// bands rule that ui.h documents, learned when a flash erased the battery.
void drawLimits() {
  M5.Display.startWrite();
  ui::clear();

  const buddy::Snapshot& s = buddy::snapshot();

  ui::text("USAGE LIMITS", 96, ui::COL_DIM, &fonts::Font2, 1);

  if (s.h5Pct < 0 && s.d7Pct < 0) {
    // Say why rather than showing 0% — a zeroed gauge reads as "plenty left",
    // which is the one wrong impression to give about a quota.
    ui::text("no data", 186, ui::COL_WARN, &fonts::Font4, 1);
    ui::text("needs the CLI bridge and", 238, 0x39C7, &fonts::Font2, 1);
    ui::text("a subscription session", 260, 0x39C7, &fonts::Font2, 1);
    ui::text("no API exposes these", 292, 0x39C7, &fonts::Font2, 1);
    ui::text("RIGHT  NEXT", 392, 0x39C7, &fonts::Font2, 1);
    ui::batteryArc();
    ui::flashRedraw();
    M5.Display.endWrite();
    return;
  }

  // Keep counting down between heartbeats, from local elapsed time rather
  // than the RTC — the host already resolved these to seconds-remaining.
  const long since = (long)((millis() - s.limitsAt) / 1000);
  const long h5 = (s.h5In >= 0) ? ((s.h5In > since) ? s.h5In - since : 0) : -1;
  const long d7 = (s.d7In >= 0) ? ((s.d7In > since) ? s.d7In - since : 0) : -1;

  // The status line only writes while a Claude Code session is rendering, so
  // an idle machine freezes these numbers. Grey them and say so rather than
  // letting a stale percentage look live.
  const bool stale = (s.limitsAge + since) > 900;

  const uint16_t c5 = stale ? ui::COL_DIM : pctColour(s.h5Pct);
  const uint16_t c7 = stale ? ui::COL_DIM : pctColour(s.d7Pct);

  gauge(190, 204, s.d7Pct, c7);   // outer ring: 7-day
  gauge(170, 184, s.h5Pct, c5);   // inner ring: 5-hour

  char buf[32], rem[16];

  // Font7 is 48 px, so size 2 spans 96 px: centred at 168 the digits occupy
  // y 120..216. Everything below clears that, with the label at 232 leaving
  // 8 px of air under the glyphs.
  snprintf(buf, sizeof(buf), "%d", s.h5Pct);
  ui::bigNumber(buf, 168, c5, 2);
  ui::text("% OF 5-HOUR USED", 232, ui::COL_TEXT, &fonts::Font2, 1);

  fmtRemain(h5, rem, sizeof(rem));
  snprintf(buf, sizeof(buf), "resets in %s", rem);
  ui::text(buf, 258, ui::COL_DIM, &fonts::Font2, 1);

  M5.Display.drawFastHLine(ui::CX - 90, 280, 180, 0x2104);

  snprintf(buf, sizeof(buf), "7-DAY  %d%%", s.d7Pct);
  ui::text(buf, 306, c7, &fonts::Font4, 1);

  fmtRemain(d7, rem, sizeof(rem));
  snprintf(buf, sizeof(buf), "resets in %s", rem);
  ui::text(buf, 336, ui::COL_DIM, &fonts::Font2, 1);

  if (stale) {
    ui::text("STALE - no live session", 364, ui::COL_WARN, &fonts::Font2, 1);
  }

  ui::text("RIGHT  NEXT", 392, 0x39C7, &fonts::Font2, 1);

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

// The transcript feed - `entries` in the snapshot. This is the one page that
// says what Claude is actually DOING rather than how much of it there has been,
// so it gets the whole screen and no decoration.
//
// Left-aligned, not centred like the rest of the app: the lines start with a
// timestamp, and left alignment puts those in a column you can scan. Ragged
// centred text would make six log lines harder to read, not prettier.
void drawFeed() {
  M5.Display.startWrite();
  ui::clear();

  const buddy::Snapshot& s = buddy::snapshot();
  const bool live = buddy::isConnected() && !buddy::isStale();

  ui::text("ACTIVITY FEED", 74, ui::COL_DIM, &fonts::Font2, 1);

  if (s.feedN == 0) {
    ui::text(live ? "nothing yet" : "not connected", 190,
             live ? ui::COL_DIM : ui::COL_WARN, &fonts::Font4, 1);
    ui::text("recent transcript lines", 244, 0x39C7, &fonts::Font2, 1);
    ui::text("appear here while a", 266, 0x39C7, &fonts::Font2, 1);
    ui::text("session is running", 288, 0x39C7, &fonts::Font2, 1);
  } else {
    // Newest first, per the protocol - so the list reads downward into the
    // past, and age is shown by fading rather than by a column of times you
    // would have to actually read to order them.
    static const uint16_t AGE_COL[buddy::FEED_MAX] = {
      ui::COL_ACCENT, ui::COL_TEXT, ui::COL_DIM, 0x5AEB, 0x39C7, 0x2965,
    };
    M5.Display.setFont(&fonts::Font2);
    M5.Display.setTextSize(1);
    M5.Display.setTextDatum(middle_left);

    int y = 152;
    for (int i = 0; i < s.feedN && i < buddy::FEED_MAX; i++, y += 26) {
      M5.Display.setTextColor(live ? AGE_COL[i] : ui::COL_DIM, ui::COL_BG);
      M5.Display.drawString(s.feed[i], 78, y);
    }

    if (!live) ui::text("stale - link is down", 322, ui::COL_WARN, &fonts::Font2, 1);
  }

  ui::text("RIGHT  NEXT", 392, 0x39C7, &fonts::Font2, 1);

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

void onEnter() {
  if (!buddy::isRunning()) buddy::begin();
  g_page = PAGE_STATUS;
  g_dirty = true;
  g_lastDraw = 0;
  g_wasPrompt = buddy::hasPrompt();
}

void onLoop() {
  const bool prompt = buddy::hasPrompt();
  if (prompt != g_wasPrompt) {
    g_wasPrompt = prompt;
    g_dirty = true;
  }

  if (prompt) {
    if (M5.BtnA.wasClicked()) {
      buddy::allowOnce();
      ui::buzz(ui::BUZZ_TICK);
      ui::flash(ui::COL_SAVE);
      g_dirty = true;
    }
    if (M5.BtnB.wasClicked()) {
      buddy::deny();
      ui::buzz(ui::BUZZ_DOUBLE);
      ui::flash(ui::COL_GOAL);
      g_dirty = true;
    }
  } else {
    if (M5.BtnA.wasClicked()) {
      if (buddy::isRunning()) buddy::end(); else buddy::begin();
      ui::buzz(ui::BUZZ_TICK);
      g_dirty = true;
    }
    // BtnB cycles pages, matching what BtnB means in the launcher.
    if (M5.BtnB.wasClicked()) {
      g_page = (Page)((g_page + 1) % PAGE_COUNT);
      ui::buzz(ui::BUZZ_TICK);
      g_dirty = true;
    }
    if (!navChordActive() && M5.BtnB.wasHold()) {
      buddy::end();
      ui::buzz(ui::BUZZ_LONG);
      g_dirty = true;
    }
  }

  // 2 Hz idle: the desktop only sends a keepalive every 10 s, so there is
  // nothing to gain from redrawing faster.
  if (g_dirty || millis() - g_lastDraw >= 500) {
    if (prompt)                     drawPrompt();
    else if (g_page == PAGE_STATS)  drawStats();
    else if (g_page == PAGE_LIMITS) drawLimits();
    else if (g_page == PAGE_FEED)   drawFeed();
    else                            drawIdle();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Deliberately keeps running. The whole point is to be reachable while you
  // are using another app - the launcher switches back here on a new prompt.
}

}  // namespace

const App APP_BUDDY = {
  "CLAUDE BUDDY",
  "sessions / approvals",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
