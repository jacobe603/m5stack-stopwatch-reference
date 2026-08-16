# Developing firmware with an LLM

This repo was written almost entirely by a person and an LLM working together on hardware neither
had used before. The firmware is the visible output; the part worth copying is the **structure that
made the firmware possible**, because embedded work punishes a model's default failure modes harder
than most software does.

This file is the thesis. It is not a tutorial on prompting.

---

## Why embedded is a hard case

A model writing web code that guesses wrong gets a stack trace. A model writing firmware that
guesses wrong gets **a dark screen and no error**, and every dark screen has a dozen plausible
causes. Four properties make it worse:

| Property | Consequence |
|---|---|
| **Facts are physical** | A pin number is right or wrong; there is no "works on my machine". Plausible-sounding pin maps are worthless. |
| **Failures are silent** | Wrong PSRAM mode compiles clean and boots — the display just never initialises. No log, no crash. |
| **The feedback loop is slow and manual** | Compile, flash, press a button, look at a screen. A model cannot close that loop alone. |
| **The documentation is wrong** | Not occasionally — this device's own datasheet gets the display size wrong, and its pin table contradicts the library's. |

Against that, an LLM's instinct to produce a confident, well-formed answer is actively dangerous.
The whole structure below exists to convert confidence into something checkable.

---

## The rules this repo runs on

### 1. Every fact carries its source, and unverified means labelled

Nothing in these files is asserted casually. Each claim is traceable to one of: the official
datasheet PDF (in `docs/`), the installed core's `boards.txt` or variant, the M5Unified/M5GFX
source that drives the board, or **a readout from the device itself**. Anything else is marked
**UNVERIFIED** in the text.

This sounds like documentation hygiene. It is actually a control on the model: an assistant that
must attach a source to each claim cannot smoothly interpolate a plausible pin number, because
there is nowhere for the citation to come from.

### 2. `validate/` runs before anything else

[`validate/validate.ino`](validate/) prints a full hardware readout — board ID, panel dimensions in
every rotation, PSRAM before and after `M5.begin()`, colour depth, battery, RTC, IMU type. It exists
so that the first thing anyone does is **replace assumptions with measurements**.

It immediately paid for itself. Three documented "facts" were wrong:

| Documented | Measured |
|---|---|
| Display is 466 x 466, centre (233, 233) | **468 x 468**, centre **(234, 234)**, in all four rotations |
| PORT.A 5 V defaults off | **Already on** after `M5.begin()` |
| RTC ships with a garbage date | Ships with **the correct date** |

Layout code written against the datasheet's 466 would have been off-centre on every screen, with
nothing to indicate why.

### 3. `CLAUDE.md` is a contract, not a summary

[`CLAUDE.md`](CLAUDE.md) is loaded into the model's context every session. It holds only what must
never be re-derived: the traps that cause silent failures, the verified hardware readout, the build
commands, and the architecture that spans files. Detail lives in the topic files, read on demand.

Two things make it work:

- **It leads with what fails silently.** OPI PSRAM, the mislabelled `BAT` pin, the PMIC-owned power
  button, the round screen's missing corners. A model that reads nothing else still avoids the four
  mistakes that produce no error message.
- **It is corrected when reality disagrees.** When a claim in it turned out stale, the fix was to
  edit `CLAUDE.md`, not to remember the correction for one session.

### 4. `lessons-learned.md` records the *shape* of each bug, not just the fix

Every entry answers "what did this look like while it was happening?" — because that is what makes
the next instance recognisable. A representative sample, all real:

- **A success test that cannot fail is not a test.** The Wi-Fi app decided NTP had replied by
  checking whether the clock read later than 2020. The clock is seeded from the RTC, so a device
  whose RTC read 2092 passed instantly — and the app that existed to fix the clock was corrupting
  it while reporting success, for an unknown number of runs.
- **A partial implementation of a rich source looks exactly like a complete implementation of a
  poor one.** We chose a BLE protocol partly because it carries transcript lines, then never parsed
  them. The two fields we did implement looked like a finished screen.
- **A global you can only *set*, never *add to*, needs exactly one owner.** Two peripherals each
  calling `setCallbacks()` on one BLE server: the second silently disabled the first. Advertising,
  pairing and the host-side connection all stayed healthy — only the device's private knowledge of
  the link was lost.
- **A channel-order bug produces a believable picture.** The first screenshot came back sharp,
  correctly laid out, and wrong: the framebuffer is big-endian, so green rendered as red. It was
  caught only because one element is drawn in a colour the code names out loud.

The through-line: **the expensive bugs were all invisible, not loud.** Cataloguing them by symptom
is what lets a model recognise the next one instead of re-deriving it.

### 5. The human closes the loop, and the split is explicit

The model cannot press a button, flip the device, or see the screen. So the division of labour is
stated rather than assumed:

- **The model can verify**: it compiles, it flashes, it reads serial captures, it checks invariants
  in exported data.
- **Only the person can verify**: anything involving buttons, touch, the IMU, haptics, or how a
  screen actually looks.

`CLAUDE.md` says this outright — *"there is no test suite, and there cannot be a useful one
off-device"* — so that "it compiles" is never mistaken for "it works". Several bugs in this repo
shipped precisely because something passed the checks a model can run.

### 6. Check invariants, not vibes

Where a property must hold by construction, check it mechanically. Time of possession accrues to
exactly one of two buckets whenever the clock runs, so `poss_us_ms + poss_them_ms == session_ms` on
every logged row. Verifying that across a real session — including rows where the device was
flipped mid-interval and the time split 2260/960 ms of a 3220 ms gap — proved the accounting in a
way that reading numbers never would.

This is the highest-leverage habit in the list. An invariant turns "looks right" into a test the
model can run alone.

---

## What the model got wrong, and what caught it

Kept honest deliberately — a repo that only lists successes teaches nothing about the failure modes.

| Failure | What caught it |
|---|---|
| Formatted a perfect save percentage as `.1000`, which reads as `.100` — the best possible number shown as the worst | **A person using it.** No test would have flagged a well-formed string. |
| Concluded no local source exposed subscription usage limits, having checked the API and the stats cache | **The user knowing their own system**: "I see it in my status bar, so it must be here somewhere." It was — in the JSON piped to the status-line command. |
| Assumed the framebuffer was little-endian | A screenshot of a screen containing a known-colour element |
| Set the timezone before the call that silently resets it | Arithmetic on a captured timestamp: local and UTC differed by exactly 6 h, which is correct CST — proving the timezone was fine and the date was not |

Three of those four were caught by **looking at real output**, not by reasoning. That is the
argument for `validate/`, for `capture.py`, for `screenshot.py`, and for exporting the session log
as a CSV a person can open.

---

## If you are copying this pattern

The reusable parts, in rough order of value:

1. **Write the validation sketch first.** Before any application code, print everything the hardware
   will admit to. You will find at least one documented fact that is wrong.
2. **Keep one always-loaded file for what must never be re-derived**, and lead it with the failures
   that produce no error message.
3. **Label unverified claims.** The point is not humility; it is that "UNVERIFIED" is a flag the
   model will act on, and an unmarked guess is one it will build on.
4. **Log bugs by symptom.** "The screen is dark and the upload succeeded" is more useful to your
   future self, and to a model, than "set PSRAM to OPI".
5. **Say plainly what the model cannot check**, so nobody mistakes a clean compile for a working
   feature.
6. **Find the invariants** in whatever your system produces, and check them on real output.

None of this is specific to the StopWatch, or to one model. It is what it takes to work on something
that fails silently, using a collaborator that is fluent, fast, and occasionally confidently wrong.
