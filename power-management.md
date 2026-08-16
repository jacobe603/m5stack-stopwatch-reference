# Power Management — M5PM1, battery, haptics

Sources: C152 datasheet (rev 2026-08-11), M5Unified `src/utility/Power_Class.cpp`,
M5GFX autodetect. **No current draw here has been measured. All runtime estimates are arithmetic,
not observation.**

---

## The M5PM1

An M5Stack-designed PMIC at I2C `0x6E` on the system bus (G47/G48). It owns the battery, the
charger, the 3V3 rails, the 5 V boost for PORT.A, and the power button.

### Rails

| Rail | Enable signal | Feeds |
|---|---|---|
| 3V3_L2 | `PM_3V3_L2_EN` (DCDC) | EXT bus pin 1, system |
| 3V3_L1 | `PM_3V3_L1_EN` (LDO) | system |
| EXT 5V | `PM_EXT_5V_EN` (boost) | PORT.A red wire |
| 3V3_L3B | M5IOE1 IO8 (`PYB_L3B_EN`) | AMOLED panel |

`M5.Power.setExtOutput(true)` turns on the PORT.A 5 V boost, and `M5.Power.getExtOutput()` reads
it back.

**Measured 2026-08-15: it is already ON after `M5.begin()`** — `getExtOutput()` returned `1` with
no call to `setExtOutput()`. An earlier assumption here that it defaults off was wrong. A Grove
sensor should have power immediately. The flip side is that it is a live 5 V boost you are paying
for whether or not anything is plugged in — **call `setExtOutput(false)` when PORT.A is unused**,
which for the shot counter is always.

### PMIC GPIO

| PM1 GPIO | Function | Access |
|---|---|---|
| PYG0 | `RTC_INT & IMU_INT` — wake source | PMIC-internal |
| PYG1 | `G12_PY_IRQ` — interrupt out to ESP32 G12 | ESP32 side is G12 |
| PYG2 | `CHG_STAT` — **low = charging** | `M5.Power.isCharging()` |
| PYG3 | `CHG_PROG` — charge current select | see below |
| PYG4 | `PORT_INT` — external-power wake | PMIC-internal |

M5Unified sets PYG2 to input at `M5.begin()` and implements `isCharging()` as:

```cpp
case board_t::board_M5StopWatch: // M5PM1_G2
  return M5pm1.getGPIOInput(M5PM1_Class::gpio2)
       ? is_charging_t::is_discharging : is_charging_t::is_charging;
```

### Charge current

| `PMG3_CHG_PROG` | Charge current |
|---|---|
| LOW | 425 mA |
| HIGH | **185 mA (default)** |

At the 185 mA default, a flat 450 mAh cell takes roughly **2.5-3 hours** to charge (CC/CV, so the
tail is slow). At 425 mA it is closer to an hour, at some cost in cell longevity.

### PMIC housekeeping done for you

During autodetect M5GFX writes, over I2C to `0x6E`:

| Register | Value | Why |
|---|---|---|
| `0x09` (I2C_CFG) | `0x00` | Disable I2C idle sleep. The PMIC stays powered across a shutdown, so a stale value here breaks PMIC comms on the next boot. |
| `0x0A` (WDT_CNT) | `0x00` | Disable the watchdog. |
| `0x06` (PWR_CFG) | set bits `0x17` | LED control, 3V3 LDO, 3V3 DCDC, charging enable. |

---

## Battery

| Parameter | Value |
|---|---|
| Capacity | 450 mAh |
| Chemistry | Li-ion / LiPo, 3.7 V nominal |
| Charge input | USB Type-C, 5 V |

```cpp
int   pct = M5.Power.getBatteryLevel();    // 0..100
int   mv  = M5.Power.getBatteryVoltage();  // millivolts
bool  chg = M5.Power.isCharging();
```

**Measured 2026-08-15, on USB with a full cell:** `100%`, `4170 mV`. Sane values, no calibration
needed to get a usable reading.

### `isCharging()` is not stable — debounce it

In the same capture, seconds apart:

```
Batt: 100%  4170 mV  chg=1
Batt: 100%  4164 mV  chg=0
Batt: 100%  4168 mV  chg=0
```

That is charge-termination cycling at the top of the CC/CV curve — the charger stops, the cell
relaxes a few millivolts, the charger resumes. `isCharging()` reads M5PM1 GPIO2 directly, so it
reports the instantaneous pin state with no filtering.

**Do not drive UI or logic off a single read.** Sample it over a second or two and take the
majority, or latch on a change only after N consecutive agreeing reads. A charging icon wired
straight to this will flicker.

### Better: use VBUS voltage to detect USB power

For "is it plugged in", read the rail instead of the pin:

```cpp
const bool usbPresent = (M5.Power.getVBUSVoltage() > 4000);   // millivolts
```

`getVBUSVoltage()` **does** have an `M5PM1` case in M5Unified 0.2.19 and returns a real voltage,
which does not bounce the way a charge-termination GPIO does.

**`getBatteryCurrent()` does not work on this board.** Its switch in `Power_Class.cpp` covers
AXP192, AXP2101, INA3221 and INA226 but has **no `pmic_m5pm1` case**, so it returns a hard `0`.
That is worse than no reading, because 0 is a plausible-looking value — anything reporting
"charging" from a negative current will conclude the opposite. Omit the field rather than publish
a fabricated zero.

On sibling M5 boards `getBatteryLevel()` is a voltage-curve estimate, not coulomb counting, and it
sags under load. Read it when idle, not mid-flush. **UNVERIFIED** whether the M5PM1 provides
anything better on this board — the 100% reading above does not exercise the interesting part of
the curve.

### Runtime budget — arithmetic, not measurement

450 mAh is a small cell for an AMOLED. No figure below has been metered:

| Load | Rough draw | Runtime from 450 mAh |
|---|---|---|
| ESP32-S3 active, Wi-Fi off, screen off | ~40-60 mA | 7-11 h |
| + AMOLED at moderate brightness, dark UI | ~+30-60 mA | 3-6 h |
| + AMOLED bright, light UI | ~+100-200 mA | 1.5-3 h |
| + Wi-Fi active | ~+80-120 mA | under 2 h |

**Implication for a shot counter:** a practice or game runs 60-90 minutes. That is survivable, but
not with a white background at full brightness and Wi-Fi up the whole time. Design for:

- Dark background, bright accents. On AMOLED, black pixels are genuinely off.
- Dim or blank the screen between events; wake on button press.
- Wi-Fi off during the session; bring it up only to export afterwards.

**Verify by measurement before trusting any of this.** The most useful single experiment is:
charge to 100%, run the real app for 30 minutes, read `getBatteryVoltage()` before and after.

---

## Vibration motor

The most important output on this device for a gloved user — it is the only feedback channel that
works with a catch glove on and eyes on the play.

```cpp
M5.Power.setVibration(0);      // off
M5.Power.setVibration(180);    // strong-ish
M5.Power.setVibration(255);    // full
```

Implementation (`Power_Class::setVibration`), StopWatch-specific:

- Drives **M5IOE1 PWM channel 1**, which is expander pin **IO9** (`PYB_MT_PWM`).
- PWM frequency is set to **2000 Hz** at `M5.begin()`.
- `level` (0..255) is scaled to a 12-bit duty: `duty12 = level * 0x0FFF / 255`.
- Level 0 disables the PWM output entirely rather than setting duty 0.

There is no built-in one-shot or pattern API. Write a small non-blocking helper — do **not**
`delay()` inside a button handler:

```cpp
// Non-blocking haptic pulse.
static uint32_t buzzUntil = 0;

inline void buzz(uint8_t level, uint16_t ms) {
  M5.Power.setVibration(level);
  buzzUntil = millis() + ms;
}

inline void buzzService() {
  if (buzzUntil && millis() >= buzzUntil) {
    M5.Power.setVibration(0);
    buzzUntil = 0;
  }
}
```

Distinguishable patterns matter more than strength — one short pulse for "save logged", two for
"goal logged", one long for "undo" is legible through a glove without looking.

**Verified 2026-08-15:** `setVibration(200)` for 60 ms produces a clearly felt buzz in the hand.
The mechanism works end to end — M5IOE1 PWM1 on IO9, no extra setup needed beyond `M5.begin()`.

**Still UNVERIFIED:** what a pulse costs in current, and how it reads through a glove.

---

## Power button and shutdown

| Action | Gesture |
|---|---|
| Power on / reset | Short press once |
| Power off | **Press twice quickly** |

The button goes to the M5PM1, not the ESP32. **Your firmware gets no shutdown notification.** There
is no hook, no callback, no "about to power off" interrupt you can rely on.

Consequences for anything that counts things:

- Persist to NVS (`Preferences`) **at the moment a value changes**, not on a timer and not at exit.
- A shot count is a handful of bytes; writing it on every increment is fine. NVS wear levelling on
  a 16 MB chip handles thousands of writes a day without concern.
- Keep a "session in progress" flag so a restart can offer to resume rather than starting at zero.

## Sleep

M5Unified exposes the usual surface (`M5.Power.deepSleep`, `M5.Power.lightSleep`,
`M5.Power.timerSleep`, `M5.Power.powerOff`). **UNVERIFIED on this board** — which of these the
M5PM1 implements as a true rail cut versus an ESP32 deep sleep is unknown, and it matters a lot for
battery life.

The PaperS3 lesson applies as a warning, not as a fact about this board: when a PMIC cuts main
power, `RTC_DATA_ATTR` variables are silently wiped and `esp_sleep_get_wakeup_cause()` returns
`UNDEFINED`. **Use NVS, not `RTC_DATA_ATTR`, until proven otherwise.**

The PMIC has two hardware wake sources wired up — `PYG0` (RTC alarm / IMU interrupt) and `PYG4`
(external power applied) — so an RTC-alarm or motion wake should be achievable. Working that out
is a separate experiment; do not design around it yet.

---

## Wake sources worth knowing about

| Source | Path |
|---|---|
| RTC alarm (RX8130CE) | RTC_INT -> M5PM1 PYG0 |
| IMU interrupt (BMI270) | IMU_INT -> M5PM1 PYG0 (shared with RTC) |
| External power applied | PORT_INT -> M5PM1 PYG4 |
| Any PMIC event -> ESP32 | M5PM1 PYG1 -> ESP32 **G12** |

RTC and IMU interrupts share a single PMIC pin, so if you use both you must ask each chip whether
it was the one that fired.
