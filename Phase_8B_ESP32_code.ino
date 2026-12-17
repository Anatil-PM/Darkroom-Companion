
/*
  DARKROOM COMPANION
  Milestone 8B: Sign-driven dodge/burn exposure planning

  SOFTWARE MODES:
    TIME -> F-STOP -> CALCULATOR -> TIME

  MODE BUTTON: GPIO 36 (VP)
  External 10k pull-up to 3.3V.
  Momentary button between GPIO 36 and GND.

  TIME MODE:
    LEFT encoder:  +/- 10 seconds
    RIGHT encoder: +/- 1 second

  F-STOP MODE:
    LEFT encoder:  +/- 1/4 stop
    RIGHT encoder: +/- 1 second baseline

  CALCULATOR MODE:
    LEFT encoder:  +/- 1/4 stop
    RIGHT encoder: +/- 1 second baseline
    LEFT encoder button: add operation
    RIGHT encoder button: undo last operation
    Negative adjustment = DODGE; positive = BURN.

  PHYSICAL MODE SELECTOR:
    Switch 1: GPIO 21
    Switch 2: GPIO 34

  START BUTTON: GPIO 13
  Running LED: GPIO 16
  Countdown LEDs: GPIO 17, 19, 14
  Buzzer: GPIO 22

  TFT:
    CS:   GPIO 5
    DC:   GPIO 4
    SCK:  GPIO 18
    MOSI: GPIO 23
    MISO: Not connected

  GPIO 34, 35 and 36 require external pull-ups.
*/

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <math.h>

// ---------- TFT ----------

#define TFT_CS 5
#define TFT_DC 4

Adafruit_ILI9341 tft(TFT_CS, TFT_DC);

// ---------- PIN ASSIGNMENTS ----------

#define LEFT_CLK 32
#define LEFT_DT 33
#define LEFT_SW 25

#define RIGHT_CLK 26
#define RIGHT_DT 27
#define RIGHT_SW 35

#define START_BUTTON 13
#define MODE_BUTTON 36

#define RUN_LED 16
#define LED_3 17
#define LED_2 19
#define LED_1 14

#define BUZZER_PIN 22

#define MODE_SWITCH_1 21
#define MODE_SWITCH_2 34

// ---------- GENERAL SETTINGS ----------

const unsigned long DEBOUNCE_MS = 30;
const unsigned long RUN_LED_INTERVAL = 500;
const unsigned long MODE_DEBOUNCE_MS = 30;

// ---------- ENCODER DECODER ----------

const int8_t encoderTable[16] = {
   0, -1,  1,  0,
   1,  0,  0, -1,
  -1,  0,  0,  1,
   0,  1, -1,  0
};

struct EncoderState {
  int lastAB;
  int position;
};

struct ButtonState {
  int stableState;
  int lastRawState;
  unsigned long lastChange;
};

EncoderState leftEncoder;
EncoderState rightEncoder;

ButtonState startButton;
ButtonState modeButton;
ButtonState leftEncoderButton;
ButtonState rightEncoderButton;

// ---------- BURN / DODGE PLAN ----------

enum OperationType {
  OPERATION_BURN,
  OPERATION_DODGE
};

struct ExposureOperation {
  OperationType type;
  int quarterStops;
};

const int MAX_OPERATIONS = 8;

ExposureOperation operationPlan[MAX_OPERATIONS];

int operationCount = 0;


// ---------- SOFTWARE MODES ----------

enum SoftwareMode {
  SOFTWARE_TIME,
  SOFTWARE_FSTOP,
  SOFTWARE_CALCULATOR
};

SoftwareMode softwareMode = SOFTWARE_TIME;

// Number of quarter-stop adjustments from baseline.
// + means more exposure; - means less exposure.
int quarterStops = 0;

// ---------- PHYSICAL MODES ----------

enum OperatingMode {
  MODE_BW,
  MODE_COLOUR,
  MODE_FILM,
  MODE_INVALID
};

OperatingMode currentMode;

int stableSwitch1;
int stableSwitch2;

int candidateSwitch1;
int candidateSwitch2;

unsigned long lastModeChange = 0;

// ---------- EXPOSURE SETTINGS ----------

// Shared baseline, in whole seconds.
long baselineSeconds = 10;

// Calculated exposure, stored in tenths of a second.
unsigned long exposureTenths = 100;

// Timer values, in milliseconds.
unsigned long configuredExposureMs = 10000;
unsigned long remainingMs = 10000;
unsigned long elapsedMs = 0;
unsigned long lastTick = 0;

bool timerRunning = false;
int lastDisplayedTenth = -1;

// ---------- TEMPORARY DISPLAY MESSAGE ----------

bool calculatorWarningActive = false;
unsigned long calculatorWarningStart = 0;
const unsigned long CALCULATOR_WARNING_MS = 2000;
const char *calculatorMessage = "TIMER UNAVAILABLE";

// ---------- RUNNING LED ----------

unsigned long lastRunLedToggle = 0;
bool runLedState = true;

// ---------- BUZZER ----------

struct Beep {
  int frequency;
  unsigned long duration;
  unsigned long gap;
};

Beep beepQueue[4];

int beepCount = 0;
int beepIndex = 0;

bool buzzerActive = false;
bool beepGap = false;

unsigned long buzzerEventTime = 0;

// ---------- FORWARD DECLARATIONS ----------

void updateDisplay();
void updateDisplayTime();
void updateCalculatorDisplay();
void updateRunLed();
void updateCountdownLeds();
void updateModeSelector();
void updateTimer();
void updateBuzzer();
void printTime();
void refreshExposure();

// ---------- PHYSICAL MODE SELECTOR ----------

OperatingMode determineMode(int switch1, int switch2) {

  if (switch1 == LOW && switch2 == HIGH) {
    return MODE_BW;
  }

  if (switch1 == HIGH && switch2 == HIGH) {
    return MODE_COLOUR;
  }

  if (switch1 == HIGH && switch2 == LOW) {
    return MODE_FILM;
  }

  return MODE_INVALID;
}

void printModeStatus() {

  Serial.println();
  Serial.println("PHYSICAL MODE SELECTED");
  Serial.println("--------------------");

  switch (currentMode) {

    case MODE_BW:
      Serial.println("BLACK & WHITE PAPER");
      Serial.println("TFT permitted: ON");
      Serial.println("Red safelight permitted: ON");
      break;

    case MODE_COLOUR:
      Serial.println("COLOUR PAPER");
      Serial.println("TFT permitted: OFF");
      Serial.println("Red safelight permitted: OFF");
      break;

    case MODE_FILM:
      Serial.println("FILM");
      Serial.println("TFT permitted: ON");
      Serial.println("Red safelight permitted: OFF");
      break;

    case MODE_INVALID:
      Serial.println("INVALID SWITCH COMBINATION");
      Serial.println("TFT permitted: OFF");
      Serial.println("Red safelight permitted: OFF");
      break;
  }

  Serial.println("--------------------");
}

void updateModeSelector() {

  unsigned long now = millis();

  int rawSwitch1 = digitalRead(MODE_SWITCH_1);
  int rawSwitch2 = digitalRead(MODE_SWITCH_2);

  if (rawSwitch1 != candidateSwitch1 ||
      rawSwitch2 != candidateSwitch2) {

    candidateSwitch1 = rawSwitch1;
    candidateSwitch2 = rawSwitch2;
    lastModeChange = now;
  }

  if (now - lastModeChange >= MODE_DEBOUNCE_MS) {

    if (candidateSwitch1 != stableSwitch1 ||
        candidateSwitch2 != stableSwitch2) {

      stableSwitch1 = candidateSwitch1;
      stableSwitch2 = candidateSwitch2;

      OperatingMode newMode =
        determineMode(stableSwitch1, stableSwitch2);

      if (newMode != currentMode) {

        currentMode = newMode;

        printModeStatus();
        updateRunLed();
        updateCountdownLeds();
        updateDisplay();
      }
    }
  }
}

// ---------- SOFTWARE MODE CONTROL ----------

void printSoftwareMode() {

  Serial.println();
  Serial.println("SOFTWARE MODE");

  switch (softwareMode) {

    case SOFTWARE_TIME:
      Serial.println("TIME");
      break;

    case SOFTWARE_FSTOP:
      Serial.println("F-STOP");
      break;

    case SOFTWARE_CALCULATOR:
      Serial.println("CALCULATOR");
      break;
  }

  Serial.println("--------------------");
}

void cycleSoftwareMode() {

  // Do not change exposure mode during an active exposure.
  if (timerRunning) {
    Serial.println("Pause timer before changing software mode.");
    return;
  }

  switch (softwareMode) {

    case SOFTWARE_TIME:
      softwareMode = SOFTWARE_FSTOP;
      break;

    case SOFTWARE_FSTOP:
      softwareMode = SOFTWARE_CALCULATOR;
      break;

    case SOFTWARE_CALCULATOR:
      softwareMode = SOFTWARE_TIME;
      break;
  }

  refreshExposure();
  printSoftwareMode();
  updateDisplay();
}

// ---------- CALCULATOR OPERATIONS ----------

void showCalculatorMessage(const char *message) {

  calculatorMessage = message;
  calculatorWarningActive = true;
  calculatorWarningStart = millis();
  updateDisplay();
}

void addOperation() {

  if (quarterStops == 0) {
    Serial.println("NO ADJUSTMENT - set a stop value before adding.");
    showCalculatorMessage("SET A STOP VALUE");
    return;
  }

  if (operationCount >= MAX_OPERATIONS) {
    Serial.println("PLAN FULL - maximum 8 operations.");
    showCalculatorMessage("PLAN FULL");
    return;
  }

  // The sign determines the operation type:
  // negative = DODGE; positive = BURN.
  OperationType newType =
    (quarterStops < 0) ? OPERATION_DODGE : OPERATION_BURN;

  operationPlan[operationCount].type = newType;
  operationPlan[operationCount].quarterStops = quarterStops;
  operationCount++;

  Serial.println();
  Serial.print("OPERATION ");
  Serial.print(operationCount);
  Serial.print(" ADDED: ");
  Serial.print(newType == OPERATION_DODGE ? "DODGE " : "BURN ");

  if (quarterStops > 0) Serial.print("+");
  Serial.print(quarterStops / 4.0f, 2);
  Serial.println(" stops");
  Serial.println("--------------------");

  updateDisplay();
}

void undoLastOperation() {

  if (operationCount <= 0) {
    Serial.println("PLAN EMPTY - nothing to undo.");
    showCalculatorMessage("PLAN EMPTY");
    return;
  }

  int removedStops = operationPlan[operationCount - 1].quarterStops;
  OperationType removedType = operationPlan[operationCount - 1].type;

  operationCount--;

  // Clear the vacated entry to keep the plan tidy.
  operationPlan[operationCount].type = OPERATION_BURN;
  operationPlan[operationCount].quarterStops = 0;

  Serial.print("LAST OPERATION REMOVED: ");
  Serial.print(removedType == OPERATION_DODGE ? "DODGE " : "BURN ");
  if (removedStops > 0) Serial.print("+");
  Serial.print(removedStops / 4.0f, 2);
  Serial.println(" stops");
  Serial.println("--------------------");

  showCalculatorMessage("LAST OP REMOVED");
}

// ---------- EXPOSURE CALCULATION ----------

void refreshExposure() {

  if (softwareMode == SOFTWARE_TIME) {

    exposureTenths = (unsigned long)baselineSeconds * 10UL;
  }
  else {

    // Exposure = baseline x 2^(stop adjustment)
    float stopAdjustment = quarterStops / 4.0f;

    float calculated =
      baselineSeconds * pow(2.0f, stopAdjustment);

    // Round to nearest 0.1 second.
    exposureTenths = (unsigned long)round(calculated * 10.0f);

    // Keep exposure within sensible limits.
    if (exposureTenths < 1) {
      exposureTenths = 1;
    }

    if (exposureTenths > 59990UL) {
      exposureTenths = 59990UL;
    }
  }

  configuredExposureMs = exposureTenths * 100UL;

  remainingMs = configuredExposureMs;
  elapsedMs = 0;

  lastDisplayedTenth = -1;

  updateDisplay();
  printTime();
}

void adjustBaseline(int change, const char *name) {

  if (timerRunning) return;

  baselineSeconds += change;

  if (baselineSeconds < 1) {
    baselineSeconds = 1;
  }

  if (baselineSeconds > 5999) {
    baselineSeconds = 5999;
  }

  Serial.print(name);
  Serial.print(" encoder - baseline: ");
  Serial.print(baselineSeconds);
  Serial.println(" seconds");

  refreshExposure();
}

void adjustQuarterStop(int change) {

  if (timerRunning) return;

  quarterStops += change;

  // Limit adjustment to +/- 8 stops.
  if (quarterStops > 32) quarterStops = 32;
  if (quarterStops < -32) quarterStops = -32;

  Serial.print("Stop adjustment: ");

  if (quarterStops > 0) Serial.print("+");

  Serial.print(quarterStops / 4.0f, 2);
  Serial.println(" stops");

  refreshExposure();
}

// ---------- RUNNING LED ----------

void updateRunLed() {

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID) {

    digitalWrite(RUN_LED, LOW);
    runLedState = false;
    return;
  }

  if (!timerRunning) {

    digitalWrite(RUN_LED, HIGH);
    runLedState = true;
    return;
  }

  unsigned long now = millis();

  if (now - lastRunLedToggle >= RUN_LED_INTERVAL) {

    lastRunLedToggle = now;
    runLedState = !runLedState;

    digitalWrite(RUN_LED, runLedState);
  }
}

// ---------- COUNTDOWN LEDS ----------

void updateCountdownLeds() {

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID ||
      !timerRunning) {

    digitalWrite(LED_3, LOW);
    digitalWrite(LED_2, LOW);
    digitalWrite(LED_1, LOW);

    return;
  }

  unsigned long secondsRemaining =
    (remainingMs + 999) / 1000;

  digitalWrite(LED_3,
    secondsRemaining > 3 ? HIGH : LOW);

  digitalWrite(LED_2,
    secondsRemaining > 2 ? HIGH : LOW);

  digitalWrite(LED_1,
    secondsRemaining > 1 ? HIGH : LOW);
}

// ---------- TFT DISPLAY ----------


// ---------- CALCULATOR TFT DISPLAY ----------

void updateCalculatorDisplay() {

  tft.setTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(12, 8);
  tft.print("CALCULATOR");

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(1);

  tft.setCursor(12, 32);
  if (currentMode == MODE_BW) {
    tft.print("B&W PAPER");
  } else {
    tft.print("FILM");
  }

  tft.setCursor(12, 46);
  tft.print("BASELINE: ");
  tft.print(baselineSeconds, 1);
  tft.print("s");

  tft.setCursor(12, 60);
  tft.print("NEXT: ");
  if (quarterStops < 0) {
    tft.print("DODGE");
  }
  else if (quarterStops > 0) {
    tft.print("BURN");
  }
  else {
    tft.print("NO ADJUSTMENT");
  }

  tft.setCursor(180, 60);
  tft.print("ADJUST: ");
  if (quarterStops > 0) tft.print("+");
  tft.print(quarterStops * 0.25f, 2);
  tft.print(" STOP");

  tft.drawFastHLine(10, 77, 460, ILI9341_RED);

  tft.setCursor(12, 84);
  tft.setTextColor(ILI9341_YELLOW);
  tft.print("EXPOSURE PLAN");

  tft.setTextColor(ILI9341_WHITE);

  int row = 0;
  const int firstY = 101;
  const int rowHeight = 14;

  // Use full precision for all calculations.
  double dodgeTotalSeconds = 0.0;
  double cumulativeBurnSeconds = baselineSeconds;

  // ------------------------------------------------
  // PASS 1: DODGES
  // ------------------------------------------------

  int dodgeNumber = 0;

  for (int i = 0; i < operationCount; i++) {

    if (operationPlan[i].type != OPERATION_DODGE) {
      continue;
    }

    dodgeNumber++;

    int savedStops = operationPlan[i].quarterStops;

    // A negative stop adjustment reduces the local
    // exposure. The difference is the separate
    // DODGE exposure required.
    double targetExposure =
      baselineSeconds *
      pow(2.0, savedStops / 4.0);

    double dodgeSeconds =
      baselineSeconds - targetExposure;

    dodgeTotalSeconds += dodgeSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(12, y);
    tft.print("DODGE ");
    tft.print(dodgeNumber);

    tft.setCursor(105, y);
    if (savedStops > 0) tft.print("+");
    tft.print(savedStops * 0.25f, 2);
    tft.print(" STOP");

    tft.setCursor(235, y);
    tft.print("EXPOSURE ");
    tft.print(dodgeSeconds, 1);
    tft.print("s");
  }

  // ------------------------------------------------
  // MAKE UP TO BASELINE
  // ------------------------------------------------

  if (dodgeNumber > 0) {

    double makeUpSeconds =
      baselineSeconds - dodgeTotalSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(12, y);
    tft.setTextColor(ILI9341_CYAN);
    tft.print("MAKE UP TO BASELINE");

    tft.setCursor(235, y);

    if (makeUpSeconds < -0.000001) {

      tft.setTextColor(ILI9341_RED);
      tft.print("INVALID PLAN");

    } else {

      // Avoid displaying a tiny negative caused
      // by floating-point precision.
      if (makeUpSeconds < 0.0) {
        makeUpSeconds = 0.0;
      }

      tft.print(makeUpSeconds, 1);
      tft.print("s");
    }

    tft.setTextColor(ILI9341_WHITE);
  }

  // ------------------------------------------------
  // PASS 2: BURNS
  // ------------------------------------------------

  int burnNumber = 0;

  for (int i = 0; i < operationCount; i++) {

    if (operationPlan[i].type != OPERATION_BURN) {
      continue;
    }

    burnNumber++;

    int savedStops = operationPlan[i].quarterStops;

    // Each BURN is calculated against the original
    // baseline, not the previous cumulative total.
    double burnSeconds =
      baselineSeconds *
      (pow(2.0, savedStops / 4.0) - 1.0);

    cumulativeBurnSeconds += burnSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(12, y);
    tft.print("BURN ");
    tft.print(burnNumber);

    tft.setCursor(105, y);
    if (savedStops > 0) tft.print("+");
    tft.print(savedStops * 0.25f, 2);
    tft.print(" STOP");

    tft.setCursor(235, y);
    tft.print("EXPOSURE ");
    tft.print(burnSeconds, 1);
    tft.print("s");

    tft.setCursor(365, y);
    tft.print("TOTAL ");
    tft.print(cumulativeBurnSeconds, 1);
    tft.print("s");
  }

  // ------------------------------------------------
  // PLAN STATUS
  // ------------------------------------------------

  if (operationCount >= MAX_OPERATIONS) {

    tft.setTextColor(ILI9341_YELLOW);
    tft.setCursor(12, 231);
    tft.print("PLAN FULL");

  }

}
void updateDisplay() {

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID) {

    tft.fillScreen(ILI9341_BLACK);
    return;
  }

  // Show temporary calculator warning.
  if (calculatorWarningActive) {

    tft.fillScreen(ILI9341_BLACK);

    tft.setTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(30, 90);
    tft.print(calculatorMessage);

    tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(65, 125);
    tft.print("CALCULATOR MODE");

    return;
  }

    tft.fillScreen(ILI9341_BLACK);

    // Calculator has its own dedicated screen.
    if (softwareMode == SOFTWARE_CALCULATOR) {
      updateCalculatorDisplay();
      return;
    }

  // Software mode heading.

  tft.fillScreen(ILI9341_BLACK);

  // Software mode heading.
  tft.setTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(12, 12);

  switch (softwareMode) {

    case SOFTWARE_TIME:
      tft.print("TIME");
      break;

    case SOFTWARE_FSTOP:
      tft.print("F-STOP");
      break;

    case SOFTWARE_CALCULATOR:
      tft.print("CALCULATOR");
      break;
  }

  // Physical mode.
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(210, 17);

  if (currentMode == MODE_BW) {
    tft.print("B&W PAPER");
  }
  else {
    tft.print("FILM");
  }

  tft.drawFastHLine(10, 42, 300, ILI9341_RED);

  updateDisplayTime();

  // Baseline information.
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(2);
  tft.setCursor(12, 165);
  tft.print("BASE: ");
  tft.print(baselineSeconds);
  tft.print(" sec");

  // Stop adjustment.
  if (softwareMode != SOFTWARE_TIME) {

    tft.setCursor(12, 190);
    tft.print("ADJUST: ");

    if (quarterStops > 0) {
      tft.print("+");
    }

    tft.print(quarterStops / 4.0f, 2);
    tft.print(" stops");
  }

  // Timer status.
  tft.setTextColor(ILI9341_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(12, 220);

  if (softwareMode == SOFTWARE_CALCULATOR) {
    tft.print("PREVIEW");
  }
  else if (timerRunning) {
    tft.print("RUNNING");
  }
  else if (remainingMs == 0) {
    tft.print("COMPLETE");
  }
  else if (elapsedMs > 0) {
    tft.print("PAUSED");
  }
  else {
    tft.print("READY");
  }
}

void updateDisplayTime() {

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID) {
    return;
  }

  unsigned long tenths =
    (remainingMs + 99) / 100;

  tft.fillRect(15, 65, 290, 90, ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(5);
  tft.setCursor(25, 75);

  tft.print(tenths / 10);
  tft.print(".");
  tft.print(tenths % 10);

  tft.setTextSize(2);
  tft.setCursor(235, 95);
  tft.print("SEC");
}

// ---------- BUZZER ----------

void queueBeeps(int count, int frequency, int duration) {

  beepCount = count;
  beepIndex = 0;

  buzzerActive = false;
  beepGap = false;

  for (int i = 0; i < count; i++) {

    beepQueue[i] = {
      frequency,
      (unsigned long)duration,
      120
    };
  }
}

void updateBuzzer() {

  unsigned long now = millis();

  if (beepIndex >= beepCount) {

    if (buzzerActive) {
      noTone(BUZZER_PIN);
      buzzerActive = false;
    }

    return;
  }

  if (buzzerActive) {

    if (now - buzzerEventTime >=
        beepQueue[beepIndex].duration) {

      noTone(BUZZER_PIN);

      buzzerActive = false;
      beepGap = true;
      buzzerEventTime = now;
    }

    return;
  }

  if (beepGap) {

    if (now - buzzerEventTime <
        beepQueue[beepIndex].gap) {
      return;
    }

    beepGap = false;
    beepIndex++;
  }

  if (beepIndex < beepCount) {

    tone(BUZZER_PIN,
         beepQueue[beepIndex].frequency);

    buzzerActive = true;
    buzzerEventTime = now;
  }
}

void stopBuzzer() {

  noTone(BUZZER_PIN);

  buzzerActive = false;
  beepGap = false;

  beepCount = 0;
  beepIndex = 0;
}

// ---------- BUTTON HANDLING ----------

void initialiseButton(ButtonState &button, int pin) {

  int state = digitalRead(pin);

  button.stableState = state;
  button.lastRawState = state;
  button.lastChange = millis();
}

bool buttonPressed(int pin, ButtonState &button) {

  int rawState = digitalRead(pin);
  unsigned long now = millis();

  if (rawState != button.lastRawState) {

    button.lastRawState = rawState;
    button.lastChange = now;
  }

  if (now - button.lastChange >= DEBOUNCE_MS &&
      rawState != button.stableState) {

    button.stableState = rawState;

    if (button.stableState == LOW) {
      return true;
    }
  }

  return false;
}

// ---------- ENCODERS ----------

void readEncoder(
  int clkPin,
  int dtPin,
  EncoderState &encoder,
  bool isLeft
) {

  int currentAB =
    (digitalRead(clkPin) << 1) |
    digitalRead(dtPin);

  int index = (encoder.lastAB << 2) | currentAB;

  encoder.position += encoderTable[index];
  encoder.lastAB = currentAB;

  if (encoder.position >= 4) {

    if (isLeft) {

      if (softwareMode == SOFTWARE_TIME) {
        adjustBaseline(10, "LEFT");
      }
      else {
        adjustQuarterStop(1);
      }
    }
    else {
      adjustBaseline(1, "RIGHT");
    }

    encoder.position = 0;
  }

  if (encoder.position <= -4) {

    if (isLeft) {

      if (softwareMode == SOFTWARE_TIME) {
        adjustBaseline(-10, "LEFT");
      }
      else {
        adjustQuarterStop(-1);
      }
    }
    else {
      adjustBaseline(-1, "RIGHT");
    }

    encoder.position = 0;
  }
}

// ---------- TIMER CONTROL ----------

void toggleTimer() {

  // Calculator is a planning mode, not a timer mode.
  if (softwareMode == SOFTWARE_CALCULATOR) {

  Serial.println("Timer unavailable in CALCULATOR mode.");

  calculatorWarningActive = true;
  calculatorWarningStart = millis();

  updateDisplay();

  return;
}

  if (!timerRunning) {

    if (remainingMs == 0) {

      remainingMs = configuredExposureMs;
      elapsedMs = 0;
    }

    timerRunning = true;
    lastTick = millis();

    lastRunLedToggle = millis();
    runLedState = true;

    queueBeeps(1, 1800, 100);

    Serial.println("TIMER STARTED");

  }
  else {

    timerRunning = false;

    stopBuzzer();

    Serial.println("TIMER PAUSED");
  }

  lastDisplayedTenth = -1;

  updateCountdownLeds();
  updateRunLed();
  updateDisplay();
}

// ---------- TIMER ALERTS ----------

void checkAlerts(
  unsigned long previousElapsed,
  unsigned long currentElapsed
) {

  unsigned long totalMs = configuredExposureMs;

  if (totalMs >= 5000UL) {

    if (previousElapsed < totalMs / 4 &&
        currentElapsed >= totalMs / 4) {

      queueBeeps(1, 1500, 100);
      Serial.println("QUARTER WAY");
    }

    if (previousElapsed < totalMs / 2 &&
        currentElapsed >= totalMs / 2) {

      queueBeeps(2, 1500, 100);
      Serial.println("HALFWAY");
    }

    if (totalMs > 20000UL &&
        previousElapsed < (totalMs * 3UL) / 4UL &&
        currentElapsed >= (totalMs * 3UL) / 4UL) {

      queueBeeps(3, 1500, 100);
      Serial.println("THREE QUARTERS WAY");
    }
  }

  for (int seconds = 3; seconds >= 1; seconds--) {

    unsigned long threshold =
      totalMs - seconds * 1000UL;

    if (totalMs > seconds * 1000UL &&
        previousElapsed < threshold &&
        currentElapsed >= threshold) {

      queueBeeps(seconds, 2000, 90);

      Serial.print(seconds);
      Serial.println(" SECONDS REMAINING");
    }
  }
}

// ---------- TIMER UPDATE ----------

void updateTimer() {

  if (!timerRunning) return;

  unsigned long now = millis();
  unsigned long delta = now - lastTick;

  lastTick = now;

  unsigned long previousElapsed = elapsedMs;

  if (delta >= remainingMs) {

    elapsedMs = configuredExposureMs;
    remainingMs = 0;

    checkAlerts(previousElapsed, elapsedMs);

    timerRunning = false;

    digitalWrite(LED_3, LOW);
    digitalWrite(LED_2, LOW);
    digitalWrite(LED_1, LOW);

    queueBeeps(1, 1200, 900);

    Serial.println();
    Serial.println("EXPOSURE COMPLETE!");
    Serial.println("--------------------");

    lastDisplayedTenth = -1;

    updateRunLed();
    updateDisplay();

    return;
  }

  remainingMs -= delta;
  elapsedMs += delta;

  checkAlerts(previousElapsed, elapsedMs);

  int tenth = (remainingMs + 99) / 100;

  if (tenth != lastDisplayedTenth) {

    lastDisplayedTenth = tenth;

    printTime();
    updateDisplayTime();
  }

  updateCountdownLeds();
}

// ---------- SERIAL DISPLAY ----------

void printTime() {

  unsigned long tenths =
    (remainingMs + 99) / 100;

  Serial.print(tenths / 10);
  Serial.print(".");
  Serial.print(tenths % 10);
  Serial.println(" seconds");
}

// ---------- SETUP ----------

void setup() {

  Serial.begin(115200);

  // Encoders
  pinMode(LEFT_CLK, INPUT_PULLUP);
  pinMode(LEFT_DT, INPUT_PULLUP);
  pinMode(LEFT_SW, INPUT_PULLUP);

  pinMode(RIGHT_CLK, INPUT_PULLUP);
  pinMode(RIGHT_DT, INPUT_PULLUP);

  // GPIO35 has external 10k pull-up.
  pinMode(RIGHT_SW, INPUT);

  // Buttons
  pinMode(START_BUTTON, INPUT_PULLUP);

  // GPIO36 has external 10k pull-up to 3.3V.
  pinMode(MODE_BUTTON, INPUT);

  // LEDs and buzzer
  pinMode(RUN_LED, OUTPUT);
  pinMode(LED_3, OUTPUT);
  pinMode(LED_2, OUTPUT);
  pinMode(LED_1, OUTPUT);

  pinMode(BUZZER_PIN, OUTPUT);

  // Physical mode selector
  // GPIO34 has external 10k pull-up.
  pinMode(MODE_SWITCH_1, INPUT_PULLUP);
  pinMode(MODE_SWITCH_2, INPUT);

  digitalWrite(RUN_LED, HIGH);

  digitalWrite(LED_3, LOW);
  digitalWrite(LED_2, LOW);
  digitalWrite(LED_1, LOW);

  // Initialise encoder positions
  leftEncoder.lastAB =
    (digitalRead(LEFT_CLK) << 1) |
    digitalRead(LEFT_DT);

  rightEncoder.lastAB =
    (digitalRead(RIGHT_CLK) << 1) |
    digitalRead(RIGHT_DT);

  // Initialise buttons
  initialiseButton(startButton, START_BUTTON);
  initialiseButton(modeButton, MODE_BUTTON);
  initialiseButton(leftEncoderButton, LEFT_SW);
  initialiseButton(rightEncoderButton, RIGHT_SW);

  // Initialise TFT SPI.
  // MISO deliberately unused.
  SPI.begin(18, 19, 23, TFT_CS);

  tft.begin();

  // GPIO19 is also used as countdown LED 2.
  pinMode(LED_2, OUTPUT);
  digitalWrite(LED_2, LOW);

  tft.setRotation(1);

  // Read initial physical selector position.
  stableSwitch1 = digitalRead(MODE_SWITCH_1);
  stableSwitch2 = digitalRead(MODE_SWITCH_2);

  candidateSwitch1 = stableSwitch1;
  candidateSwitch2 = stableSwitch2;

  currentMode =
    determineMode(stableSwitch1, stableSwitch2);

  lastModeChange = millis();

  // Initialise exposure.
  refreshExposure();

  Serial.println();
  Serial.println("DARKROOM COMPANION");
  Serial.println("MILESTONE 8B READY");
  Serial.println("--------------------");

  printModeStatus();
  printSoftwareMode();
  printTime();

  updateDisplay();
}

// ---------- MAIN LOOP ----------

void loop() {

  updateModeSelector();

  // Restore normal display after calculator warning.
  if (calculatorWarningActive &&
    millis() - calculatorWarningStart >= CALCULATOR_WARNING_MS) {

  calculatorWarningActive = false;
  updateDisplay();
}

  // Dedicated software Mode button.
  if (buttonPressed(MODE_BUTTON, modeButton)) {
    cycleSoftwareMode();
  }

  // Encoders.
  readEncoder(
    LEFT_CLK,
    LEFT_DT,
    leftEncoder,
    true
  );

  readEncoder(
    RIGHT_CLK,
    RIGHT_DT,
    rightEncoder,
    false
  );

// Calculator encoder buttons.
if (softwareMode == SOFTWARE_CALCULATOR) {

  // Right encoder button: undo the most recently added operation.
  if (buttonPressed(RIGHT_SW, rightEncoderButton)) {
    undoLastOperation();
  }

  // Left encoder button: save operation.
  if (buttonPressed(LEFT_SW, leftEncoderButton)) {
    addOperation();
  }
}

  // Start / pause button.
  if (buttonPressed(START_BUTTON, startButton)) {
    toggleTimer();
  }

  updateTimer();
  updateBuzzer();
  updateRunLed();
}
