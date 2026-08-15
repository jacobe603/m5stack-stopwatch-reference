// M5Stack StopWatch (C152) hardware validation sketch.
//
// Nothing in this repo has been checked on the device. This sketch settles the
// nine open questions listed in CLAUDE.md: board autodetect, real display
// geometry, whether touch coordinates cover the whole panel, PSRAM left after
// the framebuffer, which physical button is BtnA, whether the vibration motor
// works, RTC sanity, battery readings, and IMU axis orientation.
//
// Build/flash with arduino-cli:
//   arduino-cli compile --fqbn m5stack:esp32:m5stack_stopwatch validate
//   arduino-cli upload  --fqbn m5stack:esp32:m5stack_stopwatch -p COM6 validate
//   arduino-cli monitor -p COM6 -c baudrate=115200
//
// If the screen stays dark: PSRAM is not set to OPI. See build-setup.md.
//
// On the device:
//   BtnB  cycles pages   (INFO -> TOUCH -> IMU -> INFO)
//   BtnA  fires a haptic pulse, and on the TOUCH page clears the drawing

#include <M5Unified.h>

// Round panel geometry. Confirm CX/CY/R against the printed dimensions.
static constexpr int CX = 233;
static constexpr int CY = 233;
static constexpr int R  = 233;

// Largest square that fits inside the circle: side = 2R/sqrt(2) ~= 329.
static constexpr int SAFE_X0 = 68;
static constexpr int SAFE_Y0 = 68;

static constexpr int MAX_LINES = 24;
static char lines[MAX_LINES][64];
static int lineCount = 0;

static int page = 0;  // 0 = info, 1 = touch, 2 = imu

// Non-blocking haptic pulse.
static uint32_t buzzUntil = 0;

static void buzz(uint8_t level, uint16_t ms) {
  M5.Power.setVibration(level);
  buzzUntil = millis() + ms;
}

static void buzzService() {
  if (buzzUntil && millis() >= buzzUntil) {
    M5.Power.setVibration(0);
    buzzUntil = 0;
  }
}

static void emit(const char *fmt, ...) {
  if (lineCount >= MAX_LINES) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(lines[lineCount], sizeof(lines[0]), fmt, ap);
  va_end(ap);
  Serial.println(lines[lineCount]);
  lineCount++;
}

// ---------------------------------------------------------------- collection

static void collectFacts() {
  emit("Board id:  %d  (30 == StopWatch)", (int)M5.getBoard());
  emit("Chip:      %s rev %d", ESP.getChipModel(), ESP.getChipRevision());
  emit("CPU:       %u MHz, %d core", ESP.getCpuFreqMHz(), ESP.getChipCores());
  emit("Flash:     %u bytes", ESP.getFlashChipSize());
  emit("PSRAM:     %u bytes", ESP.getPsramSize());
  emit("PSRAM free:%u bytes", ESP.getFreePsram());
  emit("Heap free: %u bytes", ESP.getFreeHeap());

  // Q2: real geometry. 466 vs 468 vs 480 changes every layout constant.
  emit("Default:   %d x %d", M5.Display.width(), M5.Display.height());
  for (int r = 0; r < 4; r++) {
    M5.Display.setRotation(r);
    emit("Rotation %d: %d x %d", r, M5.Display.width(), M5.Display.height());
  }
  M5.Display.setRotation(0);
  emit("ColorDepth:%d  (rgb565 == 16)", (int)M5.Display.getColorDepth());

  // Q8: battery. Charging status is M5PM1 GPIO2, low == charging.
  emit("Batt:      %d%%  %d mV  chg=%d",
       M5.Power.getBatteryLevel(),
       M5.Power.getBatteryVoltage(),
       (int)M5.Power.isCharging());
  emit("ExtOutput: %d  (PORT.A 5V)", (int)M5.Power.getExtOutput());

  // Q7: RTC is an RX8130CE here, not the usual BM8563.
  auto dt = M5.Rtc.getDateTime();
  emit("RTC:       %04d-%02d-%02d %02d:%02d:%02d",
       dt.date.year, dt.date.month, dt.date.date,
       dt.time.hours, dt.time.minutes, dt.time.seconds);
  emit("RTC enable:%d  (sanity-check the year)", (int)M5.Rtc.isEnabled());

  // Q9: IMU. No axis-remap entry exists for this board in IMU_Class.cpp.
  emit("IMU:       enabled=%d type=%d",
       (int)M5.Imu.isEnabled(), (int)M5.Imu.getType());

  emit("Touch pts: %d", (int)M5.Touch.getCount());
}

// Scan the internal bus and report against the expected device list.
static void scanInternalI2C() {
  struct Expect { uint8_t addr; const char *name; };
  static const Expect expected[] = {
    { 0x15, "CST820B touch" },
    { 0x18, "ES8311 codec" },
    { 0x32, "RX8130CE RTC" },
    { 0x4F, "M5IOE1 expander" },
    { 0x68, "BMI270 IMU" },
    { 0x6E, "M5PM1 PMIC" },
  };

  Serial.println("--- internal I2C scan (SDA 47 / SCL 48) ---");
  for (auto &e : expected) {
    bool found = M5.In_I2C.scanID(e.addr);
    Serial.printf("  0x%02X  %-18s %s\n", e.addr, e.name, found ? "OK" : "MISSING");
  }

  int extra = 0;
  for (uint8_t a = 0x08; a < 0x78; a++) {
    bool known = false;
    for (auto &e : expected) if (e.addr == a) known = true;
    if (!known && M5.In_I2C.scanID(a)) {
      Serial.printf("  0x%02X  (unexpected device)\n", a);
      extra++;
    }
  }
  Serial.printf("  %d unexpected device(s)\n", extra);
}

// -------------------------------------------------------------------- pages

static void drawInfoPage() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);

  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextSize(2);
  M5.Display.drawString("StopWatch VALIDATE", CX, 46);

  M5.Display.setTextDatum(top_left);
  M5.Display.setTextSize(1);
  int y = 78;
  for (int i = 0; i < lineCount && y < 430; i++) {
    M5.Display.drawString(lines[i], SAFE_X0, y);
    y += 14;
  }
}

// Targets sit near the circle edge on all four cardinal points. Tapping each
// and reading the printed coordinates answers Q3: does touch span 0..465, or
// does the declared raw range of 233 clamp it to a quadrant?
static void drawTouchPage() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.drawCircle(CX, CY, R - 1, TFT_DARKGREY);
  M5.Display.drawCircle(CX, CY, R / 2, TFT_DARKGREY);
  M5.Display.drawFastHLine(0, CY, 466, TFT_DARKGREY);
  M5.Display.drawFastVLine(CX, 0, 466, TFT_DARKGREY);

  const int t = 26;
  M5.Display.drawCircle(CX, t, 14, TFT_YELLOW);          // N
  M5.Display.drawCircle(CX, 466 - t, 14, TFT_YELLOW);    // S
  M5.Display.drawCircle(t, CY, 14, TFT_YELLOW);          // W
  M5.Display.drawCircle(466 - t, CY, 14, TFT_YELLOW);    // E

  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextSize(1);
  M5.Display.drawString("tap the 4 targets", CX, CY - 26);
  M5.Display.drawString("coords print to serial", CX, CY - 10);
  M5.Display.drawString("BtnA clears  BtnB next", CX, CY + 14);
}

static void drawImuPage() {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextSize(2);
  M5.Display.drawString("IMU", CX, 70);
  M5.Display.setTextSize(1);
  M5.Display.drawString("hold flat, then tilt", CX, 100);
}

static void drawPage() {
  switch (page) {
    case 0: drawInfoPage();  break;
    case 1: drawTouchPage(); break;
    case 2: drawImuPage();   break;
  }
}

// --------------------------------------------------------------------- main

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);

  Serial.begin(115200);
  delay(2000);  // let USB CDC enumerate before the first write

  Serial.println();
  Serial.println("===== M5Stack StopWatch VALIDATION =====");

  collectFacts();
  scanInternalI2C();

  Serial.println("========================================");
  Serial.println("BtnB cycles pages. BtnA buzzes.");

  M5.Display.setBrightness(160);
  drawPage();

  // Q6: does the motor work at all? Two pulses at boot.
  buzz(200, 120);
}

void loop() {
  M5.update();
  buzzService();

  // Q5: which physical button is which.
  if (M5.BtnA.wasPressed()) {
    Serial.println("BtnA pressed  (G2 / KEYA / yellow)");
    buzz(200, 60);
    if (page == 1) drawTouchPage();
  }
  if (M5.BtnB.wasPressed()) {
    Serial.println("BtnB pressed  (G1 / KEYB / blue)");
    buzz(120, 40);
    page = (page + 1) % 3;
    drawPage();
  }

  // Q3: touch coverage. wasPressed() only - isPressed() is true on every loop
  // iteration and turned four taps into 2942 log lines the first time round.
  if (page == 1 && M5.Touch.getCount()) {
    auto t = M5.Touch.getDetail(0);
    if (t.wasPressed()) {
      Serial.printf("TOUCH  x=%d  y=%d  id=%d\n", t.x, t.y, t.id);
      M5.Display.fillCircle(t.x, t.y, 6, TFT_GREEN);
    }
  }

  // Live IMU readout, and a periodic serial re-dump so a monitor attached late
  // still catches the summary.
  static uint32_t last = 0;
  if (millis() - last > 500) {
    last = millis();

    if (page == 2) {
      float ax = 0, ay = 0, az = 0, gx = 0, gy = 0, gz = 0;
      M5.Imu.update();
      M5.Imu.getAccel(&ax, &ay, &az);
      M5.Imu.getGyro(&gx, &gy, &gz);

      char buf[48];
      M5.Display.setTextDatum(middle_center);
      M5.Display.setTextSize(2);
      snprintf(buf, sizeof(buf), "ax %+6.2f", ax);
      M5.Display.drawString(buf, CX, 170);
      snprintf(buf, sizeof(buf), "ay %+6.2f", ay);
      M5.Display.drawString(buf, CX, 200);
      snprintf(buf, sizeof(buf), "az %+6.2f", az);
      M5.Display.drawString(buf, CX, 230);
      snprintf(buf, sizeof(buf), "gx %+7.1f", gx);
      M5.Display.drawString(buf, CX, 270);
      snprintf(buf, sizeof(buf), "gy %+7.1f", gy);
      M5.Display.drawString(buf, CX, 300);
      snprintf(buf, sizeof(buf), "gz %+7.1f", gz);
      M5.Display.drawString(buf, CX, 330);
    }
  }

  static uint32_t lastDump = 0;
  if (millis() - lastDump > 5000) {
    lastDump = millis();
    Serial.println("--- summary ---");
    for (int i = 0; i < lineCount; i++) Serial.println(lines[i]);
    Serial.printf("Batt: %d%%  %d mV  chg=%d\n",
                  M5.Power.getBatteryLevel(),
                  M5.Power.getBatteryVoltage(),
                  (int)M5.Power.isCharging());
  }
}
