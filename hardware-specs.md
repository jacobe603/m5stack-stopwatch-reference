# StopWatch (C152) — Hardware Specifications

Sources, in order of authority:

1. `docs/StopWatch-C152-datasheet.pdf` — official product datasheet, **rev 2026-08-11**.
2. M5GFX `src/M5GFX.cpp` and M5Unified `src/M5Unified.cpp` / `src/utility/*` — the code that
   actually drives the board (M5GFX 0.2.26 / M5Unified 0.2.19).
3. `boards.txt` + `variants/m5stack_stopwatch/pins_arduino.h` from m5stack:esp32 **3.3.8**,
   read from the local install at
   `C:\Users\jacob\AppData\Local\Arduino15\packages\m5stack\hardware\esp32\3.3.8\`.

Where these disagree, the disagreement is called out rather than resolved silently.

---

## Specification table

| Parameter | Value |
|---|---|
| SoC | ESP32-S3R8, Xtensa 32-bit LX7 dual-core, 240 MHz |
| Flash | 16 MB |
| PSRAM | 8 MB (the **R8** part number means octal/OPI) |
| Wireless | 2.4 GHz Wi-Fi. **No Bluetooth claim on the datasheet** — but the ESP32-S3 has BLE, and `Stopwatch-Micro` ships a working BLE HID build. Treat BLE as available, Bluetooth Classic as absent (S3 has no BR/EDR). |
| Display | 1.75" AMOLED round touch, 466x466, CO5300 driver, QSPI |
| Touch | CST820B |
| Buttons | 2 x programmable + 1 x power button |
| Haptics | Built-in vibration motor |
| Audio codec | ES8311 |
| Microphone | MEMS MIC |
| Speaker | AW8737A amplifier, 8 ohm @ 1 W, 1318 cavity speaker |
| IMU | BMI270 (6-axis) |
| RTC | RX8130CE |
| Expansion | HY2.0-4P (PORT.A) + rear 2.54 mm bus (7P + 6P) |
| Power management | M5PM1 multi-level PMIC |
| Battery | 450 mAh |
| Input power | USB Type-C, DC 5 V |
| Size | 52.0 x 52.0 x 15.5 mm |
| Weight | 39.0 g (package 49.5 g) |
| Body | Lanyard hole, rear magnetic attachment |

---

## Hardware erratum — the `BAT` silkscreen is wrong

Straight from page 2 of the datasheet:

> Some product batches have a printing error on the device label: the position indicated by the
> arrow in the image below is labeled **BAT**. The actual function of this pin is **5V IN**, an
> input for an external 5V power supply, not a battery pin. **Do not connect a lithium battery to it.**

This is **pin 14** of the rear EXT 2.54 bus.

---

## GPIO map

### Display — CO5300 over QSPI

| Signal | GPIO | Source |
|---|---|---|
| OLED_CS | G39 | datasheet + M5GFX `cfg.pin_cs` |
| OLED_SCK | G40 | datasheet + M5GFX `bus_cfg.pin_sclk` |
| OLED_TE | G38 | datasheet; M5GFX sets `input_pullup` |
| OLED_D0 | G41 | `bus_cfg.pin_io0` |
| OLED_D1 | G42 | `bus_cfg.pin_io1` |
| OLED_D2 | G46 | `bus_cfg.pin_io2` |
| OLED_D3 | G45 | `bus_cfg.pin_io3` |
| OLED_RST | *M5IOE1 IO5* | not an ESP32 pin |

Bus: `SPI2_HOST`, `spi_mode = 0`, `spi_3wire = true`, `freq_write = 80 MHz`, `freq_read = 1 MHz`,
`bus_shared = false`.

### Touch — CST820B

| Signal | GPIO |
|---|---|
| SDA | G47 (shared system I2C) |
| SCL | G48 (shared system I2C) |
| TP_INT | G13 |
| TP_RST | *M5IOE1 IO4* |

M5GFX instantiates `lgfx::Touch_CST816S` on `I2C_NUM_1` at 400 kHz.

### Buttons

| Button | GPIO | Datasheet label | M5Unified |
|---|---|---|---|
| KEY A | G2 | KEYA (YELLOW) | `M5.BtnA` (raw bit 0) |
| KEY B | G1 | KEYB (BLUE) | `M5.BtnB` (raw bit 1) |
| Power | — | — | not readable; M5PM1-managed |

Both are configured by M5Unified as plain `input` (no internal pull enabled), read active-low:

```cpp
case board_t::board_M5StopWatch:
  use_rawstate_bits = 0b00011;
  btn_rawstate_bits = ((!m5gfx::gpio_in(GPIO_NUM_2)) & 1)
                    | ((!m5gfx::gpio_in(GPIO_NUM_1)) & 1) << 1;
```

### Audio — ES8311 + MEMS mic + AW8737A

| Signal | GPIO |
|---|---|
| I2S_MCLK | G18 |
| I2S_BCLK | G17 |
| I2S_LRCK / WS | G15 |
| I2S_ASDOUT (codec out -> ESP) | G16 |
| I2S_DSDIN (ESP -> codec) | G21 |
| Codec control | system I2C, ES8311 at `0x18` |
| Codec + mic power | *M5IOE1 IO3* (`PYB_AU_EN`) |
| Speaker amp enable | *M5IOE1 IO10* (`PYB_SPK_EN`) |

M5Unified's defaults for this board:

- **Mic**: `I2S_NUM_1`, mck 18, bck 17, ws 15, data_in 16.
- **Speaker**: `I2S_NUM_0`, mck 18, bck 17, ws 15, data_out 21, `magnification = 4`,
  44100 Hz, stereo, not a buzzer, no DAC.

Note the mic and speaker share MCLK/BCLK/WS but sit on **different I2S peripherals**.

### I2C buses

| Bus | SCL | SDA | Notes |
|---|---|---|---|
| System (internal) | **G48** | **G47** | RTC, IMU, touch, PMIC, IO expander, audio codec |
| PORT.A (external) | G10 / G11 | G11 / G10 | see conflict below |

**Conflict — PORT.A SDA/SCL assignment is ambiguous.** The datasheet pin map only says the
HY2.0-4P carries `GND (black) / 5V (red) / G10 (yellow) / G11 (white)`. The two software sources
disagree on which is which:

- `pins_arduino.h` (core 3.3.8): `SCL = 10`, `SDA = 11`
- M5Unified `_pin_table_i2c_ex_in` (columns are `In SCL, SDA, EX SCL, SDA`):
  `{ board_M5StopWatch, GPIO_NUM_48, GPIO_NUM_47, GPIO_NUM_11, GPIO_NUM_10 }`
  i.e. **EX SCL = 11, EX SDA = 10**

**UNVERIFIED.** Use `M5.Ex_I2C` rather than the `SDA`/`SCL` constants, so M5Unified's own table
decides — and if a Grove sensor refuses to answer, swap the two before suspecting the sensor.

### System I2C device addresses

| Address | Device |
|---|---|
| `0x15` | CST820B touch |
| `0x18` | ES8311 audio codec |
| `0x32` | RX8130CE RTC |
| `0x4F` | M5IOE1 IO expander |
| `0x68` | BMI270 IMU |
| `0x6E` | M5PM1 PMIC |

M5GFX's autodetect distinguishes StopWatch from PaperMono by probing exactly this bus:
CST820B present **and** no NFC at `0x50` means StopWatch.

### Other ESP32 pins

| Signal | GPIO |
|---|---|
| PY_IRQ (M5PM1 interrupt to host) | G12 |
| UART0 TX | G43 (rear bus, muxed) |
| UART0 RX | G44 (rear bus, muxed) |
| USB D+ | G20 (rear bus, muxed) |
| USB D- | G19 (rear bus, muxed) |
| BOOT | G0 |

---

## M5PM1 (PMIC, `0x6E`)

Power rails:

| Rail | Enable |
|---|---|
| 3V3_L2 | `PM_3V3_L2_EN` (DCDC3V3_EN_PP) |
| 3V3_L1 | `PM_3V3_L1_EN` (LDO3V3_EN_PP) |
| Grove / PORT.A 5 V | `PM_EXT_5V_EN` (BOOST5V_EN_PP) — `M5.Power.setExtOutput(bool)` |

GPIO:

| PM1 GPIO | Function |
|---|---|
| PYG0 | `RTC_INT & IMU_INT` — interrupt wake-up signal |
| PYG1 | `G12_PY_IRQ` — interrupt line out to the ESP32 on G12 |
| PYG2 | `CHG_STAT` — charging status, **low = charging** |
| PYG3 | `CHG_PROG` — charge current select |
| PYG4 | `PORT_INT` — external-power wake-up signal |

Charge current:

| `PMG3_CHG_PROG` | Charge current |
|---|---|
| LOW | 425 mA |
| HIGH | **185 mA (default)** |

M5Unified configures PM1 `gpio2` as an input at `M5.begin()` and reads it for `isCharging()`.
It also, during autodetect, writes PM1 register `0x09` (I2C_CFG) to `0x00` to disable I2C idle
sleep, zeroes the watchdog at `0x0A`, and sets bits `0x17` in `0x06` (PWR_CFG: LED control,
3V3 LDO, 3V3 DCDC, charging).

---

## M5IOE1 (IO expander, `0x4F`)

The board hangs six functions off this chip. Note the class uses **1-based names with 0-based
indices** (`M5IOE1_Class::gpio1 == 0`).

| IOE1 pin | Datasheet name | Function |
|---|---|---|
| IO1 | `PYB_MUX_CTR` | Rear-bus MUX_IO_1/2 select: **LOW = UART (default)**, HIGH = USB |
| IO3 | `PYB_AU_EN` | ES8311 + MIC power |
| IO4 | `PYB_TP_RST` | Touch reset |
| IO5 | `PYB_OLED_RST` | Display reset |
| IO8 | `PYB_L3B_EN` | 3V3_L3B — AMOLED panel power |
| IO9 | `PYB_MT_PWM` | Vibration motor PWM (PWM channel 1) |
| IO10 | `PYB_SPK_EN` | AW8737A speaker amplifier enable |

M5Unified sets `REG_I2C_CFG` (`0x23`) to `0x00` to disable the expander's I2C sleep, then drives
IO1/3/4/5/8 push-pull output and pulses IO4 + IO5 low for 8 ms to reset touch and display.

> The comment in `M5Unified.cpp` labels IOE1 `gpio4` as "display power". Per the datasheet, IO4 is
> **touch reset** and IO8 is the display rail. The code's *behaviour* (drive IO4 high) is correct
> either way; only the comment is off. Trust the datasheet naming.

---

## Rear EXT 2.54 mm bus

Two headers, 7P + 6P, numbered 1..14 as printed:

| Left pin | Signal | Right pin | Signal |
|---|---|---|---|
| 1 | **3V3_L2** | 2 | G3 |
| 3 | MUX_IO_1 — `G43 (UART0_TX)` / `G20 (USB_DP)` | 4 | G4 |
| 5 | MUX_IO_2 — `G44 (UART0_RX)` / `G19 (USB_DM)` | 6 | G5 |
| 7 | G9 | 8 | G6 |
| 9 | G0 (BOOT) | 10 | G7 |
| 11 | **GND** | 12 | G8 |
| 13 | — (not connected) | 14 | **`BAT` silkscreen = 5V IN, see erratum** |

MUX behaviour, controlled by M5IOE1 IO1 (`PYB_MUX_CTR`):

| `PYG1_HAT_SW` | MUX_IO_1 / MUX_IO_2 become |
|---|---|
| LOW | `G43_U0TXD` / `G44_U0RXD` (**default**) |
| HIGH | `USB_P` / `USB_N` |

## PORT.A (HY2.0-4P)

| Wire | Signal |
|---|---|
| Black | GND |
| Red | 5V (gated by `PM_EXT_5V_EN`) |
| Yellow | G10 |
| White | G11 |

The 5 V on this connector is **off until you call `M5.Power.setExtOutput(true)`**.

---

## Arduino board definition (m5stack:esp32 3.3.8)

FQBN: **`m5stack:esp32:m5stack_stopwatch`** — board menu name `M5StopWatch`.

```
m5stack_stopwatch.vid.0=0x303a
m5stack_stopwatch.pid.0=0x1001
m5stack_stopwatch.build.mcu=esp32s3
m5stack_stopwatch.build.variant=m5stack_stopwatch
m5stack_stopwatch.build.board=M5STACK_STOPWATCH
m5stack_stopwatch.build.usb_mode=1
m5stack_stopwatch.build.cdc_on_boot=1
m5stack_stopwatch.build.flash_size=16MB
m5stack_stopwatch.build.flash_mode=dio
m5stack_stopwatch.build.boot=qio
m5stack_stopwatch.build.partitions=default
m5stack_stopwatch.build.psram_type=qspi        <-- base value; overridden by the PSRAM menu
m5stack_stopwatch.build.memory_type={build.boot}_{build.psram_type}
```

The `PSRAM` menu lists `opi` **first**, so the effective default is `qio_opi`, which is what the
board needs. The stale `psram_type=qspi` base property is only reached if you explicitly pick
"QSPI PSRAM" — don't. See the OPI warning in `CLAUDE.md`.

USB VID/PID `0x303A:0x1001` is the generic Espressif USB-Serial/JTAG identity, so Windows will show
it as a normal COM port with no M5-specific driver.

---

## Comparison with other round M5 devices

Do not reuse code or search results from these — they are different hardware:

| Device | MCU | Display | Driver | Touch |
|---|---|---|---|---|
| **StopWatch (C152)** | ESP32-S3R8 | 1.75" round AMOLED 466x466 | CO5300 QSPI | CST820B |
| M5Dial | ESP32-S3 | 1.28" round **LCD** 240x240 | GC9A01 SPI (M5GFX `Panel_GC9A01`) | FT5x06 family |
| M5DinMeter | ESP32-S3 | 1.14" LCD | ST7789 | none |

The CO5300 is also used by the LilyGO T-Watch-Ultra — LovyanGFX's `Panel_CO5300` was written for
that board and carries its 502x410 defaults, which `Panel_StopWatch` overrides. If you find CO5300
sample code online, check the geometry before trusting it.
