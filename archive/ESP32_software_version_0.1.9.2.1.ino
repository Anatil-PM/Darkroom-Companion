/*
  DARKROOM COMPANION — ESP32-S3 PORT
  Milestone 9.2.1 — Software version 0.1.9.2.1
  Preserves the Milestone 9.2 workflow while migrating to ESP32-S3 N8R2.

  SOFTWARE MODES: TIME -> F-STOP -> CALCULATOR -> TIME

  S3 PIN MAP (must match diagram.json):
    TFT: CS 10, D/C 9, SCK 12, MOSI 11, MISO 13
    microSD CS 14 (shared SPI bus)
    Left encoder: CLK 16, DT 17, SW 18
    Right encoder: CLK 21, DT 39, SW 40
    START: 41   MODE: 42
    Selector 1: 47   Selector 2: 2
    Running LED: 35   Countdown LEDs: 36, 37, 4
    Buzzer: 1

  Film recipes are loaded ONLY from /recipes.json on microSD.
  There is no embedded recipe database and no network dependency.
  Home Assistant / MQTT are optional future additions.
*/

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <math.h>
#include <SD.h>
#include <ArduinoJson.h>

// Film recipes are external only: loaded exclusively from /recipes.json on microSD.


// ---------- TFT ----------

#define TFT_CS 10
#define TFT_DC 9
#define SD_CS 14
#define SPI_SCK 12
#define SPI_MISO 13
#define SPI_MOSI 11

Adafruit_ILI9341 tft(TFT_CS, TFT_DC);

// ---------- PIN ASSIGNMENTS ----------

#define LEFT_CLK 16
#define LEFT_DT 17
#define LEFT_SW 18

#define RIGHT_CLK 21
#define RIGHT_DT 39
#define RIGHT_SW 40

#define START_BUTTON 41
#define MODE_BUTTON 42

#define RUN_LED 35
#define LED_3 36
#define LED_2 37
#define LED_1 38

#define BUZZER_PIN 1

#define MODE_SWITCH_1 47
#define MODE_SWITCH_2 48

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


// ---------- FILM DEVELOPMENT WORKFLOW (MILESTONE 9) ----------
// Recipe data is loaded from /recipes.json on microSD. The JSON file can
// be replaced without recompiling the firmware. Network services are optional.

struct AgitationEvent {
  unsigned long atSeconds;
  String prompt;
  bool confirmation;
};
struct WashStep { String instruction; };
struct FilmRecipe {
  String film, format, developer, dilution, stopName, stopMethod, fixerName;
  String agitationType, agitationPrompt, fixerAgitationType;
  int ei;
  unsigned long baseSeconds, agitationInitialSeconds, agitationIntervalSeconds;
  unsigned long agitationDurationSeconds, stopSeconds, fixSeconds;
  unsigned long fixerAgitationInitialSeconds, fixerAgitationIntervalSeconds, fixerAgitationDurationSeconds;
  int devBeepFrequency, devBeepDuration, fixBeepFrequency, fixBeepDuration;
  bool devBeepEnabled, fixBeepEnabled;
  int stopChanges;
  bool testRecipe;
  AgitationEvent agitationEvents[8]; int agitationEventCount;
  WashStep washSteps[8]; int washStepCount;
};
const int MAX_FILM_RECIPES = 32;
FilmRecipe filmRecipes[MAX_FILM_RECIPES];
int filmRecipeCount = 0;

enum FilmStage { FILM_SETUP, FILM_DEVELOP, FILM_AGITATION_CONFIRM,
  FILM_STOP_WAIT, FILM_STOP_RUNNING, FILM_FIX_WAIT, FILM_FIX_RUNNING,
  FILM_WASH_STEP, FILM_FINISHED };
FilmStage filmStage = FILM_SETUP;
String selectedFilm="", selectedFormat="", selectedDeveloper="", selectedStop="", selectedFixer="";
int selectedEI=0, selectedRecipeIndex=-1, selectedTemperatureC=20;
int filmSetupField=0; // Film, format, EI, developer, stop bath, fixer, temperature
int stopChangesCompleted=0, washStepIndex=0;
bool filmPromptActive=false, genericAgitationWindow=false;
bool lastAgitationWindow=false;
String activeAgitationPrompt="";
bool agitationEventsShown[8]={false};
unsigned long filmStageSeconds=0;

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

void updateFilmDisplay();
void loadFilmRecipes();
void buildFilmOptions();
void handleFilmEncoder(int direction);
void handleFilmRightButton();
void handleFilmLeftButton();
void handleFilmValue(int direction);
void drawFilmTime();
String timeMMSS(unsigned long ms);
void resolveSelectedRecipe();
void handleFilmStartButton();
void startFilmTimer(unsigned long seconds);
void handleFilmTimerComplete();
void updateFilmAgitation();
unsigned long calculateFilmDevelopmentSeconds();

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
  int previousS1 = -1;
  int previousS2 = -1;

  if (rawSwitch1 != previousS1 || rawSwitch2 != previousS2) {

  previousS1 = rawSwitch1;
  previousS2 = rawSwitch2;
}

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

        // Leaving Film mode during a timed processing stage pauses the
        // process timer rather than letting it run invisibly in another mode.
        if (currentMode == MODE_FILM && timerRunning) {
          timerRunning = false;
          stopBuzzer();
          Serial.println("FILM TIMER PAUSED: physical mode selector changed.");
        }

        currentMode = newMode;

        if (currentMode == MODE_FILM) {
          filmStage = FILM_SETUP;
          filmSetupField = 0;
          buildFilmOptions();
        }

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

  if (currentMode == MODE_FILM) {
    Serial.println("Film workflow uses its own setup and process screens.");
    return;
  }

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
      !timerRunning ||
      (currentMode == MODE_FILM && filmStage != FILM_DEVELOP && filmStage != FILM_FIX_RUNNING)) {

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

  tft.setTextColor(ILI9341_RED);
  tft.setTextSize(2);
  tft.setCursor(12, 8);
  tft.print("CALCULATOR");

  tft.setTextColor(ILI9341_RED);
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
  tft.setTextColor(ILI9341_RED);
  tft.print("EXPOSURE PLAN");

  tft.setTextColor(ILI9341_RED);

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
    tft.setTextColor(ILI9341_RED);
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

    tft.setTextColor(ILI9341_RED);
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

    tft.setTextColor(ILI9341_RED);
    tft.setCursor(12, 231);
    tft.print("PLAN FULL");

  }

}
void updateDisplay() {

  if (currentMode == MODE_FILM) {
    updateFilmDisplay();
    return;
  }

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID) {

    tft.fillScreen(ILI9341_BLACK);
    return;
  }

  // Show temporary calculator warning.
  if (calculatorWarningActive) {

    tft.fillScreen(ILI9341_BLACK);

    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    tft.setCursor(30, 90);
    tft.print(calculatorMessage);

    tft.setTextColor(ILI9341_RED);
    tft.setCursor(65, 125);
    tft.print("CALCULATOR MODE");

    return;
  }

    tft.fillScreen(ILI9341_BLACK);

    // Calculator has its own dedicated screen.
    if (softwareMode == SOFTWARE_CALCULATOR && currentMode != MODE_FILM) {
      updateCalculatorDisplay();
      return;
    }

  // Software mode heading.

  tft.fillScreen(ILI9341_BLACK);

  // Software mode heading.
  tft.setTextColor(ILI9341_RED);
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
  tft.setTextColor(ILI9341_RED);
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
  tft.setTextColor(ILI9341_RED);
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
  tft.setTextColor(ILI9341_RED);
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

  if (currentMode == MODE_FILM) { drawFilmTime(); return; }

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID) {
    return;
  }

  unsigned long tenths =
    (remainingMs + 99) / 100;

  tft.fillRect(15, 65, 290, 90, ILI9341_BLACK);

  tft.setTextColor(ILI9341_RED);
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

  if (currentMode == MODE_FILM) {
    if (timerRunning) { encoder.position = 0; return; }
    if (encoder.position >= 4 || encoder.position <= -4) {
      int direction = (encoder.position >= 4) ? 1 : -1;
      if (isLeft) handleFilmEncoder(direction); else handleFilmValue(direction);
      encoder.position = 0;
    }
    return;
  }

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

  if (currentMode == MODE_FILM) {
    handleFilmStartButton();
    return;
  }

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

  // Film stop baths are deliberately silent. Film development/fixer retain
  // only the final 3/2/1 countdown; quarter/half progress alerts are disabled.
  if (currentMode == MODE_FILM) {
    if (filmStage != FILM_DEVELOP && filmStage != FILM_FIX_RUNNING) return;
  } else if (totalMs >= 5000UL) {
    if (previousElapsed < totalMs / 4 && currentElapsed >= totalMs / 4) {
      queueBeeps(1, 1500, 100);
      Serial.println("QUARTER WAY");
    }
    if (previousElapsed < totalMs / 2 && currentElapsed >= totalMs / 2) {
      queueBeeps(2, 1500, 100);
      Serial.println("HALFWAY");
    }
    if (totalMs > 20000UL && previousElapsed < (totalMs * 3UL) / 4UL &&
        currentElapsed >= (totalMs * 3UL) / 4UL) {
      queueBeeps(3, 1500, 100);
      Serial.println("THREE QUARTERS WAY");
    }
  }

  for (int seconds = 3; seconds >= 1; seconds--) {
    unsigned long threshold = totalMs - seconds * 1000UL;
    if (totalMs > seconds * 1000UL && previousElapsed < threshold && currentElapsed >= threshold) {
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

    if (!(currentMode == MODE_FILM && filmStage == FILM_STOP_RUNNING)) {
      queueBeeps(1, 1200, 900);
    }

    Serial.println();
    Serial.println("TIMER COMPLETE");
    Serial.println("--------------------");

    if (currentMode == MODE_FILM) {
      handleFilmTimerComplete();
    }

    lastDisplayedTenth = -1;

    updateRunLed();
    updateDisplay();

    return;
  }

  remainingMs -= delta;
  elapsedMs += delta;

  checkAlerts(previousElapsed, elapsedMs);

  int tenth = (currentMode == MODE_FILM) ? (int)((remainingMs + 999) / 1000) : (int)((remainingMs + 99) / 100);

  if (tenth != lastDisplayedTenth) {

    lastDisplayedTenth = tenth;

    printTime();
    updateDisplayTime();
  }

  updateCountdownLeds();
}

// ---------- SERIAL DISPLAY ----------

void printTime() {

  if (currentMode == MODE_FILM) { Serial.println(timeMMSS(remainingMs)); return; }

  unsigned long tenths =
    (remainingMs + 99) / 100;

  Serial.print(tenths / 10);
  Serial.print(".");
  Serial.print(tenths % 10);
  Serial.println(" seconds");
}


// ---------- RECIPE DATABASE / JSON PROCESS ENGINE ----------

void clearRecipe(FilmRecipe &r) {
  r.film=""; r.format=""; r.developer=""; r.dilution="";
  r.stopName="None"; r.stopMethod="none"; r.fixerName="None";
  r.agitationType="none"; r.agitationPrompt=""; r.fixerAgitationType="none";
  r.ei=0; r.baseSeconds=0; r.agitationInitialSeconds=0;
  r.agitationIntervalSeconds=0; r.agitationDurationSeconds=0;
  r.fixerAgitationInitialSeconds=60; r.fixerAgitationIntervalSeconds=60; r.fixerAgitationDurationSeconds=10;
  r.devBeepEnabled=true; r.fixBeepEnabled=true; r.devBeepFrequency=1800; r.fixBeepFrequency=1800;
  r.devBeepDuration=100; r.fixBeepDuration=100;
  r.stopSeconds=0; r.fixSeconds=0; r.stopChanges=0; r.testRecipe=false;
  r.agitationEventCount=0; r.washStepCount=0;
}

void clearRecipeDatabase() {
  filmRecipeCount=0;
  selectedRecipeIndex=-1;
  selectedFilm="";
  selectedFormat="";
  selectedDeveloper="";
  selectedStop="";
  selectedFixer="";
  selectedEI=0;
}

bool sameDefault(JsonObject d, FilmRecipe &r) {
  return !d.isNull() && String(d["film"] | "") == r.film && String(d["format"] | "") == r.format && (int)(d["ei"] | 0)==r.ei;
}

void loadFilmRecipes() {
  clearRecipeDatabase();

  // The TFT and microSD share one SPI bus but have independent chip-selects.
  // Keep the display deselected while the SD card is initialised/read.
  digitalWrite(TFT_CS, HIGH);
  digitalWrite(SD_CS, HIGH);

  if (!SD.begin(SD_CS, SPI, 4000000)) {
    Serial.println("ERROR: microSD initialisation failed. Insert a readable FAT16/FAT32 card with /recipes.json.");
    Serial.println("Film workflow unavailable; no embedded recipe fallback exists.");
    return;
  }

  Serial.println("microSD mounted.");
  if (!SD.exists("/recipes.json")) {
    Serial.println("ERROR: /recipes.json is absent from the microSD card.");
    Serial.println("Film workflow unavailable; no embedded recipe fallback exists.");
    return;
  }

  File file = SD.open("/recipes.json", FILE_READ);
  if (!file) {
    Serial.println("ERROR: cannot open /recipes.json on microSD.");
    return;
  }

  Serial.print("Reading microSD /recipes.json (bytes): ");
  Serial.println(file.size());

  DynamicJsonDocument doc(32768);
  DeserializationError err = deserializeJson(doc, file);
  file.close();
  if (err) {
    Serial.print("ERROR parsing recipes.json: ");
    Serial.println(err.c_str());
    return;
  }

  JsonArray recipes = doc["recipes"].as<JsonArray>();
  if (recipes.isNull()) {
    Serial.println("ERROR: missing recipes[] array in /recipes.json.");
    return;
  }

  for (JsonObject item : recipes) {
    if (filmRecipeCount >= MAX_FILM_RECIPES) break;
    FilmRecipe &r = filmRecipes[filmRecipeCount];
    clearRecipe(r);
    r.film = item["film"] | "";
    r.format = item["format"] | "";
    r.ei = item["ei"] | 0;
    r.developer = item["developer"] | "";
    r.dilution = item["dilution"] | "";
    r.baseSeconds = item["development_seconds"] | 0UL;
    if (!r.film.length() || !r.format.length() || !r.developer.length() || r.ei <= 0 || r.baseSeconds == 0) {
      Serial.println("Skipping invalid recipe: missing core fields.");
      continue;
    }

    JsonObject ag = item["agitation"].as<JsonObject>();
    r.agitationType = ag["type"] | "ilford_standard";
    r.agitationPrompt = ag["prompt"] | "";
    r.agitationInitialSeconds = ag["initial_seconds"] | 60UL;
    r.agitationIntervalSeconds = ag["interval_seconds"] | 60UL;
    r.agitationDurationSeconds = ag["duration_seconds"] | 10UL;
    JsonObject devBeep = ag["attention_beep"].as<JsonObject>();
    r.devBeepEnabled = devBeep["enabled"] | true;
    r.devBeepFrequency = devBeep["frequency_hz"] | 1800;
    r.devBeepDuration = devBeep["duration_ms"] | 100;
    JsonArray events = ag["events"].as<JsonArray>();
    for (JsonObject ev : events) if (r.agitationEventCount < 8) {
      int n = r.agitationEventCount++;
      r.agitationEvents[n].atSeconds = ev["at_seconds"] | 0UL;
      r.agitationEvents[n].prompt = ev["prompt"] | "Agitate";
      r.agitationEvents[n].confirmation = ev["confirmation"] | true;
    }

    JsonObject st = item["stop_bath"].as<JsonObject>();
    r.stopName = st["name"] | "None";
    r.stopMethod = st["method"] | "none";
    r.stopSeconds = st["duration_seconds"] | 0UL;
    r.stopChanges = st["changes"] | 0;
    JsonObject fx = item["fixer"].as<JsonObject>();
    r.fixerName = fx["name"] | "None";
    r.fixSeconds = fx["duration_seconds"] | 0UL;
    JsonObject fixAg = fx["agitation"].as<JsonObject>();
    r.fixerAgitationType = fixAg["type"] | "ilford_standard";
    r.fixerAgitationInitialSeconds = fixAg["initial_seconds"] | 60UL;
    r.fixerAgitationIntervalSeconds = fixAg["interval_seconds"] | 60UL;
    r.fixerAgitationDurationSeconds = fixAg["duration_seconds"] | 10UL;
    JsonObject fixBeep = fixAg["attention_beep"].as<JsonObject>();
    r.fixBeepEnabled = fixBeep["enabled"] | true;
    r.fixBeepFrequency = fixBeep["frequency_hz"] | 1800;
    r.fixBeepDuration = fixBeep["duration_ms"] | 100;
    JsonArray wash = item["wash"].as<JsonArray>();
    for (JsonVariant step : wash) if (r.washStepCount < 8)
      r.washSteps[r.washStepCount++].instruction = step.as<String>();
    r.testRecipe = item["test_recipe"] | false;
    filmRecipeCount++;
  }

  if (filmRecipeCount == 0) {
    Serial.println("ERROR: no valid recipes loaded from microSD /recipes.json. Film workflow unavailable.");
    return;
  }

  Serial.print("SUCCESS: loaded ");
  Serial.print(filmRecipeCount);
  Serial.println(" valid recipes from microSD /recipes.json");

  JsonObject def = doc["default_recipe"].as<JsonObject>();
  bool matched = false;
  for (int i = 0; i < filmRecipeCount; i++) if (sameDefault(def, filmRecipes[i])) {
    selectedFilm = filmRecipes[i].film;
    selectedFormat = filmRecipes[i].format;
    selectedEI = filmRecipes[i].ei;
    selectedDeveloper = filmRecipes[i].developer;
    selectedStop = filmRecipes[i].stopName;
    selectedFixer = filmRecipes[i].fixerName;
    selectedRecipeIndex = i;
    matched = true;
    break;
  }
  if (matched) Serial.println("Default recipe matched and selected.");
  else if (!def.isNull()) Serial.println("WARNING: default_recipe did not match a valid recipe; selecting first recipe.");
  if (!matched) {
    FilmRecipe &r = filmRecipes[0];
    selectedFilm = r.film;
    selectedFormat = r.format;
    selectedEI = r.ei;
    selectedDeveloper = r.developer;
    selectedStop = r.stopName;
    selectedFixer = r.fixerName;
    selectedRecipeIndex = 0;
  }
}

bool recipeMatchesThrough(const FilmRecipe &r,int field) {
  if(field>=1 && r.film!=selectedFilm) return false;
  if(field>=2 && r.format!=selectedFormat) return false;
  if(field>=3 && r.ei!=selectedEI) return false;
  if(field>=4 && r.developer!=selectedDeveloper) return false;
  if(field>=5 && r.stopName!=selectedStop) return false;
  return true;
}
String fieldValue(const FilmRecipe &r,int f) {
  switch(f) { case 0:return r.film; case 1:return r.format; case 2:return String(r.ei); case 3:return r.developer; case 4:return r.stopName; case 5:return r.fixerName; }
  return "";
}
int fieldOptionCount(int field) {
  int count=0; String seen[32];
  for(int i=0;i<filmRecipeCount;i++) if(recipeMatchesThrough(filmRecipes[i],field)) {
    String v=fieldValue(filmRecipes[i],field); bool exists=false;
    for(int j=0;j<count;j++) if(seen[j]==v) exists=true;
    if(!exists && count<32) seen[count++]=v;
  }
  return count;
}
String fieldOption(int field,int index) {
  int count=0; String seen[32];
  for(int i=0;i<filmRecipeCount;i++) if(recipeMatchesThrough(filmRecipes[i],field)) {
    String v=fieldValue(filmRecipes[i],field); bool exists=false;
    for(int j=0;j<count;j++) if(seen[j]==v) exists=true;
    if(!exists && count<32) { if(count==index) return v; seen[count++]=v; }
  }
  return "";
}
String currentFieldValue(int f) {
  switch(f) { case 0:return selectedFilm; case 1:return selectedFormat; case 2:return String(selectedEI); case 3:return selectedDeveloper; case 4:return selectedStop; case 5:return selectedFixer; }
  return "";
}
void setFieldValue(int f,String v) {
  switch(f) { case 0:selectedFilm=v;break; case 1:selectedFormat=v;break; case 2:selectedEI=v.toInt();break; case 3:selectedDeveloper=v;break; case 4:selectedStop=v;break; case 5:selectedFixer=v;break; }
}
void resolveSelectedRecipe() {
  selectedRecipeIndex=-1;
  for(int i=0;i<filmRecipeCount;i++) {
    FilmRecipe &r=filmRecipes[i];
    if(r.film==selectedFilm && r.format==selectedFormat && r.ei==selectedEI && r.developer==selectedDeveloper && r.stopName==selectedStop && r.fixerName==selectedFixer) { selectedRecipeIndex=i; break; }
  }
  if(selectedRecipeIndex<0) Serial.println("WARNING: selected parameter combination has no complete recipe.");
}
void buildFilmOptions() { resolveSelectedRecipe(); }

void handleFilmEncoder(int direction) {
  if(filmStage!=FILM_SETUP || timerRunning) return;
  filmSetupField += direction; if(filmSetupField<0) filmSetupField=6; if(filmSetupField>6) filmSetupField=0;
  updateDisplay();
}
void handleFilmRightButton() {
  if(currentMode!=MODE_FILM) return;
  if(filmStage==FILM_AGITATION_CONFIRM) {
    filmPromptActive=false; activeAgitationPrompt="";
    if(selectedRecipeIndex>=0) {
      FilmRecipe &r=filmRecipes[selectedRecipeIndex];
      if(r.stopMethod!="none" && r.stopChanges>0) filmStage=FILM_STOP_WAIT;
      else if(r.fixSeconds>0) filmStage=FILM_FIX_WAIT;
      else if(r.washStepCount>0) { filmStage=FILM_WASH_STEP; washStepIndex=0; }
      else filmStage=FILM_FINISHED;
    }
    updateDisplay(); Serial.println("Agitation confirmation accepted."); return;
  }
  if(filmStage==FILM_DEVELOP && filmPromptActive) {
    filmPromptActive=false; activeAgitationPrompt="";
    if(selectedRecipeIndex>=0 && filmRecipes[selectedRecipeIndex].devBeepEnabled)
      queueBeeps(1,filmRecipes[selectedRecipeIndex].devBeepFrequency,filmRecipes[selectedRecipeIndex].devBeepDuration);
    updateDisplay(); Serial.println("Agitation event confirmed."); return;
  }
  // In setup, values are changed by rotating the RIGHT encoder, not pressing it.
}
void handleFilmValue(int direction) {
  if(filmStage!=FILM_SETUP || timerRunning) return;
  if(filmSetupField==6) {
    selectedTemperatureC += direction;
    if(selectedTemperatureC<14) selectedTemperatureC=24;
    if(selectedTemperatureC>24) selectedTemperatureC=14;
    updateDisplay();
    return;
  }
  int n=fieldOptionCount(filmSetupField); if(n<=1) return;
  String old=currentFieldValue(filmSetupField); int idx=0;
  for(int i=0;i<n;i++) if(fieldOption(filmSetupField,i)==old) idx=i;
  int nextIndex=(idx+direction+n)%n;
  setFieldValue(filmSetupField,fieldOption(filmSetupField,nextIndex));
  int match=-1;
  for(int i=0;i<filmRecipeCount;i++) if(recipeMatchesThrough(filmRecipes[i],filmSetupField) && fieldValue(filmRecipes[i],filmSetupField)==currentFieldValue(filmSetupField)) { match=i; break; }
  if(match>=0) {
    selectedRecipeIndex=match; FilmRecipe &r=filmRecipes[match];
    selectedFilm=r.film; selectedFormat=r.format; selectedEI=r.ei; selectedDeveloper=r.developer; selectedStop=r.stopName; selectedFixer=r.fixerName;
  } else setFieldValue(filmSetupField,old);
  resolveSelectedRecipe(); updateDisplay();
}
void handleFilmLeftButton() { /* no action required in setup */ }

unsigned long calculateFilmDevelopmentSeconds() { return selectedRecipeIndex<0?0:filmRecipes[selectedRecipeIndex].baseSeconds; }
void startFilmTimer(unsigned long seconds) {
  configuredExposureMs=seconds*1000UL; remainingMs=configuredExposureMs; elapsedMs=0; lastTick=millis(); timerRunning=true; lastDisplayedTenth=-1;
  genericAgitationWindow=false; lastAgitationWindow=false;
  stopBuzzer();
  // The recipe-configured agitation-window transition supplies the start cue.
  updateCountdownLeds(); updateRunLed(); updateDisplay();
}
void handleFilmStartButton() {
  if(filmStage==FILM_SETUP) {
    resolveSelectedRecipe();
    if(selectedRecipeIndex<0) { Serial.println("No complete matching recipe. Check selected fields."); return; }
    if(selectedTemperatureC!=20) { Serial.println("Temperature compensation is not yet enabled. Select 20C."); return; }
    FilmRecipe &r=filmRecipes[selectedRecipeIndex]; filmStage=FILM_DEVELOP; filmPromptActive=false; genericAgitationWindow=false; lastAgitationWindow=false; stopChangesCompleted=0; washStepIndex=0;
    for(int i=0;i<8;i++) agitationEventsShown[i]=false;
    Serial.println("FILM DEVELOPMENT STARTED"); Serial.print("Recipe: "); Serial.print(r.film); Serial.print(" / "); Serial.print(r.format); Serial.print(" / EI "); Serial.println(r.ei);
    startFilmTimer(r.baseSeconds); return;
  }
  if(filmStage==FILM_AGITATION_CONFIRM) { handleFilmRightButton(); return; }
  if(filmStage==FILM_STOP_WAIT) { filmStage=FILM_STOP_RUNNING; startFilmTimer(filmRecipes[selectedRecipeIndex].stopSeconds); return; }
  if(filmStage==FILM_FIX_WAIT) { filmStage=FILM_FIX_RUNNING; startFilmTimer(filmRecipes[selectedRecipeIndex].fixSeconds); return; }
  if(filmStage==FILM_WASH_STEP) { washStepIndex++; if(washStepIndex>=filmRecipes[selectedRecipeIndex].washStepCount) filmStage=FILM_FINISHED; updateDisplay(); return; }
  if(filmStage==FILM_FINISHED) { filmStage=FILM_SETUP; stopChangesCompleted=0; washStepIndex=0; updateDisplay(); return; }
  if(filmStage==FILM_DEVELOP || filmStage==FILM_FIX_RUNNING || filmStage==FILM_STOP_RUNNING) {
    if(timerRunning) { timerRunning=false; stopBuzzer(); Serial.println("FILM TIMER PAUSED"); }
    else if(remainingMs>0) { timerRunning=true; lastTick=millis(); Serial.println("FILM TIMER RESUMED"); }
    updateCountdownLeds(); updateRunLed(); updateDisplay();
  }
}
void handleFilmTimerComplete() {
  FilmRecipe &r=filmRecipes[selectedRecipeIndex];
  // If a timed stage ends during an agitation window, announce that the
  // prompt has ended before moving to the next process stage.
  bool customPromptWasActive = (filmStage == FILM_DEVELOP && filmPromptActive);
  if (genericAgitationWindow || customPromptWasActive) {
    bool enabled = (filmStage == FILM_DEVELOP) ? r.devBeepEnabled : r.fixBeepEnabled;
    int frequency = (filmStage == FILM_DEVELOP) ? r.devBeepFrequency : r.fixBeepFrequency;
    int duration = (filmStage == FILM_DEVELOP) ? r.devBeepDuration : r.fixBeepDuration;
    if (enabled) queueBeeps(1, frequency, duration);
  }
  genericAgitationWindow=false;
  lastAgitationWindow=false;
  filmPromptActive=false;
  activeAgitationPrompt="";
  if(filmStage==FILM_DEVELOP) {
    if(r.stopMethod!="none" && r.stopChanges>0) { filmStage=FILM_STOP_WAIT; stopChangesCompleted=0; Serial.println("DEVELOPMENT COMPLETE. Stop bath ready."); }
    else if(r.fixSeconds>0) { filmStage=FILM_FIX_WAIT; Serial.println("DEVELOPMENT COMPLETE. Fixer ready."); }
    else { filmStage=FILM_FINISHED; Serial.println("DEVELOPMENT COMPLETE. Process finished."); }
  } else if(filmStage==FILM_STOP_RUNNING) {
    stopChangesCompleted++;
    if(stopChangesCompleted>=r.stopChanges) filmStage=(r.fixSeconds>0?FILM_FIX_WAIT:(r.washStepCount?FILM_WASH_STEP:FILM_FINISHED));
    else filmStage=FILM_STOP_WAIT;
  } else if(filmStage==FILM_FIX_RUNNING) {
    washStepIndex=0; filmStage=r.washStepCount?FILM_WASH_STEP:FILM_FINISHED; Serial.println("FIX COMPLETE.");
  }
  updateDisplay();
}
void updateFilmAgitation() {
  if (!timerRunning || selectedRecipeIndex < 0) return;
  bool isDeveloper = (filmStage == FILM_DEVELOP);
  bool isFixer = (filmStage == FILM_FIX_RUNNING);
  if (!isDeveloper && !isFixer) return;

  FilmRecipe &r = filmRecipes[selectedRecipeIndex];
  String type = isDeveloper ? r.agitationType : r.fixerAgitationType;
  unsigned long initial = (isDeveloper ? r.agitationInitialSeconds : r.fixerAgitationInitialSeconds) * 1000UL;
  unsigned long interval = (isDeveloper ? r.agitationIntervalSeconds : r.fixerAgitationIntervalSeconds) * 1000UL;
  unsigned long duration = (isDeveloper ? r.agitationDurationSeconds : r.fixerAgitationDurationSeconds) * 1000UL;
  bool enabled = isDeveloper ? r.devBeepEnabled : r.fixBeepEnabled;
  int frequency = isDeveloper ? r.devBeepFrequency : r.fixBeepFrequency;
  int beepDuration = isDeveloper ? r.devBeepDuration : r.fixBeepDuration;

  bool wasWindow = genericAgitationWindow;
  if (type == "ilford_standard") {
    if (elapsedMs < initial) genericAgitationWindow = true;
    else genericAgitationWindow = (interval > 0 && elapsedMs >= initial &&
      (elapsedMs % interval) >= (interval - duration) && (elapsedMs % interval) < interval);
  } else if (type == "zone_custom") {
    genericAgitationWindow = (elapsedMs < initial);
  } else genericAgitationWindow = false;

  if (wasWindow != genericAgitationWindow) {
    if (enabled) queueBeeps(1, frequency, beepDuration);
    updateDisplay();
    Serial.println(genericAgitationWindow ? "AGITATION PROMPT ON" : "AGITATION PROMPT OFF");
  }
  lastAgitationWindow = genericAgitationWindow;

  // Custom timed prompts are development-only and remain dismissible with RIGHT.
  if (isDeveloper) {
    for (int i=0; i<r.agitationEventCount; i++) {
      if (!agitationEventsShown[i] && elapsedMs >= r.agitationEvents[i].atSeconds*1000UL) {
        agitationEventsShown[i]=true;
        filmPromptActive=true;
        activeAgitationPrompt=r.agitationEvents[i].prompt;
        if (enabled) queueBeeps(1, frequency, beepDuration);
        updateDisplay();
        Serial.print("AGITATION: "); Serial.println(activeAgitationPrompt);
        break;
      }
    }
  }
}

// ---------- FILM TFT DISPLAY ----------
String timeMMSS(unsigned long ms) {
  unsigned long sec=(ms+999UL)/1000UL; char b[16]; snprintf(b,sizeof(b),"%lu:%02lu",sec/60,sec%60); return String(b);
}
void drawFilmTime() {
  tft.fillRect(10,68,300,78,ILI9341_BLACK);
  bool showPrompt = (filmStage == FILM_DEVELOP || filmStage == FILM_FIX_RUNNING) &&
                    (genericAgitationWindow || filmPromptActive);
  if (showPrompt) {
    String message = filmPromptActive ? activeAgitationPrompt : "AGITATE NOW";
    tft.setTextColor(ILI9341_YELLOW);
    tft.setTextSize(3);
    int16_t x1,y1; uint16_t w,h;
    tft.getTextBounds(message,0,0,&x1,&y1,&w,&h);
    int x=(320-(int)w)/2; if(x<4) x=4;
    tft.setCursor(x,91); tft.print(message);
  } else {
    tft.setTextColor(ILI9341_WHITE); tft.setTextSize(5); tft.setCursor(24,82); tft.print(timeMMSS(remainingMs));
  }
}
void updateFilmDisplay() {
  tft.fillScreen(ILI9341_BLACK); tft.setTextColor(ILI9341_GREEN); tft.setTextSize(2); tft.setCursor(8,5); tft.print("FILM WORKFLOW");
  if(filmStage==FILM_SETUP) {
    if(filmRecipeCount==0) {
      tft.setTextColor(ILI9341_RED); tft.setTextSize(2); tft.setCursor(12,70); tft.print("NO RECIPE DATABASE");
      tft.setTextColor(ILI9341_WHITE); tft.setTextSize(1); tft.setCursor(12,105); tft.print("Insert microSD containing /recipes.json.");
      return;
    }
    const char *labels[7]={"Film","Format","EI","Developer","Stop bath","Fixer","Temp"};
    String devDisplay=selectedDeveloper; if(selectedRecipeIndex>=0) devDisplay += " " + filmRecipes[selectedRecipeIndex].dilution;
    String vals[7]={selectedFilm,selectedFormat,String(selectedEI),devDisplay,selectedStop,selectedFixer,String(selectedTemperatureC)+" C"};
    tft.setTextSize(2);
    for(int i=0;i<7;i++) { int y=36+i*25; if(i==filmSetupField) { tft.fillRect(4,y-2,312,23,ILI9341_DARKCYAN); tft.setTextColor(ILI9341_YELLOW); } else tft.setTextColor(ILI9341_WHITE);
      tft.setCursor(10,y); tft.print(labels[i]); tft.setCursor(132,y); tft.print(vals[i].substring(0,19)); }
    tft.setTextSize(1); tft.setTextColor(ILI9341_CYAN); tft.setCursor(8,216);
    if(selectedRecipeIndex>=0) { FilmRecipe &r=filmRecipes[selectedRecipeIndex]; tft.print("DEV "); tft.print(timeMMSS(r.baseSeconds*1000UL)); tft.print("  FIX "); tft.print(timeMMSS(r.fixSeconds*1000UL)); }
    else tft.print("NO MATCHING RECIPE");
    tft.setTextColor(ILI9341_YELLOW); tft.setCursor(8,231); tft.print("LEFT: select  RIGHT: change  START: go"); return;
  }
  if(selectedRecipeIndex<0) return;
  FilmRecipe &r=filmRecipes[selectedRecipeIndex]; tft.setTextColor(ILI9341_CYAN); tft.setTextSize(1); tft.setCursor(8,28); tft.print(r.film); tft.print(" / "); tft.print(r.developer);

  // Dedicated development pause screen. remainingMs is the timer's
  // authoritative preserved value; this display does not alter timer state.
  if (filmStage == FILM_DEVELOP && !timerRunning) {
    const char *pausedTitle = "DEVELOPMENT PAUSED";
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(2);
    int16_t bx, by; uint16_t bw, bh;
    tft.getTextBounds(pausedTitle, 0, 0, &bx, &by, &bw, &bh);
    tft.setCursor((320 - (int)bw) / 2, 58);
    tft.print(pausedTitle);

    const char *remainingLabel = "TIME REMAINING";
    tft.setTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.getTextBounds(remainingLabel, 0, 0, &bx, &by, &bw, &bh);
    tft.setCursor((320 - (int)bw) / 2, 100);
    tft.print(remainingLabel);

    String remainingText = timeMMSS(remainingMs);
    tft.setTextColor(ILI9341_WHITE);
    tft.setTextSize(5);
    tft.getTextBounds(remainingText, 0, 0, &bx, &by, &bw, &bh);
    tft.setCursor((320 - (int)bw) / 2, 132);
    tft.print(remainingText);

    tft.setTextColor(ILI9341_YELLOW);
    tft.setTextSize(1);
    tft.setCursor(8, 202);
    tft.print("START: resume development");
    return;
  }

  tft.setTextSize(2); tft.setTextColor(ILI9341_WHITE); tft.setCursor(8,48);
  if(filmStage==FILM_DEVELOP) tft.print("DEVELOPING");
  else if(filmStage==FILM_AGITATION_CONFIRM) { tft.print(r.agitationPrompt.length()?r.agitationPrompt:"AGITATION COMPLETE?"); }
  else if(filmStage==FILM_STOP_WAIT||filmStage==FILM_STOP_RUNNING) tft.print(r.stopName);
  else if(filmStage==FILM_FIX_WAIT||filmStage==FILM_FIX_RUNNING) tft.print(r.fixerName);
  else if(filmStage==FILM_WASH_STEP) tft.print("WASH"); else tft.print("PROCESS COMPLETE");
  if(filmStage==FILM_DEVELOP||filmStage==FILM_STOP_RUNNING||filmStage==FILM_FIX_RUNNING) drawFilmTime();
  tft.setTextSize(1); tft.setTextColor(ILI9341_YELLOW); tft.setCursor(8,172);
  if(filmStage==FILM_DEVELOP) { if(filmPromptActive) tft.print("RIGHT: confirm timed instruction"); else if(genericAgitationWindow) tft.print("Agitation window active"); else tft.print("START: pause / resume"); }
  else if(filmStage==FILM_AGITATION_CONFIRM) tft.print("RIGHT encoder or START: confirm");
  else if(filmStage==FILM_STOP_WAIT) { tft.print("CHANGE "); tft.print(stopChangesCompleted+1); tft.print(" / "); tft.print(r.stopChanges); tft.print("  START: begin"); }
  else if(filmStage==FILM_FIX_WAIT) tft.print("START: begin fixer timer");
  else if(filmStage==FILM_FIX_RUNNING) { if(genericAgitationWindow) tft.print("Agitation window active"); else tft.print("START: pause / resume"); }
  else if(filmStage==FILM_WASH_STEP) { tft.print(r.washSteps[washStepIndex].instruction); tft.print("  START: confirm"); }
  else if(filmStage==FILM_FINISHED) tft.print("START: new film");
  else tft.print("START: pause / resume");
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

  pinMode(RIGHT_SW, INPUT_PULLUP);

  // Buttons
  pinMode(START_BUTTON, INPUT_PULLUP);

  pinMode(MODE_BUTTON, INPUT_PULLUP);

  // LEDs and buzzer
  pinMode(RUN_LED, OUTPUT);
  pinMode(LED_3, OUTPUT);
  pinMode(LED_2, OUTPUT);
  pinMode(LED_1, OUTPUT);

  pinMode(BUZZER_PIN, OUTPUT);

  // Physical mode selector
  // Both selector inputs are driven by SPDT switches to GND or 3V3.
  pinMode(MODE_SWITCH_1, INPUT);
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

  // Initialise the shared TFT / microSD SPI bus using the S3 pin map.
  pinMode(TFT_CS, OUTPUT);
  pinMode(SD_CS, OUTPUT);
  digitalWrite(TFT_CS, HIGH);
  digitalWrite(SD_CS, HIGH);
  SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI, TFT_CS);

  tft.begin();

  tft.setRotation(1);

  // Read initial physical selector position.
  stableSwitch1 = digitalRead(MODE_SWITCH_1);
  stableSwitch2 = digitalRead(MODE_SWITCH_2);

  candidateSwitch1 = stableSwitch1;
  candidateSwitch2 = stableSwitch2;

  currentMode =
    determineMode(stableSwitch1, stableSwitch2);

  lastModeChange = millis();

  // Mount microSD and load the external editable film recipe database.
  loadFilmRecipes();
  if (currentMode == MODE_FILM) buildFilmOptions();

  // Initialise exposure.
  refreshExposure();

  Serial.println();
  Serial.println("DARKROOM COMPANION");
  Serial.println("S3 PORT — FILM WORKFLOW READY");
  Serial.println("--------------------");

  printModeStatus();
  printSoftwareMode();
  printTime();

  updateDisplay();
}

// ---------- MAIN LOOP ----------

void loop() {

  // Keep encoder polling continuous; do not add a blocking delay here.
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
if (softwareMode == SOFTWARE_CALCULATOR && currentMode != MODE_FILM) {

  // Right encoder button: undo the most recently added operation.
  if (buttonPressed(RIGHT_SW, rightEncoderButton)) {
    undoLastOperation();
  }

  // Left encoder button: save operation.
  if (buttonPressed(LEFT_SW, leftEncoderButton)) {
    addOperation();
  }
}

  // In Film mode, right encoder button confirms timed prompts; encoder rotation edits setup fields.
  if (currentMode == MODE_FILM) {
    if (buttonPressed(RIGHT_SW, rightEncoderButton)) handleFilmRightButton();
  }

  // Start / pause button.
  if (buttonPressed(START_BUTTON, startButton)) {
    toggleTimer();
  }

  updateTimer();
  if (currentMode == MODE_FILM) updateFilmAgitation();
  updateBuzzer();
  updateRunLed();
}
