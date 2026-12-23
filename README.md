# Darkroom Companion

**Firmware:** `0.1.12.2`  
**Platform:** ESP32-S3-DevKitC-1 N16R8 (16 MB Flash, 8 MB Octal PSRAM)  
**Development environment:** PlatformIO / Wokwi / Arduino-style C++  
**Status:** Active development — current working baseline

Darkroom Companion is a standalone darkroom timer and photographic workflow assistant. It combines paper exposure timing, f-stop calculations, exposure test-strip planning, dodge-and-burn planning, film-development timing, and configurable darkroom equipment settings.

The project is designed to operate independently. Home Assistant, network services, and additional hardware modules are planned as optional extensions, not requirements for normal operation.

> **Current development status:** Firmware `0.1.12.2` aligns the pin map and fail-safe darkroom behaviour with the locked **ESP32-S3-DevKitC-1 N16R8** hardware plan (`Darkroom_Companion_Physical_Build_Plan_v2.md` and `diagram.json`), adds hardware TFT reset and backlight cutoff control, implements simultaneous dual-encoder `MODE` chord handling, resolves the calibration-override schema mismatch with atomic SD saves, enforces strict B&W red-only rendering, improves F-Stop Test Strip and Film display/performance efficiency, and provides a PlatformIO + Wokwi build configuration. Physical-hardware validation remains outstanding.

---

## Contents

- [What's new in 0.1.12.2](#whats-new-in-01122)
- [Current capabilities](#current-capabilities)
- [Hardware platform](#hardware-platform)
- [Controls](#controls)
- [Using the software](#using-the-software)
- [Darkroom configuration](#darkroom-configuration)
- [Film recipe database](#film-recipe-database)
- [Timing architecture](#timing-architecture)
- [Build and simulation setup](#build-and-simulation-setup)
- [Known limitations and outstanding issues](#known-limitations-and-outstanding-issues)
- [Planned development](#planned-development)
- [Build and test status](#build-and-test-status)

---

## What's new in 0.1.12.2

- **Locked ESP32-S3 N16R8 pinout:** Vacated Octal PSRAM pins (`GPIO 35–37`) and onboard RGB LED pins (`GPIO 38`, `GPIO 48`). Relocated status/countdown LEDs to `GPIO 4–7` and Mode Selector 2 to `GPIO 15`.
- **Hardware TFT reset & backlight control:** Added `TFT_RST` (`GPIO 8`) and `TFT_BL` (`GPIO 2`) with immediate hardware backlight shutdown in **Colour Paper** and **Invalid** modes, plus a dark-first `setup()` boot sequence (backlight stays dark until the first frame is rendered).
- **Fail-safe dark mode selector:** Configured both selector pins (`GPIO 47`, `GPIO 15`) with `INPUT_PULLUP` for a passive ON-OFF-ON DPDT switch where **Centre OFF (`HIGH`/`HIGH`) = Colour Paper (dark/safe)**, ensuring an open switch or broken wire always fails dark.
- **Cross-mode timer safety:** Moving the physical mode selector pauses **any** running timer (paper or film), banks elapsed time, stops the buzzer, and cuts the backlight immediately. All controls are locked out in `MODE_INVALID`; `MODE_COLOUR` remains operable with audio cues while dark.
- **Physical dual-encoder `MODE` chord:** Pressing **Left + Right encoder switches together** triggers `MODE` (short chord = mode cycle / back / undo; long chord $\ge 1.2\text{ s}$ = long `MODE`, e.g., New Strip), matching the intended physical front panel. `GPIO 42` remains active for Wokwi simulation.
- **Calibration override schema fixed & atomic SD saves:** Combination overrides now consistently create, edit, validate, and apply `effective_grade_factors` (preventing duplicate combinations). Saving uses verified atomic writes (`.tmp` → validate → `.bak` → `.json`) with automatic `.bak` power-loss recovery on boot; uncommitted edits stay in RAM until explicitly saved.
- **F-Stop Test Strip, Dodge & Burn, and Film display fixes:**
  - Interval (`1/4`, `1/2`, or `1` stop) is now displayed on the F-Stop Test Strip header alongside grade, baseline, and effective baseline.
  - Added `*UNCAL` indicator on Dodge & Burn and F-Stop Test Strip screens when the active setup/grade has no calibrated factor (falls back to `1.0×`).
  - Aligned F-Stop Test Strip countdown rounding (rounds up to tenths so `0.0s` never displays while running) and switched to flicker-free in-place digit updates.
  - Tightened Dodge & Burn layout for `320×240` displays and enforced strict red-only rendering in **B&W Paper** mode (including borders/accents; no cyan highlight fills).
  - Added clear `PAUSED` visual indication on active Film development/stop/fixer screens.
- **Alert priority, countdown LEDs & buzzer hardening:** Final 3/2/1-second countdown alerts take priority over progress alerts (`checkAlerts()`), film stop baths remain silent, countdown LEDs reflect `>= 3`, `>= 2`, and `>= 1` seconds remaining, and `queueBeeps()` silences active tones and clamps queue length to `MAX_BEEP_QUEUE`.
- **Efficiency & memory cleanups:** Removed duplicate full-screen clears (`tft.fillScreen`), cached all 12 active grade factors in RAM, eliminated per-loop heap `String` allocations in film agitation/timing, replaced repeated `pow()` calls with hardware-friendly math/lookup tables, and reduced SD I/O during Config Manager navigation.
- **Rationalised data files & PlatformIO + Wokwi setup:** Fixed `mgiv_rc` Grade 4–5 factors (`2.0`) and removed double-counting on `intrepid_compact_standard` in `/darkroom_setup.json`; set default recipe in `/recipes.json` to `HP5` (135, EI 400, 510-Pyro 1:100) and fixed trailing JSON syntax; added `platformio.ini`, `wokwi.toml`, `FilmRecipe.h`, and updated `partitions.csv`.

---

## Current capabilities

### Platform and interface

- ESP32-S3-DevKitC-1 N16R8 target (16 MB Flash, 8 MB Octal PSRAM).
- Landscape ILI9341 TFT interface in Wokwi (3.5-inch ST7796U 480×320 planned for physical hardware).
- Hardware TFT reset (`GPIO 8`) and backlight shutdown (`GPIO 2`).
- Two rotary encoders with push buttons (`LEFT_SW` + `RIGHT_SW` simultaneous press generates `MODE` on physical hardware).
- Dedicated `START/STOP` input (`GPIO 41`) and Wokwi-only `MODE` button (`GPIO 42`).
- Fail-safe passive ON-OFF-ON DPDT physical operating-mode selector (`GPIO 47`, `GPIO 15`).
- Running-status LED and three countdown LEDs (`GPIO 4–7`).
- Passive buzzer (`GPIO 1`) for timer and workflow alerts.
- MicroSD storage (`GPIO 14`) for `/recipes.json` and `/darkroom_setup.json`.
- Fully standalone — no Wi-Fi or Home Assistant required.

### Paper exposure

- **TIME:** Direct exposure timing (default baseline: `10.0` seconds).
- **F-STOP:** Exposure adjustment using fractional-stop ($\frac{1}{4}$-stop) calculations.
- **CALCULATOR:** Access to exposure-planning tools and equipment configuration.
- Exposure values displayed to one decimal place while retaining millisecond internal precision.
- Start, pause, and resume controls with elapsed-time banking.
- **B&W Paper** mode renders all TFT text and UI accents strictly in red.
- **Colour Paper** and **Invalid** modes cut the display backlight and suppress all LEDs.

### Calculator

The Calculator menu includes:

- **F-Stop Dodge & Burn:** Builds an ordered exposure plan (up to 8 operations) around the grade-calibrated baseline.
- **F-Stop Test Strip:** Produces a 7-step cumulative exposure sequence and runs incremental step exposures.
- **Contrast Test Strip:** Listed as planned / not yet available.
- **Enlarger & Paper Configuration:** Selects active equipment and manages profiles and combination calibration overrides.

Grade selection (`00` through `5` in half-grade steps, default Grade `2`) is shared across supported calculator workflows and blocked while a timer is running. The F-Stop Test Strip locks grade, baseline, and interval once exposures are underway.

### Film development

- Film recipes loaded exclusively from `/recipes.json` on microSD (up to 32 recipes).
- Selection by film, format, EI, developer, stop bath, fixer, and temperature.
- Timed developer, stop-bath, fixer, and wash stages driven by recipe configuration.
- Pause/resume support with clear `PAUSED` indication during timed stages.
- Development times displayed in `MM:SS`.
- Manual temperature selection from `18 °C` to `27 °C` (1 °C steps).
- Ilford-chart-based developer-time compensation with bilinear interpolation across published temperature columns (`18, 19, 20, 21, 22, 24, 25, 27 °C` — interpolating `23 °C` and `26 °C`) and 30-second reference rows (`4:00` to `25:00`), rounded to the nearest 15 seconds.
- Preserves recipe time unchanged at `20 °C`; rejects unsupported chart combinations rather than extrapolating.
- Warning displayed when compensated development time falls below 5 minutes.

Temperature compensation applies to the developer stage only; stop-bath, fixer, and wash timings remain as defined in the recipe.

### Darkroom configuration

The Configuration Manager loads `/darkroom_setup.json` from microSD and supports:

- Enlarger, paper, and filtration profile selection, duplication, editing, and deletion (built-in profiles are protected from direct edit/deletion).
- Grade-dependent exposure calibration factors (`00` to `5`).
- Combination-specific `effective_grade_factors` overrides that replace the default `paper × filtration` product.
- Atomic, validated saves to SD with `.bak` power-loss recovery.
- In-RAM 12-grade factor caching (zero SD reads during redraws or grade changes) with `*UNCAL` indication when a combination falls back to `1.0×`.

---

## Hardware platform

### Target hardware

**ESP32-S3-DevKitC-1 N16R8** (16 MB Flash, 8 MB Octal PSRAM).  
Wokwi simulates an ILI9341 (`320×240`) display; the physical build targets a 3.5-inch ST7796U (`480×320`) TFT with onboard microSD. See `Darkroom_Companion_Physical_Build_Plan_v2.md` for power, transistor driver, and safety wiring details.

### Locked N16R8 GPIO allocation

| Function | GPIO | Notes |
|---|---:|---|
| TFT CS | 10 | Shared SPI bus |
| TFT DC / RS | 9 | Data / Command |
| TFT RST | 8 | Hardware reset |
| TFT Backlight (`TFT_BL`) | 2 | Drive via transistor/resistor + 10 kΩ pull-down (do not drive bare LED directly) |
| SPI MOSI | 11 | Shared TFT & microSD |
| SPI SCK | 12 | Shared TFT & microSD |
| SPI MISO | 13 | Shared TFT & microSD (disconnect TFT MISO if display blocks SD) |
| microSD CS | 14 | Shared SPI bus |
| Left encoder CLK / DT / SW | 16 / 17 / 18 | Power KY-040 from `3.3V` only |
| Right encoder CLK / DT / SW | 21 / 39 / 40 | Power KY-040 from `3.3V` only |
| START / STOP | 41 | Momentary to GND (`INPUT_PULLUP`) |
| MODE (Wokwi only) | 42 | Omitted on physical build (use Left + Right encoder chord) |
| Mode selector 1 (`SW1`) | 47 | `INPUT_PULLUP` — DPDT Pole 1 |
| Mode selector 2 (`SW2`) | 15 | `INPUT_PULLUP` — DPDT Pole 2 |
| Running LED | 4 | 220–330 Ω series resistor |
| Countdown LEDs (3s / 2s / 1s) | 5 / 6 / 7 | 220–330 Ω series resistor each |
| Buzzer | 1 | Drive passive buzzer via NPN transistor (2N2222) |

`GPIO 35–37` (Octal PSRAM) and `GPIO 38`/`48` (onboard RGB LEDs) are intentionally unused.

### Fail-safe physical selector truth table

| Switch position | `GPIO 47` (`SW1`) | `GPIO 15` (`SW2`) | Operating mode | Backlight & LEDs |
|---|---:|---:|---|---|
| ON Position A | `LOW` | `HIGH` | **B&W Paper** | ON (red-only UI) |
| **Centre OFF** | **`HIGH`** | **`HIGH`** | **Colour Paper** | **OFF (fail-safe dark)** |
| ON Position B | `HIGH` | `LOW` | **Film** | ON |
| *(Fault)* | `LOW` | `LOW` | **Invalid** | **OFF (fail-safe dark, controls locked)** |

---

## Controls

Control actions are context-sensitive; the active screen displays concise control hints at the bottom.

| Control | Typical function |
|---|---|
| Left encoder rotate | Adjust values (e.g., ±10 s in TIME, ±¼ stop in F-STOP/Dodge & Burn, interval in Test Strip) or navigate menus |
| Right encoder rotate | Adjust baseline (±1 s), navigate steps, or edit parameter values |
| Left encoder short press | Confirm, enter subsection, or add Dodge/Burn operation |
| Right encoder short press | Undo last Dodge/Burn operation, cancel/reject in Test Strip, or step action in Film/Config |
| Right encoder long press ($\ge 1.0\text{ s}$) | Cycle contrast grade in supported Calculator screens |
| `START / STOP` | Start, pause, or resume a timed operation (also enters Step 1 from Test Strip setup) |
| Left + Right encoder press (physical `MODE`) | Short chord: cycle software mode / back / undo step. Long chord ($\ge 1.2\text{ s}$): New Strip in Test Strip |
| `MODE` button (`GPIO 42`, Wokwi only) | Simulates the dual-encoder `MODE` chord in Wokwi |

---

## Using the software

### TIME mode

1. Set the physical selector to **B&W Paper**.
2. Cycle to **TIME** mode.
3. Set the baseline exposure (Left encoder: ±10 s; Right encoder: ±1 s).
4. Press `START/STOP` to start, pause, or resume.

### F-STOP mode

Calculates exposure from the shared baseline and a signed quarter-stop adjustment (up to $\pm 8$ stops):

$$t_{\mathrm{new}} = t_{\mathrm{base}} \times 2^{\Delta s}$$

Where $t_{\mathrm{base}}$ is the baseline exposure in seconds and $\Delta s$ is the signed stop adjustment. Results are rounded to 0.1 s for display and millisecond-timed internally.

### F-Stop Exposure Test Strip

Creates a 7-step cumulative sequence centred on Step 4 (the effective baseline):

1. Open **Calculator → F-Stop Test Strip**.
2. Adjust interval (`1/4`, `1/2`, or `1` stop) with Left encoder and baseline with Right encoder. Hold Right encoder ($\ge 1.0\text{ s}$) to change contrast grade before starting.
3. Push Left encoder (or `START/STOP`) to begin the strip (locks interval, baseline, and grade).
4. Navigate steps with either encoder and press `START/STOP` to run the incremental exposure.
5. After each step, push Left to confirm complete or Right to reject/retry.
6. Short `MODE` on a completed step prompts to undo it; long `MODE` ($\ge 1.2\text{ s}$) prompts to start a new strip.

### Dodge & Burn planner

1. Open **Calculator → F-Stop Dodge & Burn**.
2. Set baseline (Right encoder) and stop adjustment (Left encoder): negative = **DODGE**, positive = **BURN**, zero = **NO ADJUST**. Hold Right encoder to change grade.
3. Push Left encoder to add the operation (up to 8 entries); push Right encoder to undo the most recently added operation.
4. The plan displays all **DODGE** exposures first, then **MAKE UP TO BASE** (flagged `INVALID PLAN` if dodges exceed effective baseline), followed by **BURN** exposures and running totals.

### Film development

1. Set the physical selector to **Film**.
2. Select film, format, EI, developer, stop bath, fixer, and chemistry temperature (`18–27 °C`).
3. Verify the compensated developer time (and heed any `< 5:00` warning).
4. Press `START/STOP` to step through developer, agitation prompts, stop bath, fixer, and wash stages.

Temperature compensation follows the [Ilford temperature-compensation chart (PDF)](https://www.ilfordphoto.com/wp/wp-content/uploads/2017/03/Temperature-compensation-chart.pdf) (see also [Digitaltruth](https://www.digitaltruth.com/devchart.php?doc=timetemp)).

---

## Darkroom configuration

Runtime equipment settings and calibration data are read from `/darkroom_setup.json` on microSD.

- `mg_rc_deluxe` (Ilford MULTIGRADE RC Deluxe) uses subtle Grade 4–5 compensation (`1.0909×`).
- `mgiv_rc` (Ilford MULTIGRADE IV RC) uses double Grade 4–5 compensation (`2.0×`).
- `intrepid_compact_standard` filtration uses `1.0×` factors across all grades (`calibration_required: true`) to avoid double-counting paper compensation.
- Papers with `null` grade factors (`mgiv_fb`, `mg_fb_classic`, `other_custom`) fall back to `1.0×` and display `*UNCAL` on calculator screens until calibrated.
- Combination-specific `calibration_overrides` store `effective_grade_factors` per `(enlarger_id, paper_id, filtration_id)` tuple and override the default `paper × filtration` product when saved.

Keep a backup of `/darkroom_setup.json` before making major changes.

---

## Film recipe database

Runtime film recipes are read from `/recipes.json` (`schema_version: 2`, `reference_temperature_c: 20`) on microSD.

- Default recipe: `HP5`, `135`, `EI 400`, `510-Pyro` (`1:100`).
- Includes `ZZ TEST FILM` with shortened timings for rapid workflow testing.
- Changes made offline must be copied to the physical or simulated microSD card and the device restarted.

---

## Timing architecture

### Current software timing

Firmware `0.1.12.2` builds on the deferred rendering and scheduling architecture from `0.1.12.1`:

- Screen redraws (`screenDirty`, `filmPanelDirty`, `timeDirty`) are deferred to `renderScreen()` at the end of `loop()`.
- Timers render their initial running state before `lastTick = millis()` starts counting; pause and physical mode changes call `bankElapsed()` so elapsed time is never lost or over-counted.
- Active calibration factors are pre-cached in RAM for all 12 grades so neither redraws nor grade switches touch the microSD card.

### Next architectural milestone

The next phase of development will break this monolithic `.ino` sketch into separate, testable C++ modules—starting with an isolated `ExposureTimer` component—followed by Input, Display, Configuration, Recipe Store, Film Workflow, and Calculator modules.

**No automatic enlarger switching is currently implemented.** Hardware timer output accuracy and isolated mains/LED switching must be built and verified with measurement equipment before connecting an enlarger.

---

## Build and simulation setup

### PlatformIO + VS Code + Wokwi

The repository includes `platformio.ini` and `wokwi.toml`:

- **Wokwi simulation environment:** `[env:esp32-s3-devkitc-1]` (default build output `.pio/build/esp32-s3-devkitc-1/firmware.bin` matched by `wokwi.toml`).
- **Physical N16R8 hardware environment:** `[env:esp32-s3-n16r8-hardware]` (16 MB Flash, 8 MB Octal PSRAM `qio_opi`).
- **Pinned libraries (`platformio.ini` / `libraries.txt`):**
  - `Adafruit GFX Library@1.11.11`
  - `Adafruit ILI9341@1.6.1`
  - `ArduinoJson@6.21.5`
- **Build for Wokwi:** `pio run -e esp32-s3-devkitc-1`
- **Build for N16R8 hardware:** `pio run -e esp32-s3-n16r8-hardware`
- **Simulate:** Open in VS Code with the Wokwi extension (`wokwi.toml` loads `.pio/build/esp32-s3-devkitc-1/firmware.bin` and `diagram.json`).

---

## Known limitations and outstanding issues

1. **Contrast Test Strip is not implemented:** Remains visible as planned/unavailable in the Calculator menu.
2. **Paper timer pause/resume needs physical validation:** Logic is implemented, but Wokwi emulation speed is not a substitute for real ESP32-S3 testing.
3. **No automatic enlarger control:** Mains SSR switching and RGB variable-contrast LED head control are planned future modules.
4. **No Home Assistant / MQTT integration:** Device is currently standalone.
5. **Manual temperature selection:** No temperature probe is currently connected.
6. **Physical hardware validation outstanding:** Confirm actual ST7796U driver/orientation, backlight transistor cutoff, photographic fog testing, encoder debounce, DPDT wiring, microSD sharing, and buzzer driver on bench hardware.
7. **Monolithic firmware structure:** All subsystems currently reside in `Darkroom-Companion-0.1.12.2.ino` (modularisation is the next project).
8. **Wokwi simulator approximations:** The 3-position ON-OFF-ON DPDT selector is simulated with two slide switches (`sel1`, `sel2`), and simultaneous encoder presses are simulated via a dedicated `MODE` button on `GPIO 42` (omitted on the physical build).

---

## Planned development

1. **Modularise the firmware:** Split the monolithic `.ino` into dedicated components (`ExposureTimer`, `DisplayManager`, `InputManager`, `DarkroomConfig`, `RecipeStore`, `FilmWorkflow`, `CalculatorEngine`, `Buzzer`).
2. **Hardware-backed `ExposureTimer`:** Isolate exposure deadlines from display, SD, and future network tasks; progress toward verified hardware-timer output switching.
3. **Contrast Test Strip & Split-Grade printing assistant.**
4. **Session and chemistry tracking:** Print/strip logs, print sizes, chemistry exhaustion, user presets, and step-complete workflows for unconnected enlargers.
5. **Optional Home Assistant integration (MQTT):** Telemetry and logging while preserving full offline operation.
6. **Modular hardware extensions:** Isolated SSR enlarger switching, RGB LED head control, environmental monitoring (e.g., SEN54-class), and exploratory spectral negative analysis (e.g., AS7341-class).

---

## Build and test status

### Current baseline: `0.1.12.2`

| Area | Status |
|---|---|
| ESP32-S3 N16R8 pin map & `diagram.json` alignment | Current |
| Hardware `TFT_RST` (GPIO 8) & `TFT_BL` (GPIO 2) cutoff | Implemented |
| Fail-safe dark DPDT mode selector & cross-mode pause | Implemented |
| Dual-encoder `MODE` chord (`LEFT_SW + RIGHT_SW`) | Implemented |
| B&W Paper red-only UI compliance (`uiColor`) | Implemented |
| F-Stop Test Strip interval display & `*UNCAL` flag | Implemented |
| F-Stop Test Strip rounding & flicker-free digit redraw | Implemented |
| Calibration override creation, validation & application (`effective_grade_factors`) | Implemented |
| Atomic config save & `.bak` power-loss recovery | Implemented |
| Countdown LEDs (3s / 2s / 1s) & alert priority | Fixed |
| Deferred screen rendering & 12-grade RAM calibration cache | Implemented |
| Film recipe loading, workflow, `PAUSED` display & Ilford temp compensation | Implemented |
| PlatformIO + Wokwi build configuration | Configured |
| Separate component modules (`ExposureTimer`, etc.) | Next project |
| Physical ST7796U hardware & photographic fog testing | Pending hardware build |

### Before physical use

- Follow `Darkroom_Companion_Physical_Build_Plan_v2.md` stage-by-stage and disconnect USB before changing wiring.
- Verify TFT `VCC` rating and backlight `LED` pin driver circuitry (`GPIO 2` must not directly drive a ~95 mA backlight).
- Confirm physical backlight darkness in **Colour Paper** mode and perform photographic fog tests before exposing paper.
- Verify all GPIO allocations, encoders, DPDT switch continuity, microSD mounting (disconnect TFT `MISO` if it blocks SD), LEDs, and buzzer transistor driver.
- Do not connect an enlarger to an unvalidated switching circuit.

---

**Current source baseline:** `Darkroom-Companion-0.1.12.2.ino` + `FilmRecipe.h`
