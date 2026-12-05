#include "logfile.h"

#include <FFat.h>
#include <time.h>
#include <string.h>
#include <stdio.h>

namespace logfile {
namespace {

bool g_mounted = false;
char g_path[48] = "";

// One definition, written by startSession() and re-written by append() if the
// file has gone missing - see the note there.
const char* CSV_HEADER =
    "utc,local,session_clock,session_ms,goalie,event,"
    "saves,goals,poss_us_ms,poss_them_ms,tag_id,tag,boot,sent_ms,shot\r\n";

// Both stamps for one instant. Taking them from a single time(nullptr) matters:
// two calls could straddle a second boundary and put a row's UTC and local
// columns one second apart, which is exactly the kind of thing you would chase
// for an hour while syncing video.
void stamps(char* utc, size_t nu, char* local, size_t nl) {
  const time_t now = time(nullptr);
  struct tm t;
  gmtime_r(&now, &t);
  strftime(utc, nu, "%Y-%m-%dT%H:%M:%SZ", &t);
  localtime_r(&now, &t);
  strftime(local, nl, "%Y-%m-%d %H:%M:%S", &t);
}

}  // namespace

bool begin() {
  if (g_mounted) return true;
  // formatOnFail = true: the ffat partition ships unformatted, so the very
  // first run has to be allowed to make a filesystem.
  g_mounted = FFat.begin(true);
  return g_mounted;
}

bool mounted() { return g_mounted; }

const char* startSession() {
  if (!begin()) { g_path[0] = '\0'; return g_path; }

  const time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);

  snprintf(g_path, sizeof(g_path), "/shots-%04d%02d%02d-%02d%02d.csv",
           lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);

  // Two sessions started inside the same minute would otherwise append into
  // one file and look like a single game with a discontinuity in it.
  if (FFat.exists(g_path)) {
    for (int n = 2; n <= 9; n++) {
      char alt[sizeof(g_path)];
      snprintf(alt, sizeof(alt), "/shots-%04d%02d%02d-%02d%02d-%d.csv",
               lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
               lt.tm_hour, lt.tm_min, n);
      if (!FFat.exists(alt)) { strncpy(g_path, alt, sizeof(g_path)); break; }
    }
  }

  File f = FFat.open(g_path, FILE_WRITE);
  if (!f) { g_path[0] = '\0'; return g_path; }
  f.print(CSV_HEADER);
  f.close();
  return g_path;
}

bool append(const char* path, const Event& e) {
  if (!path || !path[0] || !begin()) return false;

  // The file can disappear under us: the log server can delete a session
  // while the shot counter still holds its path, and FILE_APPEND on a missing
  // file silently CREATES it. Without this the game would carry on writing
  // into a CSV with no header row - readable by column position, broken for
  // anything that parses by column name, and with no sign anything was lost.
  const bool recreated = !FFat.exists(path);

  File f = FFat.open(path, FILE_APPEND);
  if (!f) return false;
  if (recreated) f.print(CSV_HEADER);

  char utc[32], local[32];
  stamps(utc, sizeof(utc), local, sizeof(local));

  // Empty rather than zero when the event has no counts - see Event::sv.
  char sv[8], ga[8];
  if (e.sv < 0) sv[0] = '\0'; else snprintf(sv, sizeof(sv), "%ld", (long)e.sv);
  if (e.ga < 0) ga[0] = '\0'; else snprintf(ga, sizeof(ga), "%ld", (long)e.ga);

  char tagId[12];
  if (e.tagId == 0) tagId[0] = '\0'; else snprintf(tagId, sizeof(tagId), "%lu", (unsigned long)e.tagId);

  char sent[12];
  if (e.sentMs == 0) sent[0] = '\0'; else snprintf(sent, sizeof(sent), "%lu", (unsigned long)e.sentMs);

  const uint32_t sec = e.sessionMs / 1000;
  f.printf("%s,%s,%02u:%02u,%u,%s,%s,%s,%s,%u,%u,%s,%s,%lu,%s,%s\r\n",
           utc, local,
           (unsigned)(sec / 60), (unsigned)(sec % 60), (unsigned)e.sessionMs,
           e.goalie, e.type,
           sv, ga,
           (unsigned)e.possUsMs, (unsigned)e.possThemMs,
           tagId, e.tag ? e.tag : "",
           (unsigned long)e.boot, sent, e.shot ? e.shot : "");
  f.close();
  return true;
}

bool headerCurrent(const char* path) {
  if (!path || !path[0] || !begin()) return true;
  if (!FFat.exists(path)) return true;
  File f = FFat.open(path, FILE_READ);
  if (!f) return true;
  char line[128];
  const size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
  f.close();
  line[n] = '\0';
  // Compare without the line ending; CSV_HEADER carries "\r\n".
  const size_t hl = strlen(CSV_HEADER) - 2;
  return n >= hl && strncmp(line, CSV_HEADER, hl) == 0;
}

int fileCount() {
  if (!begin()) return 0;
  File dir = FFat.open("/");
  if (!dir) return 0;
  int n = 0;
  File f = dir.openNextFile();
  while (f) {
    if (!f.isDirectory()) n++;
    f.close();
    f = dir.openNextFile();
  }
  dir.close();
  return n;
}

size_t bytesUsed()  { return begin() ? FFat.usedBytes()  : 0; }
size_t bytesTotal() { return begin() ? FFat.totalBytes() : 0; }

// --- USB serial export (tools/pulllogs.py) ---------------------------------
// The Wi-Fi export only works on the network in config.h, which is exactly
// what a rink does not have. Over USB there is nothing to configure. Framing
// is a size-prefixed header so the host reads exactly the file's bytes and
// knows if it was cut short.

void serialList() {
  if (!begin()) {
    Serial.print("LOGLIST 0\nLOGEND\n");
    return;
  }
  File dir = FFat.open("/");
  Serial.printf("LOGLIST %d\n", dir ? fileCount() : 0);
  if (dir) {
    File f = dir.openNextFile();
    while (f) {
      if (!f.isDirectory()) {
        const char* name = f.name();
        Serial.printf("%s%s %u\n", name[0] == '/' ? "" : "/", name, (unsigned)f.size());
      }
      f.close();
      f = dir.openNextFile();
    }
    dir.close();
  }
  Serial.print("LOGEND\n");
}

void serialCat(const char* path) {
  File f = (begin() && path && path[0] == '/') ? FFat.open(path, FILE_READ) : File();
  if (!f || f.isDirectory()) {
    Serial.printf("LOGFILE ERR %s\nLOGEND\n", path ? path : "");
    return;
  }
  Serial.printf("LOGFILE %s %u\n", path, (unsigned)f.size());
  uint8_t buf[512];
  size_t n;
  while ((n = f.read(buf, sizeof(buf))) > 0) Serial.write(buf, n);
  f.close();
  Serial.print("\nLOGEND\n");
}

}  // namespace logfile
