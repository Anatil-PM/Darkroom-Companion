# Darkroom Companion

**Current firmware:** Milestone 8B --- Sign-driven dodge/burn exposure
planning\
**Status:** Compiled and tested in Wokwi\
**Target:** Original ESP32 DevKit / ESP32-WROOM-32 (not ESP32-S3)

Darkroom Companion is a standalone darkroom timer and exposure-planning
tool. It provides timed exposures, f-stop calculations, and a structured
plan for local dodging and burning.

**It does not control an enlarger's light source.** The user carries out
all exposure, dodging and burning operations manually using the times
shown by the device.

------------------------------------------------------------------------

## Project development: Milestone 7A to 8B

### 7A --- TFT proof of concept

A standalone SPI display test established that the ESP32 could drive the
ILI9341 TFT in Wokwi. This validated the basic display library, SPI
connections and screen output before integrating the display into the
main firmware.

### 7B --- Timer and TFT integration

The display was integrated into the working timer firmware. The combined
system included: - TIME-based exposure setting using two rotary
encoders. - Dedicated Start/Stop button. - Non-blocking timer
operation. - Buzzer alerts for start, progress, final countdown and
completion. - Three countdown LEDs and a running-status LED. - Physical
selector for B&W paper, film, colour paper and invalid switch
combinations. - TFT timer display in B&W paper and film modes. - TFT
blanking and LED suppression in colour-paper and invalid selector
states.

Milestone 7B became the known-good software and wiring baseline for
Milestone 8.

### 8A --- Software modes and f-stop exposure control

Milestone 8A added a software-mode layer, independent of the physical
operating selector. A dedicated Mode button cycles through:

**TIME → F-STOP → CALCULATOR → TIME**

The baseline exposure is shared by all three software modes.

-   **TIME:** Retains the original timer-setting controls.
-   **F-STOP:** Applies positive or negative quarter-stop adjustments to
    the baseline and calculates the resulting exposure time.
-   **CALCULATOR:** Introduced the calculator interface and initial
    burn/dodge operation storage.

F-stop calculation:

\[ t = t_0 `\times 2`{=tex}\^s \]

where (t_0) is the baseline, (s) is the signed stop adjustment, and (t)
is the calculated time. The result is rounded to the nearest 0.1 second.

The Mode button uses GPIO 36 (VP) with an external pull-up. Software
mode changes are blocked while the timer is running.

### 8B --- Sign-driven dodge/burn exposure planning

Milestone 8B completed the calculator workflow:

-   Negative adjustment automatically means **DODGE**.
-   Positive adjustment automatically means **BURN**.
-   Zero adjustment displays **NO ADJUSTMENT** and cannot be saved.
-   Left encoder button adds the current operation.
-   Right encoder button removes the most recently entered operation.
-   Maximum of eight saved operations.
-   The display always lists DODGEs first, then make-up exposure, then
    BURNs, regardless of entry order.
-   Undo follows entry order, not display order.
-   An invalid plan is reported if the requested DODGE exposures exceed
    the baseline.

**No wiring changes were required between Milestones 8A and 8B.**
Milestone 8B is a software/interface update using the Milestone 8A
wiring.

------------------------------------------------------------------------

## Current features

-   TIME, F-STOP and CALCULATOR software modes.
-   Shared adjustable baseline, initially 10 seconds.
-   Quarter-stop adjustments in F-STOP and CALCULATOR.
-   Timer start, pause and resume.
-   Non-blocking timer and buzzer handling.
-   Start, progress, final-countdown and completion alerts.
-   Running LED and three countdown LEDs.
-   Physical selector handling for B&W paper, film, colour paper and
    invalid states.
-   Eight-entry in-memory dodge/burn plan with undo.

The baseline can be adjusted from 1 to 5999 seconds. Stop adjustment is
limited to ±8 stops. The calculator plan is held in RAM and is cleared
when power is removed or the ESP32 restarts.

------------------------------------------------------------------------

## Operating instructions

### 1. Select the physical operating mode

The maintained hardware selector chooses the photographic operating
condition. It is independent of the software Mode button.

  Physical mode                  TFT in firmware   Red safelight
  ------------------------------ ----------------- ----------------------------------------------
  B&W paper                      On                Permitted only with a suitable tested filter
  Film                           On                Off
  Colour paper                   Blank             Off
  Invalid selector combination   Blank             Off

The physical selector must also control the relevant hardware power
paths. Blanking the TFT in software is not, by itself, a light-safety
interlock.

### 2. Select the software mode

Press the dedicated **Mode** button to advance one step:

1.  TIME
2.  F-STOP
3.  CALCULATOR
4.  Back to TIME

The software mode cannot be changed while the timer is running. Pause
the timer first.

### 3. TIME mode

  Control                  Action
  ------------------------ -------------------------------------------
  Left encoder rotation    Adjust baseline by ±10 seconds per detent
  Right encoder rotation   Adjust baseline by ±1 second per detent
  Start/Stop button        Start, pause or resume the timer
  Mode button              Advance to F-STOP

The baseline is shared with F-STOP and CALCULATOR.

### 4. F-STOP mode

  Control                  Action
  ------------------------ ------------------------------------------------
  Left encoder rotation    Adjust exposure by ±¼ stop per detent
  Right encoder rotation   Adjust baseline by ±1 second per detent
  Start/Stop button        Start, pause or resume the calculated exposure
  Mode button              Advance to CALCULATOR

Positive stop values increase exposure time; negative values decrease
it. The TFT shows the calculated time to the nearest 0.1 second.

### 5. CALCULATOR mode

CALCULATOR mode creates a list of local dodging and burning exposures.
It is a planning screen; the Start/Stop button does not run an exposure
in this mode.

  Control                  Action
  ------------------------ ------------------------------------------
  Left encoder rotation    Adjust operation by ±¼ stop per detent
  Right encoder rotation   Adjust baseline by ±1 second per detent
  Left encoder button      Add the current non-zero operation
  Right encoder button     Undo the most recently entered operation
  Mode button              Return to TIME

The sign chooses the operation automatically: - Negative adjustment:
DODGE. - Positive adjustment: BURN. - Zero adjustment: NO ADJUSTMENT; it
cannot be added.

The plan supports up to eight operations. When full, further additions
are rejected. Undo removes the last operation entered, even if it is not
the last line shown on the screen.

The plan exists only in RAM. Record the plan before switching off or
restarting the device.

------------------------------------------------------------------------

## Dodge and burn calculator

The calculator uses the original baseline as the reference for every
operation. Each dodge and burn is a separate exposure instruction; the
plan is not converted into one combined timer exposure.

### Display order

1.  Individual DODGE exposures.
2.  MAKE UP TO BASELINE exposure, if at least one DODGE exists.
3.  Individual BURN exposures.

This display order is independent of entry order.

### DODGE calculation

For a saved negative stop adjustment (s):

\[ `\text{Local target}`{=tex} = t_0 `\times 2`{=tex}\^s \]

\[ `\text{DODGE exposure}`{=tex} = t_0 - (t_0 `\times 2`{=tex}\^s) \]

Each DODGE is shown as its own exposure. The calculator sums the
unrounded DODGE exposure values internally, then calculates:

\[ `\text{Make-up exposure}`{=tex} = t_0 -
`\sum `{=tex}`\text{DODGE exposures}`{=tex} \]

If the sum of the DODGE exposures exceeds the baseline, the plan is
marked **INVALID PLAN**.

### BURN calculation

For a saved positive stop adjustment (s):

\[ `\text{BURN exposure}`{=tex} = t_0 `\times `{=tex}(2\^s - 1) \]

Each BURN is shown as a separate additional exposure. The displayed
running total starts at the baseline and adds each BURN increment.

Calculations retain full precision internally; displayed times are
rounded to one decimal place.

------------------------------------------------------------------------

## Physical operating selector

The firmware interprets the two selector inputs as follows:

  Switch 1   Switch 2   Operating mode
  ---------- ---------- ----------------------
  ON         OFF        B&W paper
  OFF        ON         Film
  OFF        OFF        Colour paper
  ON         ON         Invalid / safe state

The Wokwi two-switch arrangement represents the maintained
three-position physical selector. The invalid combination is
deliberately treated as a safe state.

------------------------------------------------------------------------

## Hardware and pin allocation

The project targets the original ESP32 DevKit / ESP32-WROOM-32.

  Function                       ESP32 GPIO
  ---------------------------- ------------
  TFT chip select (CS)                    5
  TFT data/command (DC)                   4
  TFT SPI clock (SCK)                    18
  TFT SPI MOSI                           23
  Left encoder CLK                       32
  Left encoder DT                        33
  Left encoder button                    25
  Right encoder CLK                      26
  Right encoder DT                       27
  Right encoder button                   35
  Start/Stop button                      13
  Software Mode button              36 (VP)
  Running LED                            16
  Countdown LED 3                        17
  Countdown LED 2                        19
  Countdown LED 1                        14
  Buzzer                                 22
  Physical selector switch 1             21
  Physical selector switch 2             34

### Pull-up resistors

GPIO 34, GPIO 35 and GPIO 36 are input-only pins and do not provide
internal pull-ups. Each requires an external 10 kΩ pull-up to 3.3 V.

-   GPIO 34: physical selector switch input.
-   GPIO 35: right encoder button.
-   GPIO 36: Mode button.

The button/switch contacts connect their GPIO input to GND when
activated.

### TFT SPI note

MISO is not connected or used. GPIO 19 is used as Countdown LED 2. The
firmware initialises SPI with its existing pin configuration and then
configures GPIO 19 as an output for the LED.

------------------------------------------------------------------------

## Display and simulator notes

-   Wokwi uses an ILI9341 display as the simulator stand-in.
-   The intended physical display is the 3.5-inch Hosyond 320 × 480 IPS
    module, used in landscape orientation, with an ST7796U controller.
-   The physical module also has an FT6336U capacitive-touch controller.
    Touch is optional; physical controls are the primary interface.
-   The current sketch uses the Adafruit ILI9341 library for the Wokwi
    display. Physical ST7796U driver integration and hardware validation
    remain separate work.

The wiring diagram has not changed since Milestone 8A. Milestone 8B uses
that same wiring.

------------------------------------------------------------------------

## Safety and limitations

-   Darkroom Companion V1 calculates and times exposures; it does
    **not** switch or control the enlarger's light source.
-   The user performs all dodging and burning manually.
-   The physical selector must have hardware authority over TFT
    backlight and safelight power. Do not rely on software screen
    blanking alone to protect photographic material.
-   Colour-paper work, including RA-4, requires the appropriate dark
    conditions; do not assume a red safelight is safe.
-   A red safelight should only be used with a suitable filter and after
    testing it for fogging with the actual photographic material.
-   Film mode permits the TFT in firmware, but the display should only
    be visible when the film is safely protected from light, such as
    inside a light-tight tank.
-   The calculator plan is volatile and is not saved to non-volatile
    memory.

------------------------------------------------------------------------

## Build and software requirements

The sketch is intended for the Arduino framework on the original ESP32.

Libraries used by the current sketch: - `SPI` (ESP32 / Arduino
framework) - `Adafruit GFX Library` - `Adafruit ILI9341` - `math.h`
(standard math library)

The current Milestone 8B sketch is the source of truth for implemented
controls and calculations. The wiring diagram is unchanged from
Milestone 8A.

------------------------------------------------------------------------

## Milestone status

  -----------------------------------------------------------------------
  Milestone               Description             Status
  ----------------------- ----------------------- -----------------------
  7A                      Standalone TFT / SPI    Completed
                          display proof of        
                          concept                 

  7B                      Timer, selector, LEDs,  Completed
                          buzzer and TFT          
                          integration             

  8A                      TIME / F-STOP /         Completed
                          CALCULATOR software     
                          modes and f-stop        
                          control                 

  8B                      Sign-driven dodge/burn  Completed and
                          planning, ordered       Wokwi-tested
                          display and undo        
  -----------------------------------------------------------------------
