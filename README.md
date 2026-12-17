Darkroom Compani
An ESP32 base ddarkroom calculator and timer, possibly branching into autmated  enlarger control.

Currently working on --- Milestone 8 Design
Status: Design approved; implementation not yet started  
Previous milestone: Milestone 7B --- timer and TFT integration  
Target hardware: Original ESP32 DevKit / ESP32-WROOM-32 (not
ESP32-S3) Stretch target - custom ESP32 based PCB.
---
1. Project purpose
Darkroom Companion is a standalone darkroom timer and exposure
calculator. Version 1 helps calculate and time exposures; it does
not control an enlarger's light source.
The firmware has two separate kinds of modes:
Physical operating mode --- selected by the maintained
three-position hardware switch. This controls display and safelight
behaviour.
Software mode --- selected with the new Mode button. This
changes the timer/calculator interface.
These are independent. Changing the software mode must never override
the physical selector's safety behaviour.
2. Milestone 7B --- working baseline
Milestone 7B integrates the timer, physical mode selector, LEDs, buzzer,
encoders and TFT display.
Verified behaviour
Left rotary encoder adjusts exposure time in 10-second increments.
Right rotary encoder adjusts exposure time in 1-second increments.
Dedicated Start/Stop button starts and pauses the timer.
Timer uses non-blocking timing.
Buzzer provides start, progress, final-countdown and completion
alerts.
Three countdown LEDs indicate the final seconds.
Running LED flashes while timing and is steady when not timing.
Physical selector correctly distinguishes B&W paper, film, colour
paper and invalid switch combinations.
TFT displays the timer in B&W paper and film modes.
TFT is blanked in colour paper and invalid selector states.
Colour/invalid states suppress the LEDs as implemented in the
working sketch.
The Milestone 7B sketch is the known-good starting point for Milestone
8. Preserve its working timer, display, buzzer, LED and
physical-selector behaviour while adding the new software modes.
Current pin allocation
Function                       ESP32 GPIO
---
TFT chip select (CS)                    5
TFT data/command (DC)                   4
TFT SPI clock (SCK)                    18
TFT SPI MOSI                           23
Left encoder CLK                       32
Left encoder DT                        33
Left encoder switch                    25
Right encoder CLK                      26
Right encoder DT                       27
Right encoder switch                   35
Start/Stop button                      13
Running LED                            16
Countdown LED 3                        17
Countdown LED 2                        19
Countdown LED 1                        14
Buzzer                                 22
Physical selector switch 1             21
Physical selector switch 2             34
Input pull-ups: GPIO34 and GPIO35 are input-only and do not have
internal pull-ups. They require external pull-up resistors (nominally 10
kΩ to 3.3 V). GPIO19 is used as the countdown LED output; it is not
connected as TFT MISO in the current wiring.
TFT notes
Wokwi uses an ILI9341 display as a simulator stand-in.
The intended physical display is the 3.5-inch, 480 × 320 Hosyond IPS
module using the ST7796U controller.
The physical display uses SPI; touch uses a separate I²C interface
and is optional.
Physical TFT backlight switching and safelight protection must be
handled with suitable hardware. Do not drive a roughly 95 mA
backlight directly from an ESP32 GPIO.
The physical three-position selector must retain authority over
display backlight and safelight power. Software blanking alone is
not the colour-paper safety mechanism.
3. Physical operating selector
The three-position maintained selector represents the darkroom lighting
condition:
Selector position     Operating mode       TFT   Red safelight
---
Position 1            B&W paper            On    On
Position 2            Film                 On    Off
Position 3            Colour paper         Off   Off
Invalid combination   Safe/invalid state   Off   Off
The Wokwi two-switch approximation uses:
Switch 1   Switch 2   Interpreted mode
---
ON         OFF        B&W paper
OFF        ON         Film
OFF        OFF        Colour paper
ON         ON         Invalid
The physical selector and its safety behaviour are not changed by
Milestone 8.
4. Milestone 8 --- software modes
Milestone 8 adds three software modes, cycled in this order:
TIME → F-STOP → CALCULATOR → TIME
The selected software mode should be clearly indicated on the TFT
whenever the physical selector permits the display to be shown.
4.1 TIME mode
Retains the existing timer-setting behaviour:
Left encoder: adjust the baseline time in 10-second increments.
Right encoder: adjust the baseline time in 1-second increments.
Start/Stop: start or pause the timer.
The baseline time is shared with F-STOP and CALCULATOR modes.
TIME mode is the mode used when setting the film-development timer's
time value. Film-development workflow features will be specified and
implemented in a later milestone.
4.2 F-STOP mode
F-STOP mode calculates an exposure time from the shared baseline.
Left encoder: adjust exposure by quarter-stop increments (¼ stop).
Right encoder: adjust the baseline time in 1-second increments.
Start/Stop: start or pause the timer.
The calculated time is rounded to the nearest 0.1 second.
Calculation:
[ t = t_0 `\\times 2`{=tex}^s ]
Where:
(t_0) is the baseline exposure time.
(s) is the signed stop adjustment.
(t) is the resulting exposure time.
A positive stop adjustment increases exposure; a negative adjustment
decreases exposure.
Example: a 10-second baseline with a +¾-stop adjustment gives
approximately 16.8 seconds.
The saved/default baseline and the currently edited baseline should
remain distinct. Editing the current baseline must not silently
overwrite the saved default.
4.3 CALCULATOR mode --- burning and dodging plan
CALCULATOR mode is a planning tool for local burning and dodging
operations.
Left encoder: adjust the operation by quarter-stop increments.
Right encoder: adjust the shared baseline time in 1-second
increments.
Right encoder button: toggle the operation type between BURN and
DODGE.
Left encoder button: add the currently configured operation to the
plan.
Operations are retained in RAM while the device remains powered.
Start/Stop is not used to run an exposure in this mode.
Each operation is calculated relative to the base exposure. A burn
increases exposure to the selected area; a dodge decreases exposure to
the selected area.
For clarity, the displayed time equivalent for an operation is a local
equivalent exposure for that area. It is not a global timer value,
and burn/dodge operations must not be summed into one overall exposure
time.
Example:
Base exposure: 12.0 seconds
Burn an area by +½ stop: local equivalent exposure ≈ 17.0 seconds
Dodge another area by −¼ stop: local equivalent exposure ≈ 10.1
seconds
The plan should show the operation type and signed stop amount for each
saved operation. The user will carry out the masking/burning/dodging
manually.
5. Mode button --- Wokwi workaround
The original proposed gesture was to press both encoder buttons
simultaneously to change software mode. That is awkward in Wokwi because
its controls are operated with individual mouse clicks.
Approved workaround: add a dedicated momentary Mode button.
Each press advances exactly one software mode.
The sequence is TIME → F-STOP → CALCULATOR → TIME.
The button must be debounced.
Holding the button must not repeatedly skip through modes.
The dedicated Start/Stop button remains unchanged.
The encoder buttons retain their individual functions described
above.
Proposed Mode button pin
Use GPIO36 (VP) as the Mode button input, subject to confirming the
pin is available on the actual board/header.
GPIO36 is input-only and has no internal pull-up. Wire the button
between GPIO36 and GND, and add an external 10 kΩ pull-up from GPIO36 to
3.3 V. Configure it as `INPUT`, not `INPUT\_PULLUP`.
This is a proposed pin assignment for Milestone 8, not part of the
verified Milestone 7B wiring. Confirm it in the simulator and against
the physical board before finalising the hardware documentation.
6. Control summary
---
Control           TIME                F-STOP              CALCULATOR
---
Mode button       Next mode           Next mode           Next mode
Left encoder      Baseline ±10 s      ±¼ stop             ±¼ stop
rotation
Right encoder     Baseline ±1 s       Baseline ±1 s       Baseline ±1 s
rotation
Left encoder      Confirm             Confirm             Add operation
short press       (reserved/current   (reserved/current  
behaviour)          behaviour)
Right encoder     Confirm             Confirm             Toggle BURN/DODGE
short press       (reserved/current   (reserved/current  
behaviour)          behaviour)
Start/Stop        Start/pause         Start/pause         Not used
Encoder-button behaviour in TIME and F-STOP can be refined as the
interface is implemented. The key approved CALCULATOR actions are: left
button adds an operation; right button changes between BURN and DODGE.
7. Implementation principles
Start from the working Milestone 7B sketch.
Make Milestone 8 changes incrementally and test each stage in Wokwi.
Keep the physical selector logic independent from software-mode
logic.
Preserve non-blocking timer and buzzer operation.
Debounce all physical buttons.
A single press must cause a single action; holding a button must not
cause repeated mode changes or repeated operation entries.
Do not allow encoder adjustments to change the exposure while a
timer is actively running unless that behaviour is explicitly
designed and tested.
Keep the exposure baseline separate from the current stop
adjustment.
Keep the calculator's burn/dodge entries as individual local
operations; do not treat them as additive global exposure times.
8. Not yet implemented / future work
Milestone 8 firmware and TFT interface.
Saved/default baseline storage and explicit save/recall interaction.
Final calculator plan layout, operation editing/deletion and plan
capacity.
Film recipe database and temperature compensation using the user's
chosen Ilford charts.
Film development, stop-bath and fixer workflow.
Physical ST7796U display driver integration and optional touch
support.
Final hardware backlight switching, safelight filtering and
photographic fog testing.
Optional room-light control, designed as a separate appropriately
rated hardware circuit.
---
Document intent: This file records the agreed design and current
verified baseline. Where a detail is marked proposed or not yet
implemented, it should not be treated as tested hardware or completed
firmware.
