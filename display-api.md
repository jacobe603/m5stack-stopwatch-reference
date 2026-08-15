# Display & Touch — CO5300 AMOLED via M5GFX

Everything here is read from M5GFX 0.2.26 source (`src/M5GFX.cpp`, `src/lgfx/v1/panel/
Panel_CO5300.hpp`, `Panel_AMOLED.hpp`) and the C152 datasheet. **UNVERIFIED on hardware.**

---

## The panel stack

```
M5.Display  ->  Panel_AMOLED_Framebuffer   (RGB565 buffer in PSRAM, autoDisplay = true)
                     |
                Panel_StopWatch : Panel_CO5300 : Panel_AMOLED
                     |
                Bus_QSPI on SPI2_HOST @ 80 MHz
```

`M5GFX::init_impl` explicitly builds the framebuffer wrapper for this board:

```cpp
case board_t::board_M5StopWatch:
  auto p = reinterpret_cast<Panel_StopWatch*>(_panel_last.get());
  if (p->initPanelFb()) {
    auto fbPanel = p->getPanelFb();
    if (fbPanel) {
      fbPanel->setBus(_bus_last.get());
      fbPanel->setAutoDisplay(true);
      setPanel(fbPanel);
    }
  }
  break;
```

### What that means in practice

- **Every draw goes to RAM first.** `fillRect`, `drawString`, sprite pushes — none of them touch
  the bus. Only the auto-display flush does.
- **A full-screen buffer costs ~438 KB of PSRAM** (468 x 468 x 2 bytes, RGB565). This is why OPI
  PSRAM is mandatory: at QSPI speeds the flush bandwidth would not keep up.
  **Measured 2026-08-15:** `M5.begin()` consumes **446,104 bytes** of PSRAM
  (8,388,608 total - 7,942,504 free), of which 438,048 is the framebuffer and the remaining ~8 KB
  is other M5GFX allocation. **7.9 MB of PSRAM is still free** — you have room for several
  full-screen sprites if you want them.
- **You usually do not need your own `M5Canvas`** for flicker-free rendering. Reach for one only
  when you want to compose something off-screen and blit it repeatedly (e.g. a pre-rendered digit
  set), not to avoid tearing.
- `M5.Display.waitDisplay()` blocks until the flush completes. `M5.Display.displayBusy()` polls.

There is a hardware **Tear Effect line on G38** (input, pull-up), programmed to `0x1D2` = 466. If
you ever chase tearing, that is the signal to sync against.

---

## Geometry: a 466-pixel circle

| Quantity | Value | Source |
|---|---|---|
| Advertised resolution | 466 x 466 | datasheet |
| **`M5.Display.width()` / `.height()`** | **468 / 468** | **measured on hardware 2026-08-15** |
| **Dimensions across `setRotation(0..3)`** | **468 x 468, unchanged** | **measured** — it is a square panel |
| **`getColorDepth()`** | **16 (rgb565)** | **measured** |
| `Panel_StopWatch` memory window | 480 x 480 | `Panel_StopWatch()` ctor |
| M5GFX `panel_width` / `panel_height` | 468 x 468 | autodetect `cfg.panel_width = 468` |
| `offset_x` / `offset_y` | 6 / 0 | autodetect |
| `offset_rotation` | 0 | autodetect |
| Tear Effect line | 0x1D2 = 466 | init command `0x44` |
| `readable` | false | you cannot read pixels back |
| `invert` | false | |

So the drawing surface is **468 x 468 with its centre at (234, 234)**, and the glass shows a circle
of about 466 across. Corners of the bounding square are not physically present — content placed
there is simply lost, with no warning.

Practical rules for a round screen:

```cpp
constexpr int W = 468;               // M5.Display.width(), verified
constexpr int CX = 234, CY = 234;    // W/2
constexpr int R  = 233;              // visible radius, approx

// Safe inscribed square for rectangular layout: side = 2R/sqrt(2) ~= 329,
// i.e. x,y from 69 to 398. Anything outside needs to respect the circle.
constexpr int SAFE_X0 = 69, SAFE_Y0 = 69, SAFE_W = 330, SAFE_H = 330;
```

- Centre-datum text (`setTextDatum(middle_center)`) rather than cursor-based layout.
- Big numbers in the middle, secondary info on an arc, status as a ring at the edge.
- `fillArc` / `drawArc` are the natural progress and gauge primitives here.
- Test every layout at the extremes — a string that fits at (0, 233) does not fit at (0, 40).

**Settled 2026-08-15:** `width()` reports **468**. The remaining unknown is cosmetic — exactly
which pixels near the rim are cut off by the 466 glass. Design with a couple of pixels of margin
and it does not matter.

## Rotation

`p->setRotation(0)` at init, and **all four rotations report 468 x 468** — confirmed on hardware.
Rotation therefore only changes which edge is "up" relative to the buttons and the lanyard hole,
never the coordinate space. Pick the one that puts text upright for how the device is actually
held; nothing in the layout maths changes.

## Brightness

`M5.Display.setBrightness(0..255)`. The CO5300 init sets register `0x51` to `0xA0` (160/255), so
the panel comes up at about 63%. On an AMOLED, brightness is also the dominant power draw and it
scales with lit pixels — see `power-management.md`. A dark UI with bright accents costs far less
than a white background.

Note the `Panel_StopWatch` init list also issues `0x20` (inversion off) and `0x36 = 0` (MADCTL
default) — it does **not** issue `0x3A` (pixel format), inheriting the parent `Panel_CO5300`
init's `0x3A = 0x55` = 16 bit/px.

---

## Touch

| Property | Value |
|---|---|
| Chip | CST820B |
| M5GFX driver class | `lgfx::Touch_CST816S` |
| I2C address | `0x15` |
| I2C port | `I2C_NUM_1` at 400 kHz |
| SDA / SCL | G47 / G48 (shared system bus) |
| INT | G13 |
| RST | M5IOE1 IO4 |
| Declared raw range | `x_min = y_min = 0`, `x_max = y_max = **233**` |
| `offset_rotation` | 0 |

Standard M5Unified usage:

```cpp
M5.update();
if (M5.Touch.getCount()) {
  auto t = M5.Touch.getDetail(0);
  if (t.wasPressed())  { /* ... */ }
  if (t.wasReleased()) { /* ... */ }
  // t.x, t.y, t.id, t.isPressed(), t.wasClicked(), t.isFlicking() ...
}
```

### Verified on hardware, 2026-08-15

**1. The `233` raw range is a red herring.** `x_max`/`y_max` of 233 is exactly half of 466, which
looked like it would clamp input to the top-left quadrant. **It does not** — LGFX's mapping
produces full-surface coordinates. Tapping the four cardinal edge targets gave:

| Target drawn at | Reported | Error |
|---|---|---|
| (234, 26) north | (246, 20) | +12, -6 |
| (234, 442) south | (240, 462) | +6, +20 |
| (26, 234) west | (24, 247) | -2, +13 |
| (442, 234) east | (452, 244) | +10, +10 |

X spans **24..452**, Y spans **20..462** — the whole surface. Errors of 5-20 px sound large until
you scale them: the panel is about **10.5 px/mm** (466 px across ~44.4 mm), so a fingertip contact
patch is itself 80-100 px wide. This is finger geometry, not miscalibration. **No touch calibration
is needed.**

Practical consequence: make touch targets **at least ~60 px** across and space them generously.

**2. Single touch confirmed.** `id` was 0 on every one of 2,942 samples. The CST816S/CST820B family
is single-point — do not design gestures that need two fingers. Swipes and taps are fine; the
factory firmware uses edge swipes.

**3. `isPressed()` fires every loop iteration.** Four taps produced **2,942** log lines. Use
`wasPressed()` for discrete events and reserve `isPressed()` for drag/hold tracking — otherwise one
tap gets counted as hundreds. This is exactly the failure mode that would ruin a shot counter, so
it is worth stating plainly: **count on `wasPressed()`, never on `isPressed()`.**

### Touch is usable here, but not on the critical path

The shot counter is operated bare-handed from the bench, so touch works. It is still the wrong
input for the one action performed hundreds of times per session, because the operator is watching
the game rather than the screen — a target you cannot see or feel is a target you miss. **The two
physical buttons plus the vibration motor handle counting; touch handles setup, correction, review
and export.** See `shot-counter.md`.

---

## Reference: the StopWatch panel init sequence

From `Panel_StopWatch::getInitCommands`, for anyone debugging at the register level:

```
0x11  Sleep out                     (+150 ms delay)
0xC4  0x80
0x35  0x80                          Tearing effect line on
0x44  0x01 0xD2                     TE scanline = 466
0x53  0x20                          Write CTRL display
0x20                                Display inversion off
0x36  0x00                          MADCTL
0x51  0xA0                          Brightness = 160
0x29                                Display on
```

Inherited from `Panel_CO5300` (run first): `0xFE 0x00` page select, `0xC4 0x80`,
`0x3A 0x55` (16 bpp), `0x35 0x00` TE on, `0x53 0x20`, `0x63 0xFF`, column/row address set,
sleep out, brightness, display on.
