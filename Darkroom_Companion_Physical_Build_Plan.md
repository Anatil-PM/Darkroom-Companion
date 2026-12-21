# Darkroom Companion --- Physical Build Plan

**Document status:** Preliminary wiring plan\
**Target hardware:** ESP32-S3 development board, 3.5-inch ST7796U
480×320 TFT with microSD, two KY-040 rotary encoders, DPDT ON-OFF-ON
mode selector, LEDs and passive buzzer.

> **Important:** This is a planning document, not yet a final power-on
> wiring authority. Confirm the exact ESP32-S3 board/module, TFT supply
> and backlight requirements, and transistor pinout before applying
> power. GPIO availability can vary with ESP32-S3 module memory
> configuration and development-board design.

------------------------------------------------------------------------

## 1. Power architecture

The proposed arrangement uses one regulated **5V USB-C power supply**,
connected to the ESP32-S3 board's **COM** USB-C port.

-   **COM:** USB-to-serial interface, used for programming and serial
    monitoring.
-   **USB:** Native USB/OTG interface; leave free for now.
-   The TFT receives power through its 14-pin header, not USB-C.

### Proposed power distribution

  -----------------------------------------------------------------------
  ESP32-S3 connection     Destination             Notes
  ----------------------- ----------------------- -----------------------
  5V                      TFT VCC                 Only after confirming
                                                  the TFT VCC
                                                  specification accepts
                                                  5V

  GND                     TFT GND                 Common ground

  3.3V                    Both encoder VCC pins   Do not power KY-040
                                                  modules from 5V

  GND                     All peripheral grounds  All grounds must be
                                                  common

  5V                      Buzzer positive         Buzzer switched by NPN
                                                  transistor
  -----------------------------------------------------------------------

The display is specified as approximately **0.5W at 5V**, equivalent to
approximately **100mA**. The complete system will draw more, so a 5V, 2A
supply is the proposed prototype supply.

**Power-safety note:** Do not connect an additional external 5V supply
to the ESP32 5V pin while USB is powering the board unless the power
arrangement has been designed to prevent backfeeding. Confirm the
board's power-path behaviour before connecting peripherals.

### Capacitors

The ceramic capacitor kit includes the following useful values:

  Marking     Capacitance Proposed use
  --------- ------------- ----------------------------------
  `104`             100nF Primary local ceramic decoupling
  `105`               1µF Optional local decoupling
  `225`             2.2µF Optional local decoupling
  `106`              10µF Optional local supply smoothing
  `103`              10nF Possible future signal filtering
  `473`              47nF Not needed initially
  `472`             4.7nF Not needed initially
  `102`               1nF Not needed initially
  `470`              47pF Not needed

Initial proposal:

-   One 100nF ceramic capacitor across TFT VCC and GND, close to the
    display power connections.
-   One 100nF ceramic capacitor across 3.3V and GND near the encoder
    supply connections.
-   Ceramic capacitors are non-polarised.
-   The four proposed encoder signal capacitors are **not** to be fitted
    initially. Test encoder behaviour first; excessive capacitance can
    impair fast rotation.
-   A larger 100--470µF electrolytic bulk capacitor was discussed but is
    not included in the ceramic kit. It is optional pending
    supply-stability testing. If used, observe polarity.

------------------------------------------------------------------------

## 2. TFT display and microSD

The display is a 3.5-inch **ST7796U, 480×320**, with an onboard microSD
slot and capacitive touch. Its 14-pin header is labelled as follows:

    TFT header pin Label             Proposed ESP32-S3 connection Function
  ---------------- --------- ------------------------------------ ---------------------
                 1 VCC         5V, subject to manual confirmation Display power
                 2 GND                                        GND Ground
                 3 LCD_CS                                  GPIO10 TFT chip select
                 4 LCD_RST                    GPIO8 (provisional) TFT reset
                 5 LCD_RS                                   GPIO9 Data/command
                 6 MOSI                                    GPIO11 SPI data
                 7 SCK                                     GPIO12 SPI clock
                 8 LED                                        TBD Backlight control
                 9 MISO                                    GPIO13 SPI data return
                10 CTP_SCL                          Not connected Touch I²C clock
                11 CTP_RST                          Not connected Touch reset
                12 CTP_SDA                          Not connected Touch I²C data
                13 CTP_INT                          Not connected Touch interrupt
                14 SD_CS                                   GPIO14 microSD chip select

The TFT and microSD share the SPI bus:

-   MOSI: GPIO11
-   MISO: GPIO13
-   SCK: GPIO12

They use separate chip-select signals:

-   TFT CS: GPIO10
-   SD CS: GPIO14

The four capacitive-touch connections can remain unconnected because the
current interface uses physical encoders and buttons.

### Backlight and reset cautions

-   **LCD_RST / GPIO8** is a proposed assignment for the previously
    unassigned TFT reset signal. Confirm it against the final pin map
    and firmware before wiring.
-   **LED/backlight pin:** do not connect it to 5V or an ESP32 GPIO
    until the TFT manual confirms its electrical requirements and
    whether it supports direct or PWM control.
-   Software-controlled backlight shutdown is important for the darkroom
    B&W paper mode.
-   The product description mentions onboard level conversion compatible
    with 3.3V and 5V MCUs. The ESP32-S3 will use 3.3V logic. Level
    conversion does not, by itself, establish the board's supply-voltage
    requirements.

------------------------------------------------------------------------

## 3. Rotary encoders

Two KY-040 rotary encoder modules are used. Power both from **3.3V**.

  Encoder connection     ESP32-S3 GPIO
  -------------------- ---------------
  Left CLK                          16
  Left DT                           17
  Left SW                           18
  Right CLK                         21
  Right DT                          39
  Right SW                          40
  Both VCC                        3.3V
  Both GND                         GND

The encoder push switches connect their SW signal to ground when
pressed. Firmware uses pull-ups.

### Optional encoder capacitors

If testing shows noisy counts or contact bounce, the proposed filtering
is one 100nF capacitor from each signal to ground:

  Capacitor   Between
  ----------- ----------------------------
  1           GPIO16 (left CLK) and GND
  2           GPIO17 (left DT) and GND
  3           GPIO21 (right CLK) and GND
  4           GPIO39 (right DT) and GND

Do not fit these initially. Test first; excessive filtering can make
fast rotation unreliable.

------------------------------------------------------------------------

## 4. Buttons

  Control          ESP32-S3 GPIO Other connection
  -------------- --------------- -----------------------
  Start button                41 Other terminal to GND

The separate physical mode button is **omitted**. Its function is
invoked by pressing both rotary encoders simultaneously, as in the
intended physical design.

The encoder push buttons remain on GPIO18 and GPIO40.

------------------------------------------------------------------------

## 5. Three-position DPDT mode selector

The selector is an **ON-OFF-ON DPDT** switch with six terminals: two
independent poles, each with one common terminal and two switched
contacts.

The two ESP32 inputs use internal pull-ups.

### Intended electrical states

  Switch position   GPIO47   GPIO48   Mode
  ----------------- -------- -------- --------------
  ON position A     LOW      HIGH     B&W paper
  Centre OFF        HIGH     HIGH     Film
  ON position B     HIGH     LOW      Colour paper

### Proposed connections

Identify the common and outer terminals with a multimeter continuity
test before wiring. The physical terminal layout must not be assumed
from the switch's appearance.

  Switch terminal               Connection
  ----------------------------- ---------------
  Pole 1 common (C1)            GPIO47
  Pole 2 common (C2)            GPIO48
  Pole 1 outer contact A (A1)   GND
  Pole 1 outer contact B (B1)   No connection
  Pole 2 outer contact A (A2)   No connection
  Pole 2 outer contact B (B2)   GND

This produces the three states above, provided the terminal pairs are
identified correctly. If the physical lever direction is reversed, swap
the firmware mode mapping or the relevant outer-contact assignments.

The switch is passive and requires no supply voltage.

------------------------------------------------------------------------

## 6. LEDs

The existing firmware pin assignments are provisional:

  LED             Proposed ESP32-S3 GPIO
  ------------- ------------------------
  RUN                                 35
  Countdown 1                         36
  Countdown 2                         37
  Countdown 3                         38

Each LED needs its **own** current-limiting resistor, initially
220--330Ω:

``` text
ESP32 GPIO → 220–330Ω resistor → LED anode (+)
LED cathode (−) → GND
```

The resistor can be placed on either side of the LED as long as it is in
series.

**GPIO availability must be checked before wiring.** ESP32-S3 module
variants using octal PSRAM may use some pins in the GPIO35--37 range.
Development boards may also use GPIOs for onboard indicators. Confirm
the exact module and board schematic, then revise the firmware pin map
if necessary.

------------------------------------------------------------------------

## 7. Passive buzzer and NPN transistor

Use an NPN transistor such as the available **2N2222**, provided its
current rating is suitable for the buzzer.

Proposed components:

-   1 × 2N2222 NPN transistor
-   1 × 1kΩ base resistor
-   1 × 10kΩ base-to-ground resistor (recommended)
-   1 × passive buzzer

Connections:

  Component            Connection
  -------------------- -----------------------------------------
  Buzzer positive      5V
  Buzzer negative      Transistor collector
  Transistor emitter   GND
  ESP32 GPIO1          Through 1kΩ resistor to transistor base
  Transistor base      Through 10kΩ resistor to GND

Conceptual circuit:

``` text
GPIO1 ── 1kΩ ── Base (2N2222)
                    |
                  10kΩ
                    |
                   GND

5V ─────────── Buzzer (+)
               Buzzer (−) ── Collector
                              Emitter ── GND
```

Check the exact transistor package pinout before connecting it.
Different 2N2222 variants and packages can have different lead
arrangements.

A flyback diode is not normally needed for a piezo buzzer. If the buzzer
is electromagnetic, check its type and requirements before wiring.

The firmware continues to generate tones using GPIO1.

------------------------------------------------------------------------

## 8. Provisional GPIO allocation

This combines the current firmware pin assignments with the proposed TFT
reset assignment and removal of the separate mode button.

  Function                 GPIO Status
  ---------------------- ------ ------------------------------------------
  TFT CS                     10 Existing assignment
  TFT DC / RS                 9 Existing assignment
  TFT MOSI                   11 Existing assignment
  TFT SCK                    12 Existing assignment
  TFT MISO                   13 Existing assignment
  microSD CS                 14 Existing assignment
  TFT RESET                   8 Proposed; firmware confirmation required
  TFT backlight             TBD Await TFT manual
  Left encoder CLK           16 Existing assignment
  Left encoder DT            17 Existing assignment
  Left encoder SW            18 Existing assignment
  Right encoder CLK          21 Existing assignment
  Right encoder DT           39 Existing assignment
  Right encoder SW           40 Existing assignment
  Start button               41 Existing assignment
  RUN LED                    35 Verify module/board availability
  Countdown LED 1            36 Verify module/board availability
  Countdown LED 2            37 Verify module/board availability
  Countdown LED 3            38 Verify module/board availability
  Buzzer                      1 Existing assignment; transistor driver
  Mode selector 1            47 Verify board/onboard RGB LED use
  Mode selector 2            48 Verify board/module availability
  Separate mode button      --- Removed; simultaneous encoder press

GPIO42 is freed by removing the separate mode button.

**Do not treat this table as a frozen pin map yet.** In particular,
verify GPIO35--38 and GPIO47--48 against the exact ESP32-S3 module and
board schematic. Update firmware and this document together if any pins
must move.

------------------------------------------------------------------------

## 9. Assembly and test sequence

Build and test in stages. Disconnect USB power before changing wiring.

  ------------------------------------------------------------------------
                         Stage Connections           Test
  ---------------------------- --------------------- ---------------------
                             1 ESP32-S3 only         Power up; verify 5V
                                                     and 3.3V rails

                             2 TFT power and SPI     Display
                                                     initialisation and
                                                     orientation

                             3 microSD               Mount card and load
                                                     `/recipes.json`

                             4 Rotary encoders       Rotation direction,
                                                     counts and push
                                                     buttons

                             5 Start button and DPDT Start action and all
                               selector              three operating modes

                             6 LEDs                  RUN and countdown
                                                     behaviour

                             7 Transistor and buzzer Start, interval and
                                                     completion tones

                             8 Complete assembly     Full firmware
                                                     acceptance tests
  ------------------------------------------------------------------------

At each stage:

1.  Disconnect USB before changing connections.
2.  Check for shorts between power and ground.
3.  Check polarity and transistor lead orientation.
4.  Power up and test before proceeding to the next stage.
5.  Stop if any component becomes unexpectedly hot, smells, or behaves
    abnormally.

------------------------------------------------------------------------

## 10. Items to confirm before final wiring

1.  **Exact ESP32-S3 board and module revision**, including PSRAM
    type/configuration and board schematic. Confirm GPIO availability,
    particularly GPIO35--38 and GPIO47--48.
2.  **TFT manual**, specifically VCC input range, backlight pin
    electrical requirements, and reset requirements.
3.  **Transistor package and pinout** for the particular 2N2222 in the
    component selection box.
4.  **Buzzer type and current**, to confirm the transistor driver and
    whether any suppression component is needed.
5.  **Power-path behaviour** of the ESP32 board when powered through
    COM, including availability of its 5V pin for the display and
    buzzer.

Do not apply power to the complete assembly until these points have been
checked.

------------------------------------------------------------------------

## 11. Initial parts checklist

  -----------------------------------------------------------------------
  Component                           Status / notes
  ----------------------------------- -----------------------------------
  ESP32-S3 development board          Available; confirm exact
                                      module/revision

  3.5-inch ST7796U TFT + microSD      Ordered; manual pending

  Two KY-040 rotary encoders          Existing/ordered

  ON-OFF-ON DPDT switch               Ordered

  Passive buzzer                      Ordered; confirm type/current

  2N2222 NPN transistor               Available in transistor assortment

  1kΩ resistor                        Required for transistor base

  10kΩ resistor                       Recommended base-to-ground
                                      pull-down

  220--330Ω resistors                 One per LED

  100nF ceramic capacitors (`104`)    Available in capacitor kit

  100--470µF electrolytic capacitor   Optional; not in ceramic kit

  Breadboard/prototyping board        Required for initial build

  Jumper wires/connectors             Required

  Regulated 5V, 2A USB-C supply       Proposed prototype supply
  -----------------------------------------------------------------------

**Build philosophy:** keep the first version modular and easy to rewire.
Prove the complete system on a breadboard or wiring harness before
committing to a permanent PCB or enclosure.
