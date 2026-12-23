# Darkroom Companion — Physical Build Plan (v2)

**Document status:** Locked N16R8 wiring plan (matches `v0.2.1 wiring diagram.json`)  
**Target hardware:** **ESP32-S3-DevKitC-1 N16R8** (16 MB Flash, 8 MB Octal PSRAM), 3.5-inch ST7796U 480×320 TFT with microSD, two KY-040 rotary encoders, DPDT ON-OFF-ON mode selector, LEDs, and passive electromagnetic buzzer.

> **Important:** Confirm the TFT manual (VCC input range and backlight `LED` pin requirements) and your exact 2N2222 transistor package pinout before applying power. Always disconnect USB power before changing wires.

---

## 1. Power Architecture

Use one regulated **5V USB-C power supply** (rated 2A) connected to the ESP32-S3 board's **COM** USB-C port.

- **COM:** USB-to-serial interface (programming, serial monitor, and prototype power).
- **USB:** Native USB/OTG port; leave unconnected.
- **TFT power:** Supplied from the 14-pin header (`VCC` / `GND`), not the display's USB-C port if fitted.

### Power distribution

| ESP32-S3 pin | Destination | Notes |
|---|---|---|
| `5V` | TFT `VCC` | **Only after confirming the TFT manual/silkscreen accepts 5V** (look for an onboard 3.3V regulator such as `AMS1117` / `662K`). If 3.3V-only, connect to `3V3`. |
| `GND` | TFT `GND` | Common ground |
| `3V3` | Both KY-040 `VCC` pins | **Never power KY-040 modules from 5V** (their pull-ups would feed 5V into 3.3V ESP32-S3 GPIOs). |
| `5V` | Buzzer positive (`+`) | Switched on low side by 2N2222 NPN transistor with a second 2N2222 acting as a flyback diode |
| `GND` | All peripheral grounds | All grounds must be tied together |

**Power-safety note:** Do not feed an external 5V supply onto the ESP32-S3 `5V` pin while USB is plugged in unless backfeed protection is confirmed.

### Decoupling capacitors

| Marking | Value | Placement |
|---|---|---|
| `104` | 100 nF ceramic | Across TFT `VCC`–`GND`, close to TFT header |
| `104` | 100 nF ceramic | Across `3V3`–`GND`, close to encoder supply rail |
| *(optional)* | 100–470 µF electrolytic | Across `5V`–`GND` if supply dips under buzzer/TFT load (observe polarity!) |

Do **not** fit encoder signal filter capacitors initially. Test raw rotation first; excessive capacitance makes fast rotation miss counts.

---

## 2. TFT Display & microSD (Shared SPI Bus)

3.5-inch **ST7796U, 480×320**, with onboard microSD slot and unused capacitive touch.

| TFT header pin | Label | ESP32-S3 GPIO | Function |
|---:|---|---:|---|
| 1 | `VCC` | `5V` *(verify manual)* | Display power |
| 2 | `GND` | `GND` | Ground |
| 3 | `LCD_CS` | `GPIO 10` | TFT chip select |
| 4 | `LCD_RST` | `GPIO 8` | TFT reset |
| 5 | `LCD_RS` / `DC` | `GPIO 9` | Data / Command |
| 6 | `MOSI` | `GPIO 11` | Shared SPI data out |
| 7 | `SCK` | `GPIO 12` | Shared SPI clock |
| 8 | `LED` | `GPIO 2` *(via driver/resistor)* | Backlight enable / PWM |
| 9 | `MISO` | `GPIO 13` *(or disconnect — see note)* | Shared SPI data in |
| 10 | `CTP_SCL` | Not connected | Touch unused |
| 11 | `CTP_RST` | Not connected | Touch unused |
| 12 | `CTP_SDA` | Not connected | Touch unused |
| 13 | `CTP_INT` | Not connected | Touch unused |
| 14 | `SD_CS` | `GPIO 14` | microSD chip select |

### Backlight control (Colour Paper safety)

Software-controlled backlight shutdown is essential for **Colour paper mode** (and prevents bright boot flashes before `setup()` finishes reading the mode selector).

- **Do NOT connect a bare ~95 mA backlight LED directly to `GPIO 2`** (ESP32-S3 GPIO safe limit is ~20 mA).
- Check the PCB next to TFT pin 8 (`LED`):
  - **If there is a small SMD transistor** (e.g., `Q1` / `J3Y`) near the `LED` pin: connect `GPIO 2` → **1 kΩ resistor** → TFT `LED`, plus a **10 kΩ pull-down from `GPIO 2` to `GND`** (keeps backlight **hard OFF** during boot/reset).
  - **If there is NO transistor** (bare LED anode): drive the backlight through an external 2N2222 / logic-level N-MOSFET controlled by `GPIO 2` with a **10 kΩ pull-down from `GPIO 2` to `GND`**.
- **Fog-test note:** Software blanking (`fillScreen(BLACK)`) alone leaks significant light through an IPS panel. Always confirm the backlight goes physically dark in **Colour paper mode** and perform a photographic fog test before exposing RA-4 colour paper or B&W paper.

### Shared SPI MISO bench note

Some ST7796U breakout boards do not tri-state `LCD_MISO` when `LCD_CS` is `HIGH`, which blocks microSD reads. If Stage 3 (microSD mounting) fails with the TFT connected, **disconnect TFT pin 9 (`MISO`)**—the display is write-only, so only microSD `DO` needs `GPIO 13`.

---

## 3. Rotary Encoders (KY-040)

Power both KY-040 modules from **`3.3V`**. Internal pull-ups are used on `SW`, `CLK`, and `DT` (or onboard KY-040 pull-ups where fitted).

| Encoder signal | Left Encoder GPIO | Right Encoder GPIO |
|---|---:|---:|
| `CLK` | `GPIO 16` | `GPIO 21` |
| `DT` | `GPIO 17` | `GPIO 39` |
| `SW` | `GPIO 18` | `GPIO 40` |
| `VCC` | `3.3V` | `3.3V` |
| `GND` | `GND` | `GND` |

Optional noise-filtering capacitors (fit **only** if contact bounce occurs in testing): 100 nF from `GPIO 16`, `17`, `21`, `39` to `GND`.

---

## 4. Buttons

| Control | ESP32-S3 GPIO | Other terminal |
|---|---:|---|
| `START / STOP` | `GPIO 41` | `GND` |
| `SOFTWARE MODE` | *(omitted on physical build)* | Triggered by pressing **Left + Right encoder switches together** |

`GPIO 42` is kept reserved for the Wokwi simulation `MODE` button only.

---

## 5. Three-Position DPDT Mode Selector (Fail-Safe Dark)

ON-OFF-ON DPDT toggle switch (6 terminals: two independent poles, each with a common terminal `C` and two outer contacts `A`, `B`). Both ESP32-S3 inputs use **`INPUT_PULLUP`**.

### Fail-safe electrical truth table

**Centre OFF (`HIGH / HIGH`) maps to Colour Paper (dark/safe)** so that a broken wire, loose header, or open switch **always fails dark** rather than turning the screen on.

| Switch position | `GPIO 47` (`SW1`) | `GPIO 15` (`SW2`) | Operating mode | Display & LEDs |
|---|---:|---:|---|---|
| ON position A | `LOW` | `HIGH` | **B&W Paper** | ON (red text) |
| **Centre OFF** | **`HIGH`** | **`HIGH`** | **Colour Paper** | **OFF (fail-safe dark)** |
| ON position B | `HIGH` | `LOW` | **Film** | ON |
| *(Fault)* | `LOW` | `LOW` | **Invalid** | **OFF (fail-safe dark)** |

### Wiring (verify terminals with a multimeter continuity test first!)

| Switch terminal | Connection |
|---|---|
| Pole 1 common (`C1`) | `GPIO 47` |
| Pole 2 common (`C2`) | `GPIO 15` |
| Pole 1 outer A (`A1`) | `GND` |
| Pole 1 outer B (`B1`) | No connection |
| Pole 2 outer A (`A2`) | No connection |
| Pole 2 outer B (`B2`) | `GND` |

If the lever direction feels reversed after mounting, swap `A1`/`B1` and `A2`/`B2` (or swap the mode mapping in firmware).

---

## 6. Buzzer

Buzzer is connected to GPIO 1 via a 2N2222 transistor. Due to lack of diodes in initial build plan, currently planning to use the base-to-collector junction of an additional 2N2222 to protect the transistor driving the buzzer. This will be idenitfied via multimeter (instructions below) with the base leg acting as the positive end. I must clarify how this is wired.

1. Find the base. Put the red probe on one leg and touch the black to each of the other two. The base is the leg that gives a reading (about 0.6 to 0.7 V) to both.
2. Tell collector from emitter. Keep red on the base and compare the two readings. The emitter is usually slightly higher and the collector slightly lower. The difference may be only a few millivolts.
3. Double-check if you can. If your meter has an hFE socket, insert the transistor as NPN. The orientation that gives the much bigger number (typically 100 or more) has the pins right.

---

## 7. Status & Countdown LEDs

All four LEDs are moved onto general-purpose GPIOs completely clear of the N16R8's Octal PSRAM (`GPIO 35–37`) and onboard RGB LEDs (`GPIO 38` / `GPIO 48`).

| LED | ESP32-S3 GPIO | Series resistor | Meaning |
|---|---:|---|---|
| `RUN` | `GPIO 4` | 220–330 Ω | Solid when ready; flashes while running; off in Colour/Invalid |
| `Countdown 3` | `GPIO 5` | 220–330 Ω | Final 3 seconds indicator |
| `Countdown 2` | `GPIO 6` | 220–330 Ω | Final 2 seconds indicator |
| `Countdown 1` | `GPIO 7` | 220–330 Ω | Final 1 second indicator |

Wiring for each LED (use **one resistor per LED**):

```text
ESP32 GPIO ── 220–330 Ω resistor ── LED anode (+, longer leg)
LED cathode (−, flat edge / shorter leg) ── GND
