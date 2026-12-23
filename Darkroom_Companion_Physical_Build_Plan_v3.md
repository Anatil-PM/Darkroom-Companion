# Darkroom Companion — Physical Build Plan (v3)

**Document status:** First physical breadboard build  
**Firmware:** `Darkroom-Companion-0.1.12.3.ino`  
**Target hardware:** ESP32-S3-DevKitC-1 **N16R8** — 16 MB flash, 8 MB octal PSRAM  
**Display:** Hosyond `741421390461`, 3.5-inch, 320×480 portrait IPS module, ST7796U controller, capacitive touch, onboard microSD slot  
**Controls:** Two KY-040 rotary encoders, START/STOP button, DPDT ON-OFF-ON mode selector  
**Outputs:** Four LEDs and a Gikfun `LYSB01GJLE5BS` passive electromagnetic buzzer driven through a 2N2222 transistor

> **Important:** Do not apply power until each stage’s wiring and power-off checks are complete. Always disconnect USB before changing, adding, removing, or moving a wire or component.

---

## Golden rules

1. Build one stage at a time.
2. Disconnect USB before every wiring change.
3. Wire the stage, inspect it, perform the stated multimeter checks, then power it and test it.
4. Disconnect USB again before starting the next stage.
5. Never power a KY-040 encoder from 5 V. Encoders use **3.3 V only**.
6. Never connect a bare TFT backlight or buzzer directly to an ESP32 GPIO.
7. Keep a written record of which breadboard row corresponds to each ESP32 pin.
8. If something becomes hot, smells, repeatedly resets the ESP32, or behaves unexpectedly, disconnect USB and stop. Do not “test it once more” until the cause is understood.

---

# 1. Parts and tools

## 1.1 Parts

| Item | Quantity | Notes |
|---|---:|---|
| ESP32-S3-DevKitC-1 N16R8 | 1 | Confirm `N16R8` on the module label |
| Hosyond 3.5-inch ST7796U TFT with microSD slot | 1 | 5 V module with onboard 3.3 V regulation |
| KY-040 rotary encoder modules | 2 | Pin order varies — always wire by silkscreen label |
| DPDT ON-OFF-ON toggle switch | 1 | Six terminals; centre position must be OFF |
| Momentary pushbutton | 1 | Used for START/STOP |
| 5 mm LEDs | 4 | RUN and countdown 3, 2, 1 |
| 220 Ω resistors | 4 | One for each LED; 330 Ω is an acceptable substitute |
| 1 kΩ resistor | 2 | Buzzer base and TFT backlight input |
| 470 Ω resistor | 1 | Alternative buzzer base resistor if required by §6.1 |
| 10 kΩ resistors | 2 | Buzzer base pull-down and TFT backlight pull-down |
| 2N2222 transistor | 1 required | Buzzer driver |
| Second 2N2222 transistor | 1 optional temporary part | Temporary diode substitute only — see §6.3 |
| `1N4148` or `1N4007` diode | 1 | Required for the finished buzzer circuit |
| 100 nF ceramic capacitors, marked `104` | 2 | Power-supply decoupling |
| Optional 100–470 µF electrolytic capacitor | 1 | Only if 5 V supply stability problems occur |
| Full-size 830-point solderless breadboard | 1 | Main build platform |
| Male-to-female dupont wires | Approximately 20 | TFT header connections |
| Male-to-male jumper wires | Approximately 20 | Breadboard links |
| Heat-shrink tubing | Assorted | Insulate selector and other soldered joints |
| Electrical or masking tape | 1 roll | Labels and temporary insulation |
| microSD card, FAT32 | 1 | Must contain `recipes.json` and `darkroom_setup.json` |
| Regulated 5 V USB-C supply, 2 A | 1 | Connect to the ESP32 board’s `COM` port |

## 1.2 Tools

| Tool | Purpose |
|---|---|
| Multimeter with continuity mode | Checking rails, switch terminals, shorts |
| Multimeter diode mode | Identifying transistor legs and checking LED polarity |
| Multimeter resistance mode | Measuring the buzzer before Stage 5 |
| Small screwdriver or tweezers | Seating jumper wires and components |
| Wire cutters/strippers | Preparing flying leads if required |
| Soldering iron and solder | Selector switch flying leads, if not pre-wired |
| Phone or camera | Photographing each completed stage |

---

# 2. Breadboard layout and power architecture

## 2.1 Breadboard orientation

Use the breadboard in landscape orientation, with its numbered rows running horizontally and the centre ravine running left-to-right.

Place the ESP32-S3 near the **left end** of the breadboard:

- ESP32 straddles the centre ravine.
- USB-C sockets point left, off or toward the end of the breadboard.
- The `COM` USB-C port must remain accessible.
- Leave the board’s native `USB` port unconnected.
- Each ESP32 pin must land in a separate breadboard row group.

Before inserting any other parts, make a written pin/row list, for example:

```text
GPIO10  -> row ___
GPIO9   -> row ___
GPIO8   -> row ___
GPIO2   -> row ___
GPIO12  -> row ___
GPIO11  -> row ___
GPIO13  -> row ___
GPIO14  -> row ___
```

Complete the list for every pin used. This list becomes essential once many similar jumper wires are fitted.

## 2.2 Power-rail plan

The intended rail allocation is:

```text
Top red rail, left section       = 5 V
Top black rail, left section     = GND
Top red rail, right section      = 3.3 V
Top black rail, right section    = GND, linked to left GND section

Bottom red rail                  = Additional 5 V landing points, if linked
Bottom black rail                = Additional GND landing points, if linked
```

### Prove the rail breaks before using this layout

Many full-size breadboards have a break in each power rail near the middle, but this is not universal.

With **no power connected**:

1. Set the multimeter to continuity mode.
2. Test along the top red rail from one end to the other.
3. If it beeps continuously from end to end, there is **no usable centre break**. Do not put 5 V on one half and 3.3 V on the other half of that same rail.
4. If there is a break, confirm there is no continuity between the left and right red sections.
5. Link the two black GND rail sections together at the centre with a short black jumper.
6. Confirm GND continuity from one end of the black rail to the other.
7. Label the rails with tape: `5V`, `3V3`, and `GND`.

If the top red rail has no centre break:

- Use the top red rail for **5 V only**.
- Use the bottom red rail for **3.3 V only**.
- Link and label both black rails as GND.
- Update your written rail diagram before proceeding.

Do not rely on the red printed line alone; some breadboards mark rail breaks differently.

## 2.3 Power distribution

Use one regulated **5 V, 2 A USB-C supply** connected to the ESP32 board’s `COM` USB-C port.

| ESP32-S3 pin | Destination | Notes |
|---|---|---|
| `5V` | 5 V rail | TFT power and buzzer positive supply |
| `GND` | GND rail | Common ground for every part of the circuit |
| `3V3` | 3.3 V rail | KY-040 encoder power only, unless otherwise stated |
| `GPIO2` | TFT `LED` through 1 kΩ | Backlight control; see §3.3 |
| `GPIO1` | Buzzer transistor base through a resistor | Never drive the buzzer directly from `GPIO1` |

### Power warnings

- Do not connect an additional external 5 V supply to the ESP32 `5V` pin while USB is connected unless the board’s power-path behaviour has been specifically confirmed.
- Do not power the KY-040 encoders from 5 V. Their onboard pull-ups could feed 5 V into ESP32 GPIO pins.
- The TFT is powered through its 14-pin header, not through any USB connector fitted to the display module.
- All grounds must be common: ESP32, TFT, encoders, selector, LEDs, buzzer transistor, and button.

## 2.4 Decoupling capacitors

Fit:

1. One `104` 100 nF ceramic capacitor across the TFT `VCC` and `GND` connections, as close to the TFT end of the wiring as practical.
2. One `104` 100 nF ceramic capacitor across the 3.3 V and GND rails near the encoder supply connections.

Ceramic capacitors are not polarised.

Do **not** fit capacitors to encoder signal pins initially. Test the encoders without them first. Excess capacitance can make fast encoder rotation unreliable.

An optional 100–470 µF electrolytic capacitor may be added across 5 V and GND later if the ESP32 resets when the buzzer sounds. If fitted:

- Positive lead to 5 V.
- Negative/striped lead to GND.
- Never reverse it.

---

# 3. TFT display and microSD

## 3.1 Confirmed TFT details

The fitted display is:

- Hosyond `741421390461`
- 3.5-inch IPS panel
- Native resolution 320×480 portrait
- ST7796U display controller
- FT-series capacitive touch controller
- SPI display interface
- Onboard microSD slot
- Working voltage: **5.0 V**
- Onboard 3.3 V regulation for module logic
- Backlight current: approximately **95 mA**
- Typical module power: approximately **0.5 W**

The firmware uses rotation 1, presenting the display in landscape orientation.

### Confirmed supply decision

Connect:

- TFT `VCC` to the **5 V rail**
- TFT `GND` to the **GND rail**

Do **not** power this TFT module from the ESP32’s 3.3 V rail.

## 3.2 TFT header wiring

Your photograph shows the header labels in this order, beginning at the top of the photograph:

```text
SD_CS
CTP_INT
CTP_SDA
CTP_RST
CTP_SCL
SDO(MISO)
LED
SCK
SDI(MOSI)
LCD_RS
LCD_RST
LCD_CS
GND
VCC
```

In the photograph, `VCC` is at the bottom and `SD_CS` is at the top.

**Wire by the printed label beside each pin, not merely by counting pins.**

| TFT label | Connect to | Suggested wire colour | Notes |
|---|---|---|---|
| `VCC` | 5 V rail | Red | Connect last during Stage 6 |
| `GND` | GND rail | Black | Connect first during Stage 6 |
| `LCD_CS` | `GPIO10` | Orange | TFT chip select |
| `LCD_RST` | `GPIO8` | White | TFT reset |
| `LCD_RS` | `GPIO9` | Yellow | Also called DC or RS |
| `SDI(MOSI)` | `GPIO11` | Green | ESP32 data output to TFT/SD |
| `SCK` | `GPIO12` | Blue | Shared SPI clock |
| `LED` | `GPIO2` through 1 kΩ | Purple | See §3.3 |
| `SDO(MISO)` | `GPIO13` | Violet | Shared SPI data input |
| `CTP_SCL` | Not connected | — | Touch unused |
| `CTP_RST` | Not connected | — | Touch unused |
| `CTP_SDA` | Not connected | — | Touch unused |
| `CTP_INT` | Not connected | — | Touch unused |
| `SD_CS` | `GPIO14` | Grey | microSD chip select |

The TFT and microSD slot share:

- `SCK` — `GPIO12`
- `SDI(MOSI)` — `GPIO11`
- `SDO(MISO)` — `GPIO13`

They have separate chip selects:

- TFT: `GPIO10`
- microSD: `GPIO14`

There is no separate SD module to wire.

## 3.3 Backlight wiring

The module documentation indicates that the backlight is on by default and that the `LED` pin is used when explicit backlight control is required. The fitted module is therefore treated initially as **Case (a): logic-controlled backlight input**.

Wire it as follows:

```text
GPIO2 ── 1 kΩ resistor ── TFT LED pin
  │
  └── 10 kΩ resistor ── GND rail
```

Rules:

- Never connect `GPIO2` directly to the TFT `LED` pin without the 1 kΩ resistor during this first build.
- The 10 kΩ pull-down connects from the `GPIO2` side of the 1 kΩ resistor to GND.
- The pull-down is intended to keep the backlight off while the ESP32 is booting or resetting, before firmware sets `GPIO2`.
- Firmware drives `GPIO2` HIGH for B&W Paper and Film modes.
- Firmware drives `GPIO2` LOW for Colour Paper and Invalid modes.

### Stage 6 backlight acceptance test

The provisional Case (a) wiring is confirmed only if all of the following occur:

1. Selector centred before power-up: panel remains physically dark.
2. Selector in B&W Paper position: backlight lights fully.
3. Selector in Film position: backlight remains lit.
4. Selector returned to centre: backlight goes physically dark again.

If the backlight remains on in Colour Paper mode, is only faint in B&W/Film mode, flickers, or behaves in reverse, stop after Stage 6 and inspect the PCB area around header pin 8, any onboard transistor marked `Q1`, `J3Y`, or similar, and any solder jumper near the `LED` connection. Do not move directly to the external backlight-transistor circuit until that inspection is complete.

### If external backlight switching becomes necessary

Only use this alternative if Stage 6 proves the `LED` pin is a bare backlight power connection rather than a logic input:

```text
TFT LED pin ── 2N2222 collector
                 2N2222 emitter ── GND rail
GPIO2 ── 1 kΩ ── 2N2222 base
                   │
                   └── 10 kΩ ── GND rail
```

In that arrangement, the TFT `LED` pin is fed through the transistor circuit according to the module’s actual backlight-power requirement. Do not use this version unless the module inspection supports it. A logic-level N-channel MOSFET is preferable for sustained backlight current if one is available.

## 3.4 Shared SPI MISO bench note

Some ST7796U modules do not properly release `SDO(MISO)` when `LCD_CS` is HIGH. That can prevent microSD communication.

Stage 6 starts with `SDO(MISO)` connected to `GPIO13`.

If Stage 6 produces a working display but Stage 7 cannot mount the microSD card:

1. Disconnect USB.
2. Remove only the TFT `SDO(MISO)` wire from `GPIO13`.
3. Leave the SD slot’s shared SPI path in place through the TFT header wiring — the SD card still uses the common SPI bus and its own `SD_CS`.
4. Re-test microSD mounting.

The display is used write-only in this project, so display MISO is not required for normal operation.

## 3.5 Display-driver note

The Wokwi firmware uses the Adafruit ILI9341 library as the simulator display driver. The physical Hosyond module uses an ST7796U controller.

Power, reset, chip-select, backlight, mode blanking, and basic display activity can therefore be checked during Stage 6. If the physical panel produces a displaced, truncated, incorrectly sized, or garbled image while power and backlight behaviour are correct, do not repeatedly change wiring to chase the image. Record the result and treat ST7796U driver integration as a separate firmware task.

---

# 4. Rotary encoders

## 4.1 Encoder power

Power both KY-040 modules from the **3.3 V rail**.

Never connect KY-040 `VCC` to 5 V.

## 4.2 Encoder wiring

| KY-040 signal | Left encoder | Right encoder |
|---|---|---|
| `CLK` | `GPIO16` | `GPIO21` |
| `DT` | `GPIO17` | `GPIO39` |
| `SW` | `GPIO18` | `GPIO40` |
| `VCC` | 3.3 V rail | 3.3 V rail |
| `GND` | GND rail | GND rail |

Before wiring either encoder:

1. Read the silkscreen printed on that exact module.
2. Identify `CLK`, `DT`, `SW`, `VCC`, and `GND` by name.
3. Do not assume both modules use the same physical pin order.
4. Wire by label, not by position.

Firmware uses internal pull-ups for encoder signal and switch pins.

## 4.3 Encoder operation

Typical behaviour depends on the active software screen. In general:

- Left encoder rotation adjusts larger values, selections, stops, or navigation.
- Right encoder rotation adjusts finer values or alternate selections.
- Left encoder push confirms, enters, or adds an item.
- Right encoder push undoes, deletes, or performs a context-specific action.
- Pressing both encoder buttons together generates MODE.
- Holding both encoder buttons for at least 1.2 seconds generates long MODE where supported.
- Holding the right encoder button alone can cycle contrast grade in supported calculator screens.

---

# 5. Buttons and mode selector

## 5.1 START/STOP button

| Button terminal | Connection |
|---|---|
| One terminal | `GPIO41` |
| Other terminal | GND rail |

The button is momentary and normally open.

If using a small breadboard tactile switch:

1. Place it across the centre ravine.
2. Confirm with a multimeter that the two wired sides are open when released.
3. Confirm they become continuous when pressed.
4. Do not wire both legs from the same internally connected side of the switch.

There is **no physical MODE button** in this build.

`GPIO42` is retained only for the Wokwi simulation MODE button. Leave `GPIO42` unconnected on the physical build.

On physical hardware:

- Short dual-encoder press = MODE
- Long dual-encoder press = long MODE where the firmware supports it

## 5.2 DPDT ON-OFF-ON mode selector

The mode selector is a six-terminal DPDT ON-OFF-ON switch.

It contains two independent poles. Each pole has:

- One common terminal, `C`
- Two outer terminals, `A` and `B`

Both ESP32 inputs use `INPUT_PULLUP`.

### Fail-safe truth table

| Switch position | `GPIO47` SW1 | `GPIO15` SW2 | Operating mode | Display and LEDs |
|---|---:|---:|---|---|
| ON position A | LOW | HIGH | B&W Paper | On; red text |
| Centre OFF | HIGH | HIGH | Colour Paper | Off — fail-safe dark |
| ON position B | HIGH | LOW | Film | On |
| Fault combination | LOW | LOW | Invalid | Off — fail-safe dark |

The centre OFF position deliberately produces HIGH/HIGH and therefore Colour Paper mode. A broken wire, loose connection, or unplugged selector should fail dark rather than illuminate the display.

### Identify the switch terminals before soldering

Perform this test with the switch disconnected and no power applied.

1. Set the multimeter to continuity mode.
2. Separate the six terminals into two groups of three.
3. In each group, test continuity between terminals in all three lever positions.
4. The common terminal is the one that:
   - connects to one outer terminal in one ON position;
   - connects to the other outer terminal in the opposite ON position;
   - connects to neither outer terminal in the centre position.
5. Label the terminals with tape as `C1`, `A1`, `B1`, `C2`, `A2`, and `B2`.
6. Only solder or attach flying leads after the terminals are labelled.

### Selector wiring

| Switch terminal | Connection |
|---|---|
| Pole 1 common `C1` | `GPIO47` |
| Pole 2 common `C2` | `GPIO15` |
| Pole 1 outer A `A1` | GND rail |
| Pole 1 outer B `B1` | No connection — insulate |
| Pole 2 outer A `A2` | No connection — insulate |
| Pole 2 outer B `B2` | GND rail |

### Selector installation rules

- Cover every solder joint with heat-shrink tubing.
- Tape or heat-shrink the two unconnected outer terminals.
- Do not allow bare unused terminals to touch the breadboard, enclosure, or other wiring.
- Secure flying leads so they cannot pull loose when the switch is operated.
- If lever direction feels reversed after installation, swap the A/B outer connections in pairs or update the firmware/table deliberately. Do not casually swap `GPIO47` and `GPIO15` without updating this plan and re-testing the centre-OFF fail-safe state.

---

# 6. Buzzer circuit

## 6.1 Confirmed buzzer and required measurement

The fitted buzzer is:

- Gikfun `LYSB01GJLE5BS`
- Two-terminal passive electromagnetic buzzer
- Rated for 5 V operation
- Requires an external audio/PWM drive signal
- Marked with `+` on the front face above one terminal

Connect:

- Terminal under the `+` marking → buzzer-positive node
- Unmarked terminal → driver transistor collector node

The buzzer must not be connected directly to `GPIO1`.

Before Stage 5, measure an unpowered spare buzzer:

1. Set the multimeter to resistance mode.
2. Measure across the two buzzer terminals.
3. Record the resistance.
4. Record which terminal is marked `+`.
5. If the meter shows a very low resistance, test a second buzzer from the pack to confirm the reading.

Use the measured resistance to select the driver arrangement:

| Measured buzzer resistance | Approximate peak current at 5 V | Action |
|---:|---:|---|
| 80 Ω or more | 62 mA or less | Use 1 kΩ base resistor |
| 35–79 Ω | 63–143 mA | Use 470 Ω base resistor and monitor transistor temperature |
| Below 35 Ω | More than 143 mA | Stop; use a suitably rated logic-level MOSFET instead of relying on the 2N2222 |

Use this calculation as the design guide:

$$I_{\mathrm{peak}} \approx \frac{5.0}{R_{\mathrm{buzzer}}}$$

The actual average current will be lower because `tone()` produces a pulsed waveform and the buzzer coil is inductive.

## 6.2 Buzzer driver circuit

`GPIO1` drives only the transistor base. The buzzer receives power from the 5 V rail and is switched on its low side by the 2N2222.

```text
5 V rail ───────────────────── Buzzer [+]
                                    │
                                Buzzer coil
                                    │
Buzzer [−] ──────────────────── Collector node
                                    │
                               2N2222 collector
                                    │
GPIO1 ── 1 kΩ or 470 Ω ─────── 2N2222 base
                                    │
                              2N2222 emitter
                                    │
GND rail ───────────────────────────┘

Base ── 10 kΩ ── GND rail
```

### Flyback diode position

Fit the diode directly across the buzzer:

```text
5 V / buzzer [+] node ── cathode, banded end  |<|  anode, plain end ── collector / buzzer [−] node
```

In ordinary wiring terms:

- **Banded end, cathode:** connects to the 5 V / buzzer `+` node.
- **Plain end, anode:** connects to the buzzer `−` / transistor collector node.

Why the diode is required: the electromagnetic buzzer behaves partly like an inductor. When the transistor switches off, the buzzer tries to keep current flowing and can drive the collector node to a damaging voltage. The diode gives that current a safe path and limits the spike.

### Identify the driver transistor before insertion

Do not assume every 2N2222 package uses the same pin order. Variants such as 2N2222 and P2N2222A can differ.

Use the transistor datasheet or package markings where available. Then verify with the multimeter:

1. Set the multimeter to diode mode.
2. Test each leg against the other two.
3. The base is the leg that gives approximately 0.6–0.7 V readings to both other legs in one probe direction and open-circuit or near-open readings when reversed.
4. Identify collector and emitter from the exact package datasheet, the flat-side leg order for that variant, or an hFE test socket if available.
5. Do not rely only on a tiny voltage difference between the two base junctions to distinguish collector from emitter.
6. Label the transistor with tape: `DRIVER E-B-C`, writing the actual order for that part.

### Exact breadboard construction

Choose a clear corner of the breadboard and keep all buzzer parts together.

1. Disconnect USB.
2. Insert the driver 2N2222 so its emitter, base, and collector legs occupy three separate breadboard row groups.
3. Place a tape label beside it showing the actual `E`, `B`, and `C` rows.
4. Connect the emitter row to the GND rail with a short black jumper.
5. Connect the base row to the GND rail through a 10 kΩ resistor.
6. Connect `GPIO1` to the base row through either:
   - 1 kΩ, if the buzzer measured 80 Ω or more; or
   - 470 Ω, if the buzzer measured 35–79 Ω.
7. Connect the buzzer terminal marked `+` to the 5 V rail with a red jumper.
8. Connect the unmarked buzzer terminal to the driver collector row with a black jumper.
9. Fit the flyback diode across the buzzer:
   - banded end to the 5 V / buzzer `+` node;
   - plain end to the collector / buzzer-negative node.
10. Keep the diode body low and mechanically secure so it cannot be knocked into another row.
11. Trace the finished circuit once against the diagram in this section.
12. Confirm specifically that:
    - `GPIO1` connects only through the base resistor;
    - the emitter goes to GND;
    - the buzzer `+` goes to 5 V;
    - the diode band faces the 5 V side;
    - no transistor leg shares a row with another transistor leg.

## 6.3 Temporary transistor-as-diode bodge — bench test only

A real `1N4148` or `1N4007` is required for the finished build. If no diode is available yet, a second 2N2222 may be used temporarily as a diode for supervised bench testing only.

Wire the temporary transistor diode as follows:

```text
Spare 2N2222 emitter ─────────────────────── 5 V / buzzer [+] node

Spare 2N2222 base ──┐
                    ├── tied together ────── buzzer [−] / driver collector node
Spare 2N2222 collector ──┘
```

Before fitting it:

1. Identify its base, collector, and emitter.
2. Tie the base and collector together with a short jumper.
3. Set the multimeter to diode mode.
4. Place the red probe on the tied base/collector.
5. Place the black probe on the emitter.
6. Confirm a reading of approximately 0.6–0.7 V.
7. Reverse the probes and confirm open-circuit or near-open-circuit.
8. Label the part: `TEMP DIODE — REPLACE`.

### Temporary-diode restrictions

- Supervised, short-duration bench tests only.
- Never leave the powered breadboard unattended with the bodge fitted.
- Check the temperature of both transistors after several buzzer tests.
- Slight warmth may occur; painful heat means disconnect USB and stop.
- Replace it with a real diode before:
  - final build acceptance;
  - enclosure fitting;
  - unattended operation;
  - photographic fog testing;
  - declaring the physical build complete.

## 6.4 Buzzer stage test

After wiring Stage 5:

1. Set the physical selector to B&W Paper before applying power.
2. Connect USB.
3. Set a TIME exposure of approximately 3 seconds.
4. Press START/STOP.
5. Confirm:
   - short start beep;
   - countdown beeps near completion;
   - longer completion beep.
6. Repeat the test three times.
7. Confirm the ESP32 does not reset when the buzzer sounds.
8. Set the selector to the centre Colour Paper position.
9. Confirm the buzzer remains silent and the display/LEDs are dark.
10. Disconnect USB.
11. Check both transistors for excessive heat.

### If there is no sound

Disconnect USB and check in this order:

1. Buzzer `+` terminal connected to 5 V.
2. Unmarked buzzer terminal connected to the driver collector.
3. `GPIO1` connected to the correct ESP32 row.
4. Base resistor connected between `GPIO1` and the base row.
5. Emitter connected to GND.
6. 10 kΩ pull-down present between base and GND.
7. Driver transistor leg identification.
8. Flyback diode or temporary transistor-diode orientation.

Do not reverse the diode while power is connected.

### If the buzzer sounds continuously

Disconnect USB and check:

- collector and emitter have not been swapped;
- the 10 kΩ base pull-down is fitted;
- `GPIO1` is not shorted to 5 V or 3.3 V;
- the temporary transistor diode has not been wired directly across the supply rails.

---

# 7. Status and countdown LEDs

## 7.1 LED pin allocation

These pins avoid the N16R8 octal PSRAM pins and onboard RGB LED pins used by some ESP32-S3 boards.

| LED | ESP32 pin | Resistor | Meaning |
|---|---|---:|---|
| RUN | `GPIO4` | 220–330 Ω | Ready/running status |
| Countdown 3 | `GPIO5` | 220–330 Ω | Approximately final 3 seconds |
| Countdown 2 | `GPIO6` | 220–330 Ω | Approximately final 2 seconds |
| Countdown 1 | `GPIO7` | 220–330 Ω | Approximately final 1 second |

## 7.2 LED identification

- Long leg = anode, `+`
- Short leg = cathode, `−`
- Flat side of the LED body = cathode side

If uncertain, use diode mode:

- Red probe on the anode and black probe on the cathode should faintly light the LED or produce a diode reading.
- Reversed probes should not light it.

## 7.3 Wiring each LED

Repeat this exact arrangement four times:

```text
ESP32 GPIO ── short jumper ── resistor ── LED anode [+]
                                             LED cathode [−] ── GND rail
```

Step by step:

1. Disconnect USB.
2. Run a short jumper from the ESP32 GPIO row to a spare breadboard row. Call this row A.
3. Connect a 220 Ω or 330 Ω resistor from row A to another spare row. Call this row B.
4. Insert the LED anode, the long leg, into row B.
5. Insert the LED cathode, the short/flat-side leg, into a separate row C.
6. Connect row C to the GND rail with a black jumper.
7. Label the group `RUN`, `3`, `2`, or `1`.
8. Repeat for the remaining LEDs.

Keep all four LED groups in one tidy block. Do not place different LED legs in the same five-hole breadboard group unless they are intended to be connected.

---

# 8. Complete build sequence

## Stage 0 — Preparation, no power

1. Read the whole plan once before wiring.
2. Confirm the ESP32 board is an ESP32-S3-DevKitC-1 **N16R8**.
3. Run the breadboard rail-continuity checks in §2.2.
4. Label the 5 V, 3.3 V, and GND rails.
5. Identify and label the driver 2N2222 legs.
6. Identify LED anodes and cathodes.
7. Identify the DPDT selector commons and label all six terminals.
8. Measure the spare buzzer resistance and record it.
9. Record which buzzer terminal is marked `+`.
10. Inspect the TFT header labels and confirm they match §3.2.
11. Photograph the labelled parts before assembly.

Do not proceed if:

- the selector centre position cannot be identified;
- a transistor’s legs cannot be identified with reasonable confidence;
- the breadboard rail arrangement is unclear;
- the TFT header labels do not match the table.

## Stage 1 — ESP32 and power rails only

1. Disconnect USB.
2. Seat the ESP32 across the breadboard centre ravine near the left end.
3. Confirm the `COM` USB-C port remains accessible.
4. Write down the breadboard row for every ESP32 pin used by the project.
5. Connect one ESP32 `GND` pin to the GND rail.
6. Connect the ESP32 `5V` pin to the 5 V rail.
7. Connect the ESP32 `3V3` pin to the 3.3 V rail.
8. Link the separated GND rail sections if required.
9. Fit the 100 nF capacitor across the 3.3 V and GND rails near the future encoder supply area.
10. With USB still disconnected, check:
    - no continuity between 5 V and GND;
    - no continuity between 3.3 V and GND;
    - no continuity between 5 V and 3.3 V.
11. Connect USB to the `COM` port.
12. Open the serial monitor at 115200 baud.
13. Confirm the firmware starts and prints its version and mode information.
14. Missing recipe or darkroom setup messages are expected at this stage.
15. Disconnect USB.

### Stage 1 pass condition

The ESP32 starts reliably, does not reset repeatedly, and no rail-to-rail short exists.

## Stage 2 — Encoders and START/STOP button

1. Disconnect USB.
2. Read the silkscreen on the left KY-040.
3. Wire the left encoder according to §4.2.
4. Read the silkscreen on the right KY-040.
5. Wire the right encoder according to §4.2.
6. Wire the START/STOP button between `GPIO41` and GND.
7. Confirm neither encoder `VCC` is connected to 5 V.
8. Connect USB.
9. Rotate the left encoder in both directions and observe the serial/display response.
10. Rotate the right encoder in both directions and observe the response.
11. Press each encoder button separately and confirm the expected action.
12. Press START/STOP and confirm timer start/pause behaviour.
13. Press both encoder buttons together briefly and confirm the software mode changes.
14. Disconnect USB.

### Stage 2 pass conditions

- Each encoder changes values in the expected direction.
- Each detent produces a sensible single adjustment.
- Both encoder pushbuttons work.
- START/STOP works.
- Dual-encoder press produces MODE.

If rotation is reversed, record it and check whether `CLK` and `DT` have been transposed. Do not fit encoder filter capacitors yet.

## Stage 3 — Mode selector

1. Disconnect USB.
2. Confirm all six selector terminals are labelled.
3. Connect `C1` to `GPIO47`.
4. Connect `C2` to `GPIO15`.
5. Connect `A1` to GND.
6. Connect `B2` to GND.
7. Leave `B1` and `A2` unconnected.
8. Insulate `B1` and `A2`.
9. Insulate every solder joint.
10. Confirm no bare selector terminal can touch another terminal or wire.
11. Set the selector to centre OFF.
12. Connect USB.
13. Confirm the serial monitor reports Colour Paper.
14. Confirm the display stays dark and the LEDs stay off once they are fitted later.
15. Move the selector to position A.
16. Confirm B&W Paper is reported.
17. Move the selector through centre to position B.
18. Confirm Film is reported.
19. Return the selector to centre.
20. Confirm Colour Paper is reported again.
21. Disconnect USB.

### Stage 3 pass conditions

- Position A = B&W Paper.
- Centre = Colour Paper.
- Position B = Film.
- Centre is tested both before and after the other positions.

Do not proceed to rely on the selector if centre does not produce Colour Paper mode.

## Stage 4 — LEDs

1. Disconnect USB.
2. Wire the RUN LED to `GPIO4` using §7.3.
3. Wire countdown LED 3 to `GPIO5`.
4. Wire countdown LED 2 to `GPIO6`.
5. Wire countdown LED 1 to `GPIO7`.
6. Label each LED group.
7. Set the selector to B&W Paper.
8. Connect USB.
9. Confirm RUN behaves as ready/running status.
10. Start a short exposure of approximately 5 seconds.
11. Confirm the countdown LEDs operate during the final seconds.
12. Move the selector to centre.
13. Confirm all four external LEDs turn off.
14. Move the selector to Film.
15. Confirm the permitted status LEDs operate again.
16. Disconnect USB.

### Stage 4 pass conditions

- Each LED is connected to its correct GPIO.
- LEDs are off in Colour Paper and Invalid modes.
- Countdown LEDs operate in the correct order.

If one LED is lit at full brightness immediately and never changes, disconnect USB and check for its cathode or anode being accidentally connected to a power rail.

## Stage 5 — Buzzer

1. Disconnect USB.
2. Confirm the measured buzzer resistance has been recorded.
3. Select the correct base resistor:
   - 1 kΩ for 80 Ω or more;
   - 470 Ω for 35–79 Ω;
   - stop for a MOSFET design if below 35 Ω.
4. Insert the labelled driver 2N2222.
5. Connect its emitter to GND.
6. Connect a 10 kΩ resistor from base to GND.
7. Connect `GPIO1` to the base through the selected base resistor.
8. Connect the buzzer `+` terminal to 5 V.
9. Connect the unmarked buzzer terminal to the driver collector.
10. Fit the real flyback diode, or label and fit the temporary transistor diode under §6.3.
11. Recheck the complete buzzer circuit against §6.2.
12. Set the selector to B&W Paper.
13. Connect USB.
14. Run the buzzer test in §6.4.
15. Disconnect USB.
16. Check the temperature of the driver transistor and temporary diode transistor if fitted.
17. Photograph the completed buzzer circuit.

### Stage 5 pass conditions

- Short start beep is heard.
- Countdown beeps are heard.
- Completion beep is heard.
- The buzzer is silent in Colour Paper mode.
- The ESP32 does not reset when the buzzer sounds.
- Neither transistor becomes painfully hot.

**Do not proceed to Stage 6 until Stage 5 passes or the buzzer fault has been identified and corrected.**

---

## Requirements to move from Stage 5 to Stage 6

Complete this transition gate exactly in order:

1. **Disconnect USB.**
2. Confirm the Stage 5 test passed three consecutive short exposures.
3. Confirm the ESP32 did not reset during any buzzer test.
4. Confirm the driver transistor is not painfully hot.
5. If using the temporary transistor diode, confirm its tape label says `TEMP DIODE — REPLACE`.
6. Photograph the buzzer area from directly above.
7. Confirm the tape labels for `GPIO1`, `5V`, `GND`, and the driver transistor remain visible.
8. With USB still disconnected and the multimeter in continuity mode, confirm:
   - no beep between 5 V and GND;
   - no beep between 3.3 V and GND;
   - no beep between 5 V and 3.3 V.
9. Leave every buzzer wire and component undisturbed.
10. Clear a working area to the right of the breadboard for the TFT.
11. Confirm the mode selector is in its **centre OFF / Colour Paper** position.
12. Only then begin Stage 6 wiring.

The centre selector position is mandatory for the first TFT power-up so that an incorrectly wired backlight or display does not produce an uncontrolled bright power-on state.

---

## Stage 6 — TFT display

1. Keep USB disconnected.
2. Confirm the Stage 5-to-Stage 6 transition gate is complete.
3. Place the TFT face-up to the right of the breadboard.
4. Position it so the header labels are readable.
5. Use male-to-female dupont leads for the TFT header.
6. Wire by printed label, not by counting pins.
7. Connect TFT `GND` to the GND rail first.
8. Connect `LCD_CS` to `GPIO10`.
9. Connect `LCD_RST` to `GPIO8`.
10. Connect `LCD_RS` to `GPIO9`.
11. Connect `SDI(MOSI)` to `GPIO11`.
12. Connect `SCK` to `GPIO12`.
13. Connect `SDO(MISO)` to `GPIO13`.
14. Connect `SD_CS` to `GPIO14`.
15. Leave these pins completely unconnected:
    - `CTP_SCL`
    - `CTP_RST`
    - `CTP_SDA`
    - `CTP_INT`
16. Tape over any exposed unused dupont ends.
17. Connect `GPIO2` through a 1 kΩ resistor to TFT `LED`.
18. Connect a 10 kΩ resistor from the `GPIO2` side of the 1 kΩ resistor to GND.
19. Fit a 100 nF `104` capacitor across the TFT supply connections:
    - one leg in the 5 V supply path row;
    - one leg in the GND row;
    - as close to the TFT wiring as practical.
20. Connect TFT `VCC` to the 5 V rail **last**.
21. Confirm the TFT `VCC` wire is not on the 3.3 V rail.
22. Confirm `LCD_CS` and `SD_CS` have not been swapped.
23. Confirm `LCD_RST` is on `GPIO8`.
24. Confirm every dupont connector is fully seated.
25. Confirm no adjacent TFT header pins are bridged by a misplaced connector.
26. With power still off, confirm no continuity beep between:
    - 5 V and GND;
    - 3.3 V and GND;
    - 5 V and 3.3 V.
27. Confirm the mode selector remains centred.

### First TFT power-up

1. Connect USB while the selector remains centred.
2. Confirm the serial monitor starts normally.
3. Confirm the TFT remains physically dark.
4. Move the selector to B&W Paper.
5. Confirm the backlight lights.
6. Observe whether a recognisable interface appears.
7. Move the selector to Film.
8. Confirm the backlight remains lit and the display changes appropriately if the driver supports it.
9. Return the selector to centre.
10. Confirm the backlight goes physically dark.
11. Disconnect USB.

### Stage 6 pass conditions

For power and safety validation:

- No bright display while the selector is centred at power-up.
- Backlight lights in B&W Paper mode.
- Backlight lights in Film mode.
- Backlight goes physically dark when returned to centre.
- ESP32 does not reset when the display lights.
- No component becomes hot.

The full rendered image also depends on ST7796U driver support. If power and backlight behaviour pass but the image is garbled, displaced, truncated, or limited to the wrong resolution, record that result and stop changing display wiring. That is a firmware-driver issue to resolve separately.

### If the display remains blank in B&W and Film modes

Disconnect USB and check:

1. TFT `VCC` on 5 V.
2. TFT `GND` on GND.
3. `LCD_RST` on `GPIO8`.
4. `LCD_CS` on `GPIO10`.
5. `LCD_RS` on `GPIO9`.
6. `SDI(MOSI)` on `GPIO11`.
7. `SCK` on `GPIO12`.
8. Backlight wiring in §3.3.
9. Whether the serial monitor shows normal firmware operation.

### If the backlight stays on in Colour Paper mode

1. Return the selector to centre.
2. Disconnect USB.
3. Confirm `GPIO2` is actually connected through the 1 kΩ resistor to TFT `LED`.
4. Confirm the 10 kΩ resistor connects `GPIO2` to GND.
5. Photograph the TFT PCB around the `LED` header pin at close range.
6. Look for markings such as `Q1`, `J3Y`, `S8050`, or a solder jumper.
7. Do not fit the external backlight transistor until the PCB arrangement has been reviewed.

## Stage 7 — microSD files

1. Disconnect USB.
2. Format the microSD card as FAT32 if it is not already formatted correctly.
3. Copy these files to the **root** of the card:
   - `recipes.json`
   - `darkroom_setup.json`
4. Do not place them inside a folder.
5. Safely eject the card from the computer.
6. Insert the card fully into the TFT module’s microSD slot.
7. Set the selector to B&W Paper or Film.
8. Connect USB.
9. Confirm the serial monitor reports:
   - microSD mounted;
   - number of film recipes loaded;
   - darkroom setup ready, if the file is valid.
10. Move the selector to Film.
11. Confirm the film workflow appears and the expected default recipe is selected.
12. Move the selector to B&W Paper.
13. Confirm the darkroom setup status in the calculator/configuration screens.
14. Disconnect USB.

### If microSD does not mount

Check:

1. Files are in the card root.
2. Filenames are exactly `recipes.json` and `darkroom_setup.json`.
3. Card is FAT32.
4. Card is fully inserted.
5. `SD_CS` is connected to `GPIO14`.
6. Shared SPI pins are correct.
7. If the display works but SD still fails, apply the MISO bench note in §3.4.

## Stage 8 — Complete system test

1. Disconnect USB.
2. Photograph the whole breadboard from directly above.
3. Photograph the TFT wiring, buzzer area, selector wiring, and LED block separately.
4. Confirm every wire is fully seated.
5. Confirm no bare unused selector terminal can touch another conductor.
6. Confirm the temporary buzzer diode, if fitted, is still clearly labelled.
7. Set the selector to centre.
8. Connect USB.
9. Work through the final checklist in §9 from beginning to end.
10. Leave the system running for at least five minutes.
11. Confirm no component becomes hot and the ESP32 does not reset.
12. Disconnect USB.
13. Record any faults, reversed controls, or unexpected behaviour before changing anything.

---

# 9. Final acceptance checklist

Every item must pass before photographic paper is used near the device.

## Power and safety

- [ ] ESP32 starts from the `COM` USB-C connection.
- [ ] No rail-to-rail shorts.
- [ ] No component becomes painfully hot after five minutes.
- [ ] ESP32 does not reset when the buzzer sounds.
- [ ] ESP32 does not reset when the TFT backlight turns on.
- [ ] Selector centre produces Colour Paper mode.
- [ ] TFT is physically dark in Colour Paper mode.
- [ ] All external LEDs are off in Colour Paper mode.
- [ ] Invalid selector behaviour is dark if safely tested.

## Display and modes

- [ ] B&W Paper mode lights the display.
- [ ] Film mode lights the display.
- [ ] Returning to centre turns the backlight physically off.
- [ ] Serial monitor reports each selector mode correctly.
- [ ] Display behaviour is recorded, including any ST7796U driver limitation.

## Controls

- [ ] Left encoder rotates in the expected direction.
- [ ] Right encoder rotates in the expected direction.
- [ ] One detent gives one sensible adjustment.
- [ ] Left encoder push works.
- [ ] Right encoder push works.
- [ ] Both encoder pushes together produce MODE.
- [ ] Long dual press produces long MODE where supported.
- [ ] START/STOP starts the timer.
- [ ] START/STOP pauses the timer.
- [ ] START/STOP resumes without obviously losing or gaining time.

## LEDs and buzzer

- [ ] RUN LED works on `GPIO4`.
- [ ] Countdown LED 3 works on `GPIO5`.
- [ ] Countdown LED 2 works on `GPIO6`.
- [ ] Countdown LED 1 works on `GPIO7`.
- [ ] Countdown LEDs operate in the correct sequence.
- [ ] Buzzer produces the start beep.
- [ ] Buzzer produces countdown beeps.
- [ ] Buzzer produces the completion beep.
- [ ] Buzzer is silent in Colour Paper mode.
- [ ] Temporary transistor diode has been replaced with a real diode before final acceptance.

## Film and configuration data

- [ ] microSD mounts.
- [ ] `recipes.json` loads.
- [ ] Expected number of recipes is reported.
- [ ] `darkroom_setup.json` loads.
- [ ] Film workflow selects the expected default recipe.
- [ ] Temperature selection works through 18–27 °C.
- [ ] Developer, stop, fixer, and wash stages appear in the correct order.

## Photographic safety test

Do not perform this test until display blanking passes electrically.

- [ ] With the selector centred, expose a fog-test sheet under the intended darkroom conditions for at least 10 minutes and process it.
- [ ] Confirm the sheet shows no additional fog attributable to the device.
- [ ] Repeat the appropriate B&W paper test with the display in B&W Paper mode and the intended red safelight arrangement.
- [ ] Do not assume software screen blanking alone is sufficient; the backlight must be physically off for Colour Paper mode.

---

# 10. Troubleshooting

| Symptom | First checks |
|---|---|
| Nothing happens when USB is connected | Correct `COM` port used; USB cable carries power/data; rail short; 5 V and GND jumpers correct |
| ESP32 repeatedly resets | Rail short; TFT on wrong rail; buzzer current too high; inadequate USB supply; loose GND |
| Serial works but display is dark in B&W mode | TFT `VCC`, `GND`, `LCD_RST`, `LCD_CS`, backlight circuit |
| Display is white or washed out | Backlight arrangement; TFT supply; reset line; driver compatibility |
| Display image is garbled or wrong size | Do not rewire repeatedly — check ST7796U driver support after confirming power/backlight |
| Backlight stays on in Colour mode | `GPIO2` to `LED` path, 10 kΩ pull-down, onboard transistor/jumper arrangement |
| microSD does not mount | Card format, root filenames, `SD_CS`, shared SPI wiring, TFT MISO bench note |
| Encoder changes too many steps | Crossed or loose `CLK`/`DT`, poor dupont connection, incorrect module pin order |
| Encoder direction is reversed | `CLK` and `DT` likely transposed for that module |
| Encoder push works but rotation does not | `SW` is wired, but `CLK`/`DT` may be wrong or loose |
| Dual press does not produce MODE | Both encoder `SW` connections, `GPIO18`, `GPIO40`, simultaneous press timing |
| START/STOP does nothing | Button internal terminal pairing, `GPIO41`, GND connection |
| Centre selector lights the display | Selector commons misidentified or A/B wiring incorrect; disconnect and repeat §5.2 tests |
| One LED is always on | LED leg in a power rail row, cathode/anode error, GPIO row mistake |
| No LED works | Common GND missing, all cathodes incorrectly oriented, GPIO rows misidentified |
| Buzzer silent | Buzzer polarity, driver transistor legs, base resistor, emitter to GND, `GPIO1` row |
| Buzzer sounds continuously | Base pull-down missing, transistor legs swapped, `GPIO1` shorted |
| Buzzer works but ESP32 resets | Buzzer resistance too low, supply inadequate, wiring short, driver transistor saturation |
| Transistor becomes hot | Disconnect immediately; recheck transistor pinout, buzzer resistance, diode orientation, and shorts |

---

# 11. Build record

Complete this section as the build progresses.

```text
Build date:

ESP32 board marking:

Breadboard rail arrangement confirmed:
[ ] Left red = 5 V
[ ] Right red or bottom red = 3.3 V
[ ] GND rails linked and labelled

Buzzer:
Part: Gikfun LYSB01GJLE5BS
Measured resistance:
Positive terminal identified:
Base resistor fitted:
Flyback diode fitted:
[ ] Real diode
[ ] Temporary transistor diode — replacement required

TFT:
Part: Hosyond 741421390461
VCC rail used: 5 V
Backlight test:
[ ] Dark at centre before first full power-up
[ ] Lit in B&W Paper
[ ] Lit in Film
[ ] Dark again at centre

Selector:
[ ] C1 identified
[ ] C2 identified
[ ] Position A tested
[ ] Centre tested
[ ] Position B tested

Stage results:
Stage 0:
Stage 1:
Stage 2:
Stage 3:
Stage 4:
Stage 5:
Stage 6:
Stage 7:
Stage 8:

Faults found and corrections made:

Photographic fog-test result:

Final diode replacement completed:
[ ] Yes
[ ] No — build not finally accepted
```

---

**End of Darkroom Companion — Physical Build Plan (v3).**
