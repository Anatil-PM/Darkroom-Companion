/*
  DARKROOM COMPANION — ESP32-S3 PORT
  Version 0.1.12.1 — timing and display scheduling changes to 0.1.12.0.
    - Screen drawing is deferred to the end of loop().
    - Timer start/resume draws first; pause banks elapsed time.
    - Calibration factor cached (no SD read per redraw).

  SOFTWARE MODES: TIME -> F-STOP -> CALCULATOR -> TIME

  S3 PIN MAP (must match diagram.json):
    TFT: CS 10, D/C 9, SCK 12, MOSI 11, MISO 13
    microSD CS 14 (shared SPI bus)
    Left encoder: CLK 16, DT 17, SW 18
    Right encoder: CLK 21, DT 39, SW 40
    START: 41   MODE: 42
    Selector 1: 47   Selector 2: 48
    Running LED: 35   Countdown LEDs: 36, 37, 38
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
#include "FilmRecipe.h"  // Keep custom recipe types visible to Arduino auto-generated prototypes.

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

// ---------- DEFERRED DRAWING ----------

bool screenDirty = false;     // redraw the whole screen
bool filmPanelDirty = false;  // redraw film prompt/time and status line
bool timeDirty = false;       // redraw timer digits only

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

// ---------- CALCULATOR SUBSECTIONS / F-STOP TEST STRIP ----------

enum CalculatorSection {
  CALC_DODGE_BURN,
  CALC_FSTOP_TEST_STRIP,
  CALC_CONTRAST_TEST_STRIP,
  CALC_ENLARGER_PAPER
};

// Remember the last menu selection while powered.
CalculatorSection lastCalculatorSection = CALC_DODGE_BURN;

// Configuration manager / active enlarger and paper selection.
enum ConfigScreen { CONFIG_SCREEN_NONE, CONFIG_SCREEN_ACTIVE, CONFIG_SCREEN_MENU,
  CONFIG_SCREEN_PROFILES, CONFIG_SCREEN_EDIT, CONFIG_SCREEN_DELETE_CONFIRM };
enum ConfigCategory { CONFIG_ENLARGERS, CONFIG_PAPERS, CONFIG_FILTRATION, CONFIG_OVERRIDES };
ConfigScreen configScreen = CONFIG_SCREEN_NONE;
ConfigCategory configCategory = CONFIG_ENLARGERS;
int configMenuSelection = 0;
int configProfileSelection = 0;
int configActionSelection = 0;
int configEditField = 0;
int configNameCharIndex = 0;
int configActiveField = 0; // 0 enlarger, 1 paper, 2 filtration
bool configDirty = false;
String configStatus = "";
const char *CONFIG_GRADES[11] = {"00","0","0.5","1","1.5","2","2.5","3","3.5","4","4.5"};
const char *CONFIG_GRADES_LAST = "5";

// Calculator exposure grade selection.
// Starts at grade 2; shared by Dodge & Burn and F-Stop Test Strip.
const char *CALCULATOR_GRADES[12] = {
  "00", "0", "0.5", "1", "1.5", "2",
  "2.5", "3", "3.5", "4", "4.5", "5"
};
int calculatorGradeIndex = 5;  // Default grade 2

// Cached calibration factor. -1 means reload from SD.
double cachedFactor = 1.0;
int cachedGrade = -1;

// Right encoder short/long press tracking in calculator screens.
bool calculatorRightPressActive = false;
bool calculatorRightLongHandled = false;
unsigned long calculatorRightPressStarted = 0;
int calculatorRightLastRawState = HIGH;
int calculatorRightStableState = HIGH;
unsigned long calculatorRightLastChange = 0;

enum FStopScreen {
  FSTOP_SCREEN_MENU,
  FSTOP_SCREEN_SETUP,
  FSTOP_SCREEN_ACTIVE,
  FSTOP_SCREEN_EXPOSURE_CONFIRM,
  FSTOP_SCREEN_UNDO_CONFIRM,
  FSTOP_SCREEN_NEW_CONFIRM,
  FSTOP_SCREEN_COMPLETE
};

FStopScreen fstopScreen = FSTOP_SCREEN_MENU;
bool fstopEntered = false;
int fstopSelectedStep = 0;       // Start at step 1; step 4 is the baseline target.
int fstopIntervalIndex = 1;       // 0.25, 0.5, or 1 stop; default 0.5.
const double fstopIntervals[3] = {0.25, 0.5, 1.0};
double fstopTargets[7] = {0};
double fstopAdditional[7] = {0};
bool fstopCompleted[7] = {false};
unsigned long fstopAttemptRemainingMs[7] = {0};
unsigned long fstopAttemptElapsedMs[7] = {0};
bool fstopAttemptInitialised[7] = {false};
bool fstopAwaitingConfirmation = false;
int fstopUndoStep = -1;
unsigned long fstopModePressStarted = 0;
bool fstopModeLongHandled = false;
bool fstopModeRawPressed = false;

// ---------- PHYSICAL MODES ----------

enum OperatingMode {
  MODE_BW,
  MODE_COLOUR,
  MODE_FILM,
  MODE_INVALID
};

OperatingMode currentMode;

// B&W paper mode uses red for every TFT text element. Film retains its
// established colour palette; colour/invalid modes blank the TFT upstream.
void setDisplayTextColor(uint16_t color) {
  tft.setTextColor(currentMode == MODE_BW ? ILI9341_RED : color);
}

int stableSwitch1;
int stableSwitch2;

int candidateSwitch1;
int candidateSwitch2;

unsigned long lastModeChange = 0;

// ---------- FILM DEVELOPMENT WORKFLOW (MILESTONE 9) ----------
// Recipe data is loaded from /recipes.json on microSD. The JSON file can
// be replaced without recompiling the firmware. Network services are optional.

const int MAX_FILM_RECIPES = 32;
FilmRecipe filmRecipes[MAX_FILM_RECIPES];
int filmRecipeCount = 0;

// ---------- DARKROOM SETUP DATABASE ----------
// Loaded independently from /darkroom_setup.json on the same microSD card.
String activeEnlargerId = "";
String activePaperId = "";
String activeFiltrationId = "";
String activeEnlargerName = "";
String activePaperName = "";
String activeFiltrationName = "";
bool darkroomSetupLoaded = false;

enum FilmStage { FILM_SETUP, FILM_DEVELOP, FILM_AGITATION_CONFIRM,
  FILM_STOP_WAIT, FILM_STOP_RUNNING, FILM_FIX_WAIT, FILM_FIX_RUNNING,
  FILM_WASH_STEP, FILM_FINISHED };
FilmStage filmStage = FILM_SETUP;
String selectedFilm="", selectedFormat="", selectedDeveloper="", selectedStop="", selectedFixer="";
int selectedEI=0, selectedRecipeIndex=-1, selectedTemperatureC=20;
int filmSetupField=0; // Film, format, EI, developer, stop bath, fixer, temperature

// Ilford temperature-compensation chart (April 2002), indexed by the
// 20C reference-time rows 4:00..25:00 in 30-second increments.
// Zero means the printed chart has no value for that cell.
const uint8_t ILFORD_TEMPS[8] = {18,19,20,21,22,24,25,27};
const uint16_t ILFORD_CHART_SECONDS[8][43] = {
  {300,330,360,390,435,480,525,555,585,630,675,705,750,780,825,855,885,915,960,1005,1035,1065,1110,1155,1185,1230,1260,1305,1335,1365,1410,1455,1485,1515,1560,1590,1635,1665,1695,1725,1785,1815,1845},
  {270,300,330,360,390,435,465,495,525,570,600,630,675,705,735,765,795,825,870,900,930,960,1005,1035,1065,1110,1140,1170,1200,1230,1260,1305,1335,1365,1410,1425,1470,1500,1530,1560,1605,1635,1665},
  {240,270,300,330,360,390,420,450,480,510,540,570,600,630,660,690,720,750,780,810,840,870,900,930,960,990,1020,1050,1080,1110,1140,1170,1200,1230,1260,1290,1320,1350,1380,1410,1440,1470,1500},
  {210,240,270,300,330,360,390,405,435,465,480,510,540,570,600,630,645,675,705,720,750,780,810,840,870,885,915,945,975,1005,1035,1050,1080,1110,1140,1170,1185,1215,1245,1260,1305,1320,1350},
  {195,225,240,270,300,315,345,360,390,420,435,465,480,510,540,555,585,600,630,660,675,705,735,765,780,810,825,855,870,900,930,960,975,1005,1020,1050,1065,1095,1125,1140,1170,1185,1215},
  {150,180,195,210,240,270,300,315,330,360,375,390,420,435,450,480,495,525,540,555,585,600,630,645,660,690,705,720,750,765,795,810,825,855,870,900,915,930,960,975,1005,1020,1035},
  {0,0,0,0,225,240,270,285,300,330,345,360,375,390,405,435,450,480,495,510,540,540,570,585,600,615,630,645,675,690,720,735,750,765,780,810,825,840,870,885,900,915,930},
  {0,0,0,0,0,210,225,240,255,285,300,315,330,345,360,375,390,420,420,435,465,465,480,495,510,525,540,555,585,585,615,630,645,660,675,690,705,720,750,765,780,780,795}
};

bool getIlfordCompensatedSeconds(unsigned long baseSeconds, int temperatureC, unsigned long &resultSeconds) {
  if (temperatureC < 18 || temperatureC > 27) return false;
  // At the chart's reference temperature, preserve every recipe exactly,
  // including short test recipes outside the chart's published range.
  if (temperatureC == 20) { resultSeconds = baseSeconds; return true; }
  if (baseSeconds < 240 || baseSeconds > 1500) return false;
  const float rowPosition = (float)(baseSeconds - 240) / 30.0f;
  const int rowLow = (int)floorf(rowPosition);
  const int rowHigh = (int)ceilf(rowPosition);
  const float rowFraction = rowPosition - (float)rowLow;

  int lower = -1, upper = -1;
  for (int i=0; i<8; ++i) {
    if (ILFORD_TEMPS[i] == temperatureC) { lower = upper = i; break; }
    if (ILFORD_TEMPS[i] < temperatureC) lower = i;
    if (ILFORD_TEMPS[i] > temperatureC && upper < 0) upper = i;
  }
  if (lower < 0 || upper < 0) return false;
  const uint16_t a = ILFORD_CHART_SECONDS[lower][rowLow];
  const uint16_t b = ILFORD_CHART_SECONDS[upper][rowLow];
  const uint16_t c = ILFORD_CHART_SECONDS[lower][rowHigh];
  const uint16_t d = ILFORD_CHART_SECONDS[upper][rowHigh];
  if (a == 0 || b == 0 || c == 0 || d == 0) return false;
  const float tempFraction = (lower == upper) ? 0.0f :
      (float)(temperatureC - ILFORD_TEMPS[lower]) /
      (float)(ILFORD_TEMPS[upper] - ILFORD_TEMPS[lower]);
  const float atLowRow = (float)a + ((float)b - (float)a) * tempFraction;
  const float atHighRow = (float)c + ((float)d - (float)c) * tempFraction;
  const float interpolated = atLowRow + (atHighRow - atLowRow) * rowFraction;
  // Ilford's printed chart rounds its entries to the nearest 15 seconds.
  resultSeconds = (unsigned long)(roundf(interpolated / 15.0f) * 15.0f);
  return resultSeconds > 0;
}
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
void renderScreen();
void drawFullScreen();
void drawFilmStatusLine();
void bankElapsed();
void updateDisplayTime();
void updateCalculatorDisplay();
void updateCalculatorMenu();
void updateFStopDisplay();
void updateFStopTimerValue();
void calculateFStopStrip();
void selectFStopStep(int step, bool resetAttempt = false);
void handleCalculatorEncoder(int direction, bool isLeft);
void handleCalculatorLeftButton();
void handleCalculatorRightButton();
void handleCalculatorMode(bool longPress);
void updateModeButton();
void updateRunLed();
void updateCountdownLeds();
void updateModeSelector();
void updateTimer();
void updateBuzzer();
void stopBuzzer();
void printTime();
void refreshExposure();
void updateFilmDisplay();
void loadFilmRecipes();
void loadDarkroomSetup();
void updateEnlargerPaperDisplay();
void updateConfigManagerDisplay();
void handleConfigEncoder(int direction, bool isLeft);
void handleConfigButton(bool isLeft);
bool saveDarkroomSetup();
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
const char *getCalculatorGrade();
double getCalculatorEffectiveBaseline();
void cycleCalculatorGrade();
void updateCalculatorRightEncoderButton();
void handleCalculatorRightEncoderShortPress();
bool firstTimerUpdate = true;

// ---------- PHYSICAL MODE SELECTOR ----------

OperatingMode determineMode(int switch1, int switch2) {
  if (switch1 == LOW && switch2 == HIGH) return MODE_BW;
  if (switch1 == HIGH && switch2 == HIGH) return MODE_COLOUR;
  if (switch1 == HIGH && switch2 == LOW) return MODE_FILM;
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

  if (rawSwitch1 != candidateSwitch1 || rawSwitch2 != candidateSwitch2) {
    candidateSwitch1 = rawSwitch1;
    candidateSwitch2 = rawSwitch2;
    lastModeChange = now;
  }

  if (now - lastModeChange < MODE_DEBOUNCE_MS) return;
  if (candidateSwitch1 == stableSwitch1 && candidateSwitch2 == stableSwitch2) return;

  stableSwitch1 = candidateSwitch1;
  stableSwitch2 = candidateSwitch2;

  OperatingMode newMode = determineMode(stableSwitch1, stableSwitch2);
  if (newMode == currentMode) return;

  // Leaving Film mode during a timed processing stage pauses the
  // process timer rather than letting it run invisibly in another mode.
  if (currentMode == MODE_FILM && timerRunning) {
    updateTimer();  // account for time up to now, or finish the stage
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

// ---------- SOFTWARE MODE CONTROL ----------

void printSoftwareMode() {
  Serial.println();
  Serial.println("SOFTWARE MODE");

  switch (softwareMode) {
    case SOFTWARE_TIME: Serial.println("TIME"); break;
    case SOFTWARE_FSTOP: Serial.println("F-STOP"); break;
    case SOFTWARE_CALCULATOR: Serial.println("CALCULATOR"); break;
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
    case SOFTWARE_TIME: softwareMode = SOFTWARE_FSTOP; break;
    case SOFTWARE_FSTOP: softwareMode = SOFTWARE_CALCULATOR; break;
    case SOFTWARE_CALCULATOR: softwareMode = SOFTWARE_TIME; break;
  }

  if (softwareMode == SOFTWARE_CALCULATOR) {
    fstopEntered = false;
    fstopScreen = FSTOP_SCREEN_MENU;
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
  } else {
    // Exposure = baseline x 2^(stop adjustment)
    float stopAdjustment = quarterStops / 4.0f;
    float calculated = baselineSeconds * pow(2.0f, stopAdjustment);

    // Round to nearest 0.1 second.
    exposureTenths = (unsigned long)round(calculated * 10.0f);

    // Keep exposure within sensible limits.
    if (exposureTenths < 1) exposureTenths = 1;
    if (exposureTenths > 59990UL) exposureTenths = 59990UL;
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
  if (baselineSeconds < 1) baselineSeconds = 1;
  if (baselineSeconds > 5999) baselineSeconds = 5999;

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
  if (currentMode == MODE_COLOUR || currentMode == MODE_INVALID) {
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

  unsigned long secondsRemaining = (remainingMs + 999) / 1000;

  digitalWrite(LED_3, secondsRemaining > 3 ? HIGH : LOW);
  digitalWrite(LED_2, secondsRemaining > 2 ? HIGH : LOW);
  digitalWrite(LED_1, secondsRemaining > 1 ? HIGH : LOW);
}

// ---------- CALCULATOR SUBSECTION / F-STOP TEST STRIP ----------

void calculateFStopStrip() {
  const double interval = fstopIntervals[fstopIntervalIndex];

  // Use the grade-calibrated baseline for all strip exposures.
  const double effectiveBaseline = getCalculatorEffectiveBaseline();

  for (int i = 0; i < 7; i++) {
    fstopTargets[i] = effectiveBaseline * pow(2.0, (i - 3) * interval);

    // Preserve additive test-strip exposure times.
    fstopAdditional[i] = (i == 0)
      ? fstopTargets[i]
      : fstopTargets[i] - fstopTargets[i - 1];
  }
}

int nextFStopStep() {
  for (int i = 0; i < 7; i++) {
    if (!fstopCompleted[i]) return i;
  }
  return -1;
}

void selectFStopStep(int step, bool resetAttempt) {
  if (step < 0) step = 0;
  if (step > 6) step = 6;

  // Preserve the paused attempt when navigating away from an uncompleted step.
  if (step != fstopSelectedStep &&
      fstopEntered &&
      fstopScreen == FSTOP_SCREEN_ACTIVE &&
      !fstopCompleted[fstopSelectedStep]) {
    fstopAttemptRemainingMs[fstopSelectedStep] = remainingMs;
    fstopAttemptElapsedMs[fstopSelectedStep] = elapsedMs;
    fstopAttemptInitialised[fstopSelectedStep] = true;
  }

  fstopSelectedStep = step;

  // The exact planned increment is the configured timer duration.
  // Display rounding is presentation-only and never feeds this value.
  unsigned long duration = (unsigned long)llround(fstopAdditional[step] * 1000.0);
  if (duration < 1) duration = 1;

  configuredExposureMs = duration;
  if (resetAttempt || !fstopAttemptInitialised[step]) {
    remainingMs = duration;
    elapsedMs = 0;
    fstopAttemptRemainingMs[step] = duration;
    fstopAttemptElapsedMs[step] = 0;
    fstopAttemptInitialised[step] = true;
  } else {
    remainingMs = fstopAttemptRemainingMs[step];
    elapsedMs = fstopAttemptElapsedMs[step];
  }

  timerRunning = false;
  fstopAwaitingConfirmation = false;
  lastDisplayedTenth = -1;
  updateCountdownLeds();
  updateRunLed();
}

void updateCalculatorMenu() {
  tft.fillScreen(ILI9341_BLACK);
  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(12, 10);
  tft.print("CALCULATOR");
  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(12, 34);
  tft.print("B&W PAPER");
  const char *labels[4] = {"F-STOP DODGE & BURN", "F-STOP TEST STRIP",
    "CONTRAST TEST STRIP", "ENLARGER & PAPER CONFIGURATION"};
  for (int i = 0; i < 4; i++) {
    int y = 55 + i * 40;
    bool selected = ((int)lastCalculatorSection == i);
    if (selected) {
      tft.fillRoundRect(7, y - 4, 306, 32, 4, ILI9341_DARKCYAN);
      tft.drawRoundRect(7, y - 4, 306, 32, 4, ILI9341_YELLOW);
      setDisplayTextColor(ILI9341_YELLOW);
    } else setDisplayTextColor(ILI9341_WHITE);
    tft.setCursor(18, y + 7);
    tft.print(selected ? "> " : "  ");
    tft.print(labels[i]);
    if (i == 2) {
      setDisplayTextColor(darkroomSetupLoaded ? ILI9341_LIGHTGREY : ILI9341_ORANGE);
      tft.setCursor(18, y + 18);
      tft.print(darkroomSetupLoaded ? "PLANNED - NOT YET AVAILABLE" : "SETUP FILE MISSING - CHECK SD");
    }
  }
  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(12, 222);
  tft.print("LEFT: SELECT   PUSH: ENTER");
}

void updateFStopDisplay() {
  tft.fillScreen(ILI9341_BLACK);
  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(8, 7);
  tft.print("F-STOP TEST STRIP");

  tft.setTextSize(1);
  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(8, 30);

  tft.print("GRADE ");
  tft.print(getCalculatorGrade());
  tft.print("  BASE ");
  tft.print(baselineSeconds);
  tft.print("s");
  tft.print("  EFF ");
  tft.print(getCalculatorEffectiveBaseline(), 1);
  tft.print("s");

  if (fstopScreen == FSTOP_SCREEN_SETUP) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 45);
    tft.print("REVIEW - 7 CUMULATIVE EXPOSURES");

    setDisplayTextColor(ILI9341_WHITE);
    tft.setCursor(8, 62);
    tft.print("STEP");
    tft.setCursor(76, 62);
    tft.print("ADDITIONAL");
    tft.setCursor(190, 62);
    tft.print("CUMULATIVE");

    for (int i = 0; i < 7; i++) {
      int y = 76 + i * 18;
      if (i == 3) setDisplayTextColor(ILI9341_YELLOW);
      else setDisplayTextColor(ILI9341_WHITE);
      tft.setCursor(10, y);
      tft.print(i + 1);
      if (i == 3) tft.print(" *");
      tft.setCursor(76, y);
      tft.print(fstopAdditional[i], 1);
      tft.print("s");
      tft.setCursor(190, y);
      tft.print(fstopTargets[i], 1);
      tft.print("s");
    }
    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(8, 211);
    tft.print("LEFT: INTERVAL  RIGHT: BASELINE");
    tft.setCursor(8, 224);
    tft.print("LEFT PUSH: START   MODE: BACK   LONG PUSH RIGHT: GRADE");
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_COMPLETE) {
    setDisplayTextColor(ILI9341_GREEN);
    tft.setTextSize(2);
    tft.setCursor(35, 67);
    tft.print("STRIP COMPLETE");
    tft.setTextSize(1);
    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(16, 91);
    tft.print("STEP");
    tft.setCursor(82, 91);
    tft.print("ADDITIONAL");
    tft.setCursor(204, 91);
    tft.print("CUMULATIVE");
    setDisplayTextColor(ILI9341_WHITE);
    for (int i = 0; i < 7; i++) {
      int y = 107 + i * 16;
      tft.setCursor(20, y);
      tft.print(i + 1);
      tft.setCursor(82, y);
      tft.print(fstopAdditional[i], 1);
      tft.print("s");
      tft.setCursor(204, y);
      tft.print(fstopTargets[i], 1);
      tft.print("s");
    }
    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(8, 220);
    tft.print("MODE: BACK   LONG MODE: NEW STRIP");
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_EXPOSURE_CONFIRM) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(22, 65);
    tft.print("EXPOSURE FINISHED");
    tft.setTextSize(1);
    setDisplayTextColor(ILI9341_WHITE);
    tft.setCursor(28, 103);
    tft.print("Was step ");
    tft.print(fstopSelectedStep + 1);
    tft.print(" completed successfully?");
    setDisplayTextColor(ILI9341_GREEN);
    tft.setCursor(28, 145);
    tft.print("LEFT PUSH: CONFIRM COMPLETE");
    setDisplayTextColor(ILI9341_RED);
    tft.setCursor(28, 165);
    tft.print("RIGHT PUSH: REJECT / RETRY");
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM ||
      fstopScreen == FSTOP_SCREEN_NEW_CONFIRM) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(24, 75);
    tft.print(fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM ?
      "UNDO STEP?" : "NEW STRIP?");
    tft.setTextSize(1);
    setDisplayTextColor(ILI9341_WHITE);
    tft.setCursor(20, 112);
    if (fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM) {
      tft.print("Mark step ");
      tft.print(fstopUndoStep + 1);
      tft.print(" incomplete?");
    } else {
      tft.print("Discard this strip and its results?");
    }
    setDisplayTextColor(ILI9341_GREEN);
    tft.setCursor(24, 151);
    tft.print("LEFT PUSH: CONFIRM");
    setDisplayTextColor(ILI9341_RED);
    tft.setCursor(24, 171);
    tft.print("RIGHT PUSH: CANCEL");
    return;
  }

  // Active strip / selected step.
  int next = nextFStopStep();
  setDisplayTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 48);
  tft.print("STEP ");
  tft.print(fstopSelectedStep + 1);
  tft.print(" OF 7");

  tft.setTextSize(1);
  setDisplayTextColor(ILI9341_YELLOW);
  tft.setCursor(205, 55);
  if (fstopCompleted[fstopSelectedStep]) tft.print("COMPLETE");
  else if (fstopSelectedStep == next) tft.print("NEXT");
  else tft.print("PLANNED");

  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(8, 77);
  tft.print(timerRunning || (elapsedMs > 0 && remainingMs > 0) ?
    "TIME REMAINING" : "ADDITIONAL EXPOSURE");
  double additionalShown = fstopAdditional[fstopSelectedStep];
  if (timerRunning || (elapsedMs > 0 && remainingMs > 0)) {
    additionalShown = remainingMs / 1000.0;
  }
  setDisplayTextColor(ILI9341_YELLOW);
  tft.setTextSize(4);
  tft.setCursor(8, 91);
  tft.print(additionalShown, 1);
  tft.setTextSize(2);
  tft.print("s");

  tft.setTextSize(1);
  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(8, 145);
  tft.print("CUMULATIVE TARGET");
  setDisplayTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 159);
  tft.print(fstopTargets[fstopSelectedStep], 1);
  tft.print("s");

  tft.setTextSize(1);
  tft.setCursor(8, 190);
  for (int i = 0; i < 7; i++) {
    setDisplayTextColor(fstopCompleted[i] ? ILI9341_GREEN :
      (i == next ? ILI9341_YELLOW : ILI9341_DARKGREY));
    tft.print(i + 1);
    tft.print(fstopCompleted[i] ? "X " : "o ");
  }

  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(8, 211);
  if (timerRunning) tft.print("START: PAUSE");
  else if (elapsedMs > 0 && remainingMs > 0) tft.print("START: RESUME");
  else tft.print("START: RUN EXPOSURE");
  tft.setCursor(8, 224);
  tft.print("LEFT/RIGHT: STEP  MODE: BACK/UNDO");
}

void updateFStopTimerValue() {
  double remainingSeconds = remainingMs / 1000.0;
  tft.fillRect(6, 88, 306, 48, ILI9341_BLACK);
  setDisplayTextColor(ILI9341_YELLOW);
  tft.setTextSize(4);
  tft.setCursor(8, 91);
  tft.print(remainingSeconds, 1);
  tft.setTextSize(2);
  tft.print("s");
}

void handleCalculatorEncoder(int direction, bool isLeft) {
  // The left encoder navigates the calculator landing screen.
  if (configScreen != CONFIG_SCREEN_NONE) {
    handleConfigEncoder(direction, isLeft);
    return;
  }
  if (!fstopEntered) {
    if (isLeft) {
      int selected = (int)lastCalculatorSection + direction;
      if (selected < 0) selected = 3;
      if (selected > 3) selected = 0;
      lastCalculatorSection = (CalculatorSection)selected;
      updateDisplay();
    }
    return;
  }

  if (lastCalculatorSection == CALC_DODGE_BURN) {
    if (isLeft) adjustQuarterStop(direction);
    else adjustBaseline(direction, "RIGHT");
    return;
  }

  if (lastCalculatorSection != CALC_FSTOP_TEST_STRIP) return;
  if (timerRunning) return;

  if (fstopScreen == FSTOP_SCREEN_SETUP) {
    if (isLeft) {
      fstopIntervalIndex += direction;
      if (fstopIntervalIndex < 0) fstopIntervalIndex = 2;
      if (fstopIntervalIndex > 2) fstopIntervalIndex = 0;
    } else {
      baselineSeconds += direction;
      if (baselineSeconds < 1) baselineSeconds = 1;
      if (baselineSeconds > 5999) baselineSeconds = 5999;
    }
    calculateFStopStrip();
    updateDisplay();
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_ACTIVE) {
    int nextStep = fstopSelectedStep + direction;
    if (nextStep < 0) nextStep = 0;
    if (nextStep > 6) nextStep = 6;
    if (nextStep != fstopSelectedStep) {
      selectFStopStep(nextStep);
      updateDisplay();
    }
  }
}

void handleCalculatorLeftButton() {
  if (fstopScreen == FSTOP_SCREEN_MENU) {
    if (lastCalculatorSection == CALC_DODGE_BURN) {
      fstopEntered = true;
      updateDisplay();
    } else if (lastCalculatorSection == CALC_FSTOP_TEST_STRIP) {
      fstopEntered = true;
      bool hasCompletedStep = false;
      for (int i = 0; i < 7; i++) {
        if (fstopCompleted[i]) hasCompletedStep = true;
      }
      if (hasCompletedStep) {
        fstopScreen = (nextFStopStep() < 0) ?
          FSTOP_SCREEN_COMPLETE : FSTOP_SCREEN_ACTIVE;
        if (fstopScreen == FSTOP_SCREEN_ACTIVE) {
          selectFStopStep(fstopSelectedStep);
        }
      } else {
        fstopScreen = FSTOP_SCREEN_SETUP;
        calculateFStopStrip();
      }
      updateDisplay();
    } else if (lastCalculatorSection == CALC_CONTRAST_TEST_STRIP) {
      showCalculatorMessage(darkroomSetupLoaded ?
        "CONTRAST STRIP NOT READY" : "SETUP FILE MISSING");
    } else {
      configScreen = CONFIG_SCREEN_ACTIVE;
      configActiveField = 0;
      updateDisplay();
    }
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_SETUP) {
    calculateFStopStrip();
    for (int i = 0; i < 7; i++) {
      fstopCompleted[i] = false;
      fstopAttemptRemainingMs[i] = 0;
      fstopAttemptElapsedMs[i] = 0;
      fstopAttemptInitialised[i] = false;
    }
    fstopSelectedStep = 0;
    fstopScreen = FSTOP_SCREEN_ACTIVE;
    selectFStopStep(fstopSelectedStep, true);
    updateDisplay();
    Serial.println("F-STOP TEST STRIP READY");
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_EXPOSURE_CONFIRM) {
    fstopCompleted[fstopSelectedStep] = true;
    fstopAttemptRemainingMs[fstopSelectedStep] = 0;
    fstopAttemptElapsedMs[fstopSelectedStep] = 0;
    fstopAttemptInitialised[fstopSelectedStep] = false;
    fstopAwaitingConfirmation = false;
    fstopScreen = FSTOP_SCREEN_ACTIVE;
    int next = nextFStopStep();
    if (next < 0) {
      fstopScreen = FSTOP_SCREEN_COMPLETE;
    } else {
      selectFStopStep(next, true);
    }
    updateDisplay();
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM) {
    if (fstopUndoStep >= 0 && fstopUndoStep < 7) {
      fstopCompleted[fstopUndoStep] = false;
      fstopAttemptInitialised[fstopUndoStep] = false;
      fstopSelectedStep = fstopUndoStep;
      selectFStopStep(fstopSelectedStep, true);
    }
    fstopUndoStep = -1;
    fstopScreen = FSTOP_SCREEN_ACTIVE;
    updateDisplay();
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_NEW_CONFIRM) {
    for (int i = 0; i < 7; i++) {
      fstopCompleted[i] = false;
      fstopAttemptRemainingMs[i] = 0;
      fstopAttemptElapsedMs[i] = 0;
      fstopAttemptInitialised[i] = false;
    }
    fstopScreen = FSTOP_SCREEN_SETUP;
    fstopSelectedStep = 0;
    fstopAwaitingConfirmation = false;
    fstopUndoStep = -1;
    calculateFStopStrip();
    selectFStopStep(0, true);
    fstopScreen = FSTOP_SCREEN_SETUP;
    updateDisplay();
  }
}

void handleCalculatorRightButton() {
  if (fstopScreen == FSTOP_SCREEN_EXPOSURE_CONFIRM) {
    // Rejection never marks the step complete; reset it for retry.
    selectFStopStep(fstopSelectedStep, true);
    fstopScreen = FSTOP_SCREEN_ACTIVE;
    updateDisplay();
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM ||
      fstopScreen == FSTOP_SCREEN_NEW_CONFIRM) {
    fstopUndoStep = -1;
    fstopScreen = (fstopScreen == FSTOP_SCREEN_NEW_CONFIRM &&
      nextFStopStep() < 0) ? FSTOP_SCREEN_COMPLETE : FSTOP_SCREEN_ACTIVE;
    updateDisplay();
  }
}

void handleCalculatorMode(bool longPress) {
  if (configScreen != CONFIG_SCREEN_NONE) {
    if (!longPress) {
      if (configDirty) configStatus = "UNSAVED CHANGES - SAVE OR DISCARD";
      else if (configScreen == CONFIG_SCREEN_ACTIVE) { configScreen = CONFIG_SCREEN_NONE; fstopEntered = false; }
      else if (configScreen == CONFIG_SCREEN_MENU) configScreen = CONFIG_SCREEN_ACTIVE;
      else if (configScreen == CONFIG_SCREEN_PROFILES) configScreen = CONFIG_SCREEN_MENU;
      else if (configScreen == CONFIG_SCREEN_EDIT) configScreen = CONFIG_SCREEN_PROFILES;
      else if (configScreen == CONFIG_SCREEN_DELETE_CONFIRM) configScreen = CONFIG_SCREEN_PROFILES;
      updateDisplay();
    }
    return;
  }
  // MODE is contextual inside either selected calculator subsection.
  // Dodge & Burn has no long-press action: a short MODE returns to its menu.
  if (softwareMode == SOFTWARE_CALCULATOR && fstopEntered &&
      lastCalculatorSection == CALC_DODGE_BURN) {
    if (!longPress) {
      fstopEntered = false;
      fstopScreen = FSTOP_SCREEN_MENU;
      updateDisplay();
    }
    return;
  }

  if (!fstopEntered ||
      lastCalculatorSection != CALC_FSTOP_TEST_STRIP) {
    cycleSoftwareMode();
    return;
  }

  if (longPress) {
    if (timerRunning) {
      Serial.println("Pause the exposure before starting a new strip.");
      return;
    }
    fstopScreen = FSTOP_SCREEN_NEW_CONFIRM;
    updateDisplay();
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_NEW_CONFIRM ||
      fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM ||
      fstopScreen == FSTOP_SCREEN_EXPOSURE_CONFIRM) {
    // Short MODE cancels the current confirmation.
    if (fstopScreen == FSTOP_SCREEN_EXPOSURE_CONFIRM) {
      selectFStopStep(fstopSelectedStep, true);
      fstopScreen = FSTOP_SCREEN_ACTIVE;
    } else if (fstopScreen == FSTOP_SCREEN_UNDO_CONFIRM) {
      fstopUndoStep = -1;
      fstopScreen = FSTOP_SCREEN_ACTIVE;
    } else {
      fstopScreen = (nextFStopStep() < 0) ?
        FSTOP_SCREEN_COMPLETE : FSTOP_SCREEN_ACTIVE;
    }
    updateDisplay();
    return;
  }

  if (fstopScreen == FSTOP_SCREEN_SETUP ||
      fstopScreen == FSTOP_SCREEN_COMPLETE) {
    fstopScreen = FSTOP_SCREEN_MENU;
    fstopEntered = false;
    updateDisplay();
    return;
  }

  if (timerRunning) {
    Serial.println("MODE ignored during active exposure.");
    return;
  }

  if (fstopCompleted[fstopSelectedStep]) {
    fstopUndoStep = fstopSelectedStep;
    fstopScreen = FSTOP_SCREEN_UNDO_CONFIRM;
    updateDisplay();
    return;
  }

  if (elapsedMs > 0 || remainingMs == 0) {
    // An interrupted, unconfirmed attempt is discarded, never completed.
    selectFStopStep(fstopSelectedStep, true);
    updateDisplay();
    return;
  }

  // Save this step's remaining time before leaving the subsection.
  fstopAttemptRemainingMs[fstopSelectedStep] = remainingMs;
  fstopAttemptElapsedMs[fstopSelectedStep] = elapsedMs;
  fstopAttemptInitialised[fstopSelectedStep] = true;
  fstopScreen = FSTOP_SCREEN_MENU;
  fstopEntered = false;
  updateDisplay();
}

void updateModeButton() {
  int raw = digitalRead(MODE_BUTTON);
  unsigned long now = millis();

  if (raw != modeButton.lastRawState) {
    modeButton.lastRawState = raw;
    modeButton.lastChange = now;
  }

  if (now - modeButton.lastChange < DEBOUNCE_MS) return;

  if (raw != modeButton.stableState) {
    modeButton.stableState = raw;
    if (raw == LOW) {
      fstopModePressStarted = now;
      fstopModeLongHandled = false;
      fstopModeRawPressed = true;
    } else if (fstopModeRawPressed) {
      fstopModeRawPressed = false;
      if (!fstopModeLongHandled) handleCalculatorMode(false);
    }
  }

  if (fstopModeRawPressed && !fstopModeLongHandled &&
      now - fstopModePressStarted >= 1200UL) {
    fstopModeLongHandled = true;
    handleCalculatorMode(true);
  }
}

void handleCalculatorRightEncoderShortPress() {
  if (!fstopEntered) return;

  if (lastCalculatorSection == CALC_DODGE_BURN) {
    undoLastOperation();
  } else if (lastCalculatorSection == CALC_FSTOP_TEST_STRIP) {
    handleCalculatorRightButton();
  }
}

void updateCalculatorRightEncoderButton() {
  int raw = digitalRead(RIGHT_SW);
  unsigned long now = millis();

  // Debounce the physical input.
  if (raw != calculatorRightLastRawState) {
    calculatorRightLastRawState = raw;
    calculatorRightLastChange = now;
  }

  if (now - calculatorRightLastChange < DEBOUNCE_MS) return;

  // Detect a debounced press or release.
  if (raw != calculatorRightStableState) {
    calculatorRightStableState = raw;

    if (raw == LOW) {
      calculatorRightPressActive = true;
      calculatorRightLongHandled = false;
      calculatorRightPressStarted = now;
    } else {
      if (calculatorRightPressActive && !calculatorRightLongHandled) {
        handleCalculatorRightEncoderShortPress();
      }
      calculatorRightPressActive = false;
    }
  }

  // A held press changes grade once, without triggering the short action.
  if (calculatorRightPressActive &&
      calculatorRightStableState == LOW &&
      !calculatorRightLongHandled &&
      now - calculatorRightPressStarted >= 1000UL) {
    calculatorRightLongHandled = true;
    cycleCalculatorGrade();
  }
}

// ---------- CALCULATOR TFT DISPLAY ----------

void updateCalculatorDisplay() {
  if (configScreen == CONFIG_SCREEN_ACTIVE) { updateEnlargerPaperDisplay(); return; }
  if (configScreen != CONFIG_SCREEN_NONE) { updateConfigManagerDisplay(); return; }
  if (!fstopEntered) {
    updateCalculatorMenu();
    return;
  }
  if (lastCalculatorSection == CALC_FSTOP_TEST_STRIP) {
    updateFStopDisplay();
    return;
  }

  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(12, 8);
  tft.print("CALCULATOR");

  setDisplayTextColor(ILI9341_WHITE);
  tft.setTextSize(1);

  tft.setCursor(12, 32);
  if (currentMode == MODE_BW) tft.print("B&W PAPER");
  else tft.print("FILM");

  tft.setCursor(12, 46);
  tft.print("BASELINE: ");
  tft.print(baselineSeconds, 1);
  tft.print("s");

  tft.setCursor(12, 60);
  tft.print("NEXT: ");
  if (quarterStops < 0) tft.print("DODGE");
  else if (quarterStops > 0) tft.print("BURN");
  else tft.print("NO ADJUSTMENT");

  tft.setCursor(180, 60);
  tft.print("ADJUST: ");
  if (quarterStops > 0) tft.print("+");
  tft.print(quarterStops * 0.25f, 2);
  tft.print(" STOP");

  tft.drawFastHLine(10, 77, 460, ILI9341_RED);

  tft.setCursor(12, 84);
  setDisplayTextColor(ILI9341_YELLOW);
  tft.print("EXPOSURE PLAN");

  setDisplayTextColor(ILI9341_WHITE);

  int row = 0;
  const int firstY = 99;
  const int rowHeight = 12;

  // Use the grade-calibrated baseline consistently
  // throughout the Dodge & Burn exposure plan.
  const double effectiveBaseline = getCalculatorEffectiveBaseline();

  double dodgeTotalSeconds = 0.0;
  double cumulativeBurnSeconds = effectiveBaseline;

  // PASS 1: DODGES
  int dodgeNumber = 0;

  for (int i = 0; i < operationCount; i++) {
    if (operationPlan[i].type != OPERATION_DODGE) continue;

    dodgeNumber++;
    int savedStops = operationPlan[i].quarterStops;

    // A negative stop adjustment reduces the local exposure. The
    // difference is the separate DODGE exposure required.
    double targetExposure = effectiveBaseline * pow(2.0, savedStops / 4.0);
    double dodgeSeconds = effectiveBaseline - targetExposure;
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

  // MAKE UP TO BASELINE
  if (dodgeNumber > 0) {
    double makeUpSeconds = effectiveBaseline - dodgeTotalSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(12, y);
    setDisplayTextColor(ILI9341_CYAN);
    tft.print("MAKE UP TO BASELINE");

    tft.setCursor(235, y);

    if (makeUpSeconds < -0.000001) {
      setDisplayTextColor(ILI9341_RED);
      tft.print("INVALID PLAN");
    } else {
      // Avoid displaying a tiny negative caused by floating-point precision.
      if (makeUpSeconds < 0.0) makeUpSeconds = 0.0;
      tft.print(makeUpSeconds, 1);
      tft.print("s");
    }

    setDisplayTextColor(ILI9341_WHITE);
  }

  // PASS 2: BURNS
  int burnNumber = 0;

  for (int i = 0; i < operationCount; i++) {
    if (operationPlan[i].type != OPERATION_BURN) continue;

    burnNumber++;
    int savedStops = operationPlan[i].quarterStops;

    // Each BURN is calculated against the original
    // baseline, not the previous cumulative total.
    double burnSeconds = effectiveBaseline * (pow(2.0, savedStops / 4.0) - 1.0);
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

  // PLAN STATUS
  if (operationCount >= MAX_OPERATIONS) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setCursor(12, 197);
    tft.print("PLAN FULL");
  }

  // Persistent control guidance, matching the instruction blocks elsewhere.
  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(12, 213);
  tft.print("LEFT/RIGHT: ADJUST STOPS / BASELINE");
  tft.setCursor(12, 226);
  tft.print("LEFT PUSH: ADD DODGE/BURN  RIGHT: UNDO");
}

// ---------- DISPLAY SCHEDULING ----------

// Request a redraw. Nothing is drawn until renderScreen().
void updateDisplay() {
  screenDirty = true;
}

// The only place deferred drawing happens.
void renderScreen() {
  if (screenDirty) {
    screenDirty = false;
    filmPanelDirty = false;
    timeDirty = false;
    drawFullScreen();
    return;
  }

  // Never draw partial updates while the screen must stay dark.
  if (currentMode == MODE_COLOUR || currentMode == MODE_INVALID) {
    filmPanelDirty = false;
    timeDirty = false;
    return;
  }

  if (filmPanelDirty) {
    filmPanelDirty = false;
    timeDirty = false;
    if (currentMode == MODE_FILM && filmStage != FILM_SETUP) {
      drawFilmTime();
      drawFilmStatusLine();
    }
    return;
  }

  if (timeDirty) {
    timeDirty = false;
    if (currentMode != MODE_FILM &&
        softwareMode == SOFTWARE_CALCULATOR &&
        fstopEntered &&
        lastCalculatorSection == CALC_FSTOP_TEST_STRIP) {
      updateFStopTimerValue();
    } else {
      updateDisplayTime();
    }
  }
}

void drawFullScreen() {
  if (currentMode == MODE_FILM) {
    updateFilmDisplay();
    return;
  }

  tft.fillScreen(ILI9341_BLACK);

  if (currentMode == MODE_COLOUR || currentMode == MODE_INVALID) return;

  // Show temporary calculator warning.
  if (calculatorWarningActive) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(30, 90);
    tft.print(calculatorMessage);

    setDisplayTextColor(ILI9341_WHITE);
    tft.setCursor(65, 125);
    tft.print("CALCULATOR MODE");
    return;
  }

  // Calculator has its own menu and dedicated subsection screens.
  if (softwareMode == SOFTWARE_CALCULATOR) {
    updateCalculatorDisplay();
    return;
  }

  // Software mode heading.
  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(12, 12);
  tft.print(softwareMode == SOFTWARE_TIME ? "TIME" : "F-STOP");

  // Physical mode.
  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(210, 17);
  tft.print("B&W PAPER");

  tft.drawFastHLine(10, 42, 300, ILI9341_RED);

  updateDisplayTime();

  // Baseline information.
  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(2);
  tft.setCursor(12, 165);
  tft.print("BASE: ");
  tft.print(baselineSeconds);
  tft.print(" sec");

  // Stop adjustment.
  if (softwareMode != SOFTWARE_TIME) {
    tft.setCursor(12, 190);
    tft.print("ADJUST: ");
    if (quarterStops > 0) tft.print("+");
    tft.print(quarterStops / 4.0f, 2);
    tft.print(" stops");
  }

  // Timer status.
  setDisplayTextColor(ILI9341_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(12, 220);

  if (timerRunning) tft.print("RUNNING");
  else if (remainingMs == 0) tft.print("COMPLETE");
  else if (elapsedMs > 0) tft.print("PAUSED");
  else tft.print("READY");
}

// Overwrites the digits in place (background colour), so no clearing is needed.
void updateDisplayTime() {
  if (currentMode == MODE_FILM) { drawFilmTime(); return; }
  if (currentMode == MODE_COLOUR || currentMode == MODE_INVALID) return;

  unsigned long tenths = (remainingMs + 99) / 100;

  char value[16];
  char padded[16];
  snprintf(value, sizeof(value), "%lu.%lu", tenths / 10, tenths % 10);
  snprintf(padded, sizeof(padded), "%-6s", value);

  tft.setTextColor(currentMode == MODE_BW ? ILI9341_RED : ILI9341_WHITE, ILI9341_BLACK);
  tft.setTextSize(5);
  tft.setCursor(25, 75);
  tft.print(padded);

  setDisplayTextColor(ILI9341_WHITE);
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
    beepQueue[i] = { frequency, (unsigned long)duration, 120 };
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
    if (now - buzzerEventTime >= beepQueue[beepIndex].duration) {
      noTone(BUZZER_PIN);
      buzzerActive = false;
      beepGap = true;
      buzzerEventTime = now;
    }
    return;
  }

  if (beepGap) {
    if (now - buzzerEventTime < beepQueue[beepIndex].gap) return;
    beepGap = false;
    beepIndex++;
  }

  if (beepIndex < beepCount) {
    tone(BUZZER_PIN, beepQueue[beepIndex].frequency);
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
    if (button.stableState == LOW) return true;
  }

  return false;
}

// ---------- ENCODERS ----------

void readEncoder(int clkPin, int dtPin, EncoderState &encoder, bool isLeft) {
  int currentAB = (digitalRead(clkPin) << 1) | digitalRead(dtPin);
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

  if (encoder.position > -4 && encoder.position < 4) return;

  int direction = (encoder.position >= 4) ? 1 : -1;
  encoder.position = 0;

  if (softwareMode == SOFTWARE_CALCULATOR) {
    handleCalculatorEncoder(direction, isLeft);
  } else if (isLeft) {
    if (softwareMode == SOFTWARE_TIME) adjustBaseline(10 * direction, "LEFT");
    else adjustQuarterStop(direction);
  } else {
    adjustBaseline(direction, "RIGHT");
  }
}

// ---------- TIMER CONTROL ----------

// Account for time since the last tick without drawing anything.
void bankElapsed() {
  unsigned long now = millis();
  unsigned long delta = now - lastTick;
  if (delta > remainingMs) delta = remainingMs;
  lastTick = now;
  remainingMs -= delta;
  elapsedMs += delta;
}

void toggleTimer() {
  if (currentMode == MODE_FILM) {
    handleFilmStartButton();
    return;
  }

  // Dodge & Burn remains a planning-only calculator. The F-stop strip
  // subsection uses the existing non-blocking exposure timer.
  if (softwareMode == SOFTWARE_CALCULATOR) {
    // If Start is pressed on the F-Stop setup screen,
    // use the existing left-button action to enter Step 1.
    if (fstopEntered &&
        lastCalculatorSection == CALC_FSTOP_TEST_STRIP &&
        fstopScreen == FSTOP_SCREEN_SETUP) {
      handleCalculatorLeftButton();
    }

    if (!fstopEntered ||
        lastCalculatorSection != CALC_FSTOP_TEST_STRIP ||
        fstopScreen != FSTOP_SCREEN_ACTIVE) {
      Serial.println("Timer unavailable on this calculator screen.");
      return;
    }

    if (fstopAwaitingConfirmation) return;

    if (fstopCompleted[fstopSelectedStep]) {
      Serial.println("This step is already COMPLETE. Use MODE to undo it first.");
      return;
    }
  }

  if (!timerRunning) {
    // On a fresh run, configuredExposureMs is the single source of truth.
    // On resume (elapsedMs > 0), preserve the paused remainingMs unchanged.
    if (remainingMs == 0 || elapsedMs == 0) {
      remainingMs = configuredExposureMs;
      elapsedMs = 0;
    }

    firstTimerUpdate = true;
    timerRunning = true;
    lastDisplayedTenth = -1;

    // Draw first, while no time is being counted.
    updateDisplay();
    renderScreen();

    // Then sound the cue and start the clock together.
    queueBeeps(1, 1800, 100);
    updateBuzzer();
    lastTick = millis();
    lastRunLedToggle = lastTick;
    runLedState = true;
    updateCountdownLeds();
    updateRunLed();

    Serial.println("TIMER STARTED");
  } else {
    bankElapsed();
    if (remainingMs == 0) return;  // updateTimer() will complete it

    timerRunning = false;
    stopBuzzer();
    lastDisplayedTenth = -1;
    updateCountdownLeds();
    updateRunLed();
    updateDisplay();

    Serial.println("TIMER PAUSED");
  }
}

// ---------- TIMER ALERTS ----------

void checkAlerts(unsigned long previousElapsed, unsigned long currentElapsed) {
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

  if (firstTimerUpdate) {
    Serial.print("FIRST TIMER UPDATE delta (ms): ");
    Serial.println(delta);
    firstTimerUpdate = false;
  }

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
    } else if (softwareMode == SOFTWARE_CALCULATOR &&
               fstopEntered &&
               lastCalculatorSection == CALC_FSTOP_TEST_STRIP) {
      fstopAwaitingConfirmation = true;
      fstopScreen = FSTOP_SCREEN_EXPOSURE_CONFIRM;
      Serial.println("F-STOP STEP AWAITING USER CONFIRMATION");
    }

    lastDisplayedTenth = -1;

    updateBuzzer();  // sound the finish cue before any drawing
    updateRunLed();
    updateDisplay();
    return;
  }

  remainingMs -= delta;
  elapsedMs += delta;

  checkAlerts(previousElapsed, elapsedMs);
  updateCountdownLeds();

  int tenth = (currentMode == MODE_FILM) ? (int)((remainingMs + 999) / 1000) : (int)((remainingMs + 99) / 100);

  if (tenth != lastDisplayedTenth) {
    lastDisplayedTenth = tenth;
    printTime();
    timeDirty = true;
  }
}

// ---------- SERIAL DISPLAY ----------

void printTime() {
  if (currentMode == MODE_FILM) { Serial.println(timeMMSS(remainingMs)); return; }

  unsigned long tenths = (remainingMs + 99) / 100;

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

// Load the user-editable enlarger, paper and filtration configuration.
// Missing or invalid configuration does not affect film recipe loading;
// it disables contrast-strip calculations until corrected.
void loadDarkroomSetup() {
  cachedGrade = -1;
  darkroomSetupLoaded = false;
  activeEnlargerId = "";
  activePaperId = "";
  activeFiltrationId = "";
  activeEnlargerName = "";
  activePaperName = "";
  activeFiltrationName = "";

  if (!SD.exists("/darkroom_setup.json")) {
    Serial.println("ERROR: /darkroom_setup.json is absent from the microSD card.");
    Serial.println("Contrast Test Strip unavailable; create the setup file from the supplied template.");
    return;
  }

  File file = SD.open("/darkroom_setup.json", FILE_READ);
  if (!file) {
    Serial.println("ERROR: cannot open /darkroom_setup.json on microSD.");
    return;
  }

  Serial.print("Reading microSD /darkroom_setup.json (bytes): ");
  Serial.println(file.size());

  DynamicJsonDocument doc(24576);
  DeserializationError err = deserializeJson(doc, file);
  file.close();
  if (err) {
    Serial.print("ERROR parsing darkroom_setup.json: ");
    Serial.println(err.c_str());
    return;
  }

  if ((int)(doc["schema_version"] | 0) != 1) {
    Serial.println("ERROR: unsupported darkroom_setup.json schema_version.");
    return;
  }

  JsonObject active = doc["active_setup"].as<JsonObject>();
  if (active.isNull()) {
    Serial.println("ERROR: darkroom_setup.json missing active_setup object.");
    return;
  }

  activeEnlargerId = active["enlarger_id"] | "";
  activePaperId = active["paper_id"] | "";
  activeFiltrationId = active["filtration_id"] | "";

  JsonArray enlargers = doc["enlargers"].as<JsonArray>();
  JsonArray papers = doc["papers"].as<JsonArray>();
  JsonArray filtrations = doc["filtration_profiles"].as<JsonArray>();

  if (enlargers.isNull() || papers.isNull() || filtrations.isNull()) {
    Serial.println("ERROR: setup file requires enlargers[], papers[] and filtration_profiles[].");
    return;
  }

  for (JsonObject item : enlargers) {
    if (String(item["id"] | "") == activeEnlargerId) {
      activeEnlargerName = item["name"] | "";
      break;
    }
  }
  for (JsonObject item : papers) {
    if (String(item["id"] | "") == activePaperId) {
      activePaperName = item["name"] | "";
      break;
    }
  }
  for (JsonObject item : filtrations) {
    if (String(item["id"] | "") == activeFiltrationId) {
      activeFiltrationName = item["name"] | "";
      break;
    }
  }

  if (!activeEnlargerName.length() ||
      !activePaperName.length() ||
      !activeFiltrationName.length()) {
    Serial.println("ERROR: active_setup references an unknown enlarger, paper or filtration profile.");
    return;
  }

  // Calibration overrides are optional, but if supplied must be an array.
  if (!doc["calibration_overrides"].isNull() &&
      !doc["calibration_overrides"].is<JsonArray>()) {
    Serial.println("ERROR: calibration_overrides must be an array.");
    return;
  }

  darkroomSetupLoaded = true;
  Serial.println("SUCCESS: loaded darkroom setup configuration.");
  Serial.print("Active enlarger: "); Serial.println(activeEnlargerName);
  Serial.print("Active paper: "); Serial.println(activePaperName);
  Serial.print("Active filtration: "); Serial.println(activeFiltrationName);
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
    filmPanelDirty=true; Serial.println("Agitation event confirmed."); return;
  }
  // In setup, values are changed by rotating the RIGHT encoder, not pressing it.
}
void handleFilmValue(int direction) {
  if(filmStage!=FILM_SETUP || timerRunning) return;
  if(filmSetupField==6) {
    selectedTemperatureC += direction;
    if(selectedTemperatureC<18) selectedTemperatureC=27;
    if(selectedTemperatureC>27) selectedTemperatureC=18;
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

unsigned long calculateFilmDevelopmentSeconds() {
  if (selectedRecipeIndex < 0) return 0;
  unsigned long compensated = 0;
  if (!getIlfordCompensatedSeconds(filmRecipes[selectedRecipeIndex].baseSeconds, selectedTemperatureC, compensated)) return 0;
  return compensated;
}
void startFilmTimer(unsigned long seconds) {
  configuredExposureMs=seconds*1000UL; remainingMs=configuredExposureMs; elapsedMs=0; timerRunning=true; lastDisplayedTenth=-1;
  genericAgitationWindow=false; lastAgitationWindow=false;
  stopBuzzer();
  // The recipe-configured agitation-window transition supplies the start cue.
  updateDisplay(); renderScreen();  // draw before the clock starts
  lastTick=millis();
  updateCountdownLeds(); updateRunLed();
}
void handleFilmStartButton() {
  if(filmStage==FILM_SETUP) {
    resolveSelectedRecipe();
    if(selectedRecipeIndex<0) { Serial.println("No complete matching recipe. Check selected fields."); return; }
    FilmRecipe &r=filmRecipes[selectedRecipeIndex];
    unsigned long compensatedSeconds = 0;
    if (!getIlfordCompensatedSeconds(r.baseSeconds, selectedTemperatureC, compensatedSeconds)) {
      Serial.println("ERROR: Ilford chart has no supported value for this base time/temperature.");
      Serial.println("Use a 4:00-25:00 base time on a 30-second row, or select 20C for the unchanged recipe time.");
      updateDisplay(); return;
    }
    filmStage=FILM_DEVELOP; filmPromptActive=false; genericAgitationWindow=false; lastAgitationWindow=false; stopChangesCompleted=0; washStepIndex=0;
    for(int i=0;i<8;i++) agitationEventsShown[i]=false;
    Serial.println("FILM DEVELOPMENT STARTED"); Serial.print("Recipe: "); Serial.print(r.film); Serial.print(" / "); Serial.print(r.format); Serial.print(" / EI "); Serial.println(r.ei);
    Serial.print("Developer base: "); Serial.print(timeMMSS(r.baseSeconds*1000UL)); Serial.print(" | Temperature: "); Serial.print(selectedTemperatureC); Serial.print("C | Compensated: "); Serial.println(timeMMSS(compensatedSeconds*1000UL));
    if (compensatedSeconds < 300) Serial.println("WARNING: Ilford does not recommend development times below 5:00 due to uneven-development risk.");
    startFilmTimer(compensatedSeconds); return;
  }
  if(filmStage==FILM_AGITATION_CONFIRM) { handleFilmRightButton(); return; }
  if(filmStage==FILM_STOP_WAIT) { filmStage=FILM_STOP_RUNNING; startFilmTimer(filmRecipes[selectedRecipeIndex].stopSeconds); return; }
  if(filmStage==FILM_FIX_WAIT) { filmStage=FILM_FIX_RUNNING; startFilmTimer(filmRecipes[selectedRecipeIndex].fixSeconds); return; }
  if(filmStage==FILM_WASH_STEP) { washStepIndex++; if(washStepIndex>=filmRecipes[selectedRecipeIndex].washStepCount) filmStage=FILM_FINISHED; updateDisplay(); return; }
  if(filmStage==FILM_FINISHED) { filmStage=FILM_SETUP; stopChangesCompleted=0; washStepIndex=0; updateDisplay(); return; }
  if(filmStage==FILM_DEVELOP || filmStage==FILM_FIX_RUNNING || filmStage==FILM_STOP_RUNNING) {
    if(timerRunning) {
      bankElapsed();
      if(remainingMs==0) return;  // updateTimer() will complete it
      timerRunning=false; stopBuzzer(); updateDisplay(); Serial.println("FILM TIMER PAUSED");
    }
    else if(remainingMs>0) {
      timerRunning=true; updateDisplay(); renderScreen(); lastTick=millis(); Serial.println("FILM TIMER RESUMED");
    }
    updateCountdownLeds(); updateRunLed();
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
    filmPanelDirty = true;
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
        filmPanelDirty = true;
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
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setTextSize(3);
    int16_t x1,y1; uint16_t w,h;
    tft.getTextBounds(message,0,0,&x1,&y1,&w,&h);
    int x=(320-(int)w)/2; if(x<4) x=4;
    tft.setCursor(x,91); tft.print(message);
  } else {
    setDisplayTextColor(ILI9341_WHITE); tft.setTextSize(5); tft.setCursor(24,82); tft.print(timeMMSS(remainingMs));
  }
}
void drawFilmStatusLine() {
  if(selectedRecipeIndex<0) return;
  FilmRecipe &r=filmRecipes[selectedRecipeIndex];
  tft.fillRect(0,170,320,30,ILI9341_BLACK);
  tft.setTextSize(1); setDisplayTextColor(ILI9341_YELLOW); tft.setCursor(8,172);
  if(filmStage==FILM_DEVELOP) { if(filmPromptActive) tft.print("RIGHT: confirm timed instruction"); else if(genericAgitationWindow) tft.print("Agitation window active"); else tft.print("START: pause / resume"); }
  else if(filmStage==FILM_AGITATION_CONFIRM) tft.print("RIGHT encoder or START: confirm");
  else if(filmStage==FILM_STOP_WAIT) { tft.print("CHANGE "); tft.print(stopChangesCompleted+1); tft.print(" / "); tft.print(r.stopChanges); tft.print("  START: begin"); }
  else if(filmStage==FILM_FIX_WAIT) tft.print("START: begin fixer timer");
  else if(filmStage==FILM_FIX_RUNNING) { if(genericAgitationWindow) tft.print("Agitation window active"); else tft.print("START: pause / resume"); }
  else if(filmStage==FILM_WASH_STEP) { tft.print(r.washSteps[washStepIndex].instruction); tft.print("  START: confirm"); }
  else if(filmStage==FILM_FINISHED) tft.print("START: new film");
  else tft.print("START: pause / resume");
}
void updateFilmDisplay() {
  tft.fillScreen(ILI9341_BLACK); setDisplayTextColor(ILI9341_GREEN); tft.setTextSize(2); tft.setCursor(8,5); tft.print("FILM WORKFLOW");
  if(filmStage==FILM_SETUP) {
    if(filmRecipeCount==0) {
      setDisplayTextColor(ILI9341_RED); tft.setTextSize(2); tft.setCursor(12,70); tft.print("NO RECIPE DATABASE");
      setDisplayTextColor(ILI9341_WHITE); tft.setTextSize(1); tft.setCursor(12,105); tft.print("Insert microSD containing /recipes.json.");
      return;
    }
    const char *labels[7]={"Film","Format","EI","Developer","Stop bath","Fixer","Temp"};
    String devDisplay=selectedDeveloper; if(selectedRecipeIndex>=0) devDisplay += " " + filmRecipes[selectedRecipeIndex].dilution;
    String vals[7]={selectedFilm,selectedFormat,String(selectedEI),devDisplay,selectedStop,selectedFixer,String(selectedTemperatureC)+" C"};
    tft.setTextSize(2);
    for(int i=0;i<7;i++) { int y=36+i*25; if(i==filmSetupField) { tft.fillRect(4,y-2,312,23,ILI9341_DARKCYAN); setDisplayTextColor(ILI9341_YELLOW); } else setDisplayTextColor(ILI9341_WHITE);
      tft.setCursor(10,y); tft.print(labels[i]); tft.setCursor(132,y); tft.print(vals[i].substring(0,19)); }
    tft.setTextSize(1); setDisplayTextColor(ILI9341_CYAN); tft.setCursor(8,211);
    if(selectedRecipeIndex>=0) {
      FilmRecipe &r=filmRecipes[selectedRecipeIndex];
      unsigned long compensated=0;
      tft.print("DEV "); tft.print(timeMMSS(r.baseSeconds*1000UL)); tft.print(" -> ");
      if(getIlfordCompensatedSeconds(r.baseSeconds, selectedTemperatureC, compensated)) {
        tft.print(timeMMSS(compensated*1000UL)); tft.print(" @"); tft.print(selectedTemperatureC); tft.print("C");
        if(compensated<300) { setDisplayTextColor(ILI9341_RED); tft.print(" !<5m"); }
      } else { setDisplayTextColor(ILI9341_RED); tft.print("UNAVAILABLE"); }
      setDisplayTextColor(ILI9341_CYAN); tft.setCursor(8,221); tft.print("FIX "); tft.print(timeMMSS(r.fixSeconds*1000UL)); tft.print(" (unchanged)  STOP/WASH unchanged");
    } else tft.print("NO MATCHING RECIPE");
    setDisplayTextColor(ILI9341_YELLOW); tft.setCursor(8,232); tft.print("LEFT: select  RIGHT: change  START: go"); return;
  }
  if(selectedRecipeIndex<0) return;
  FilmRecipe &r=filmRecipes[selectedRecipeIndex]; setDisplayTextColor(ILI9341_CYAN); tft.setTextSize(1); tft.setCursor(8,28); tft.print(r.film); tft.print(" / "); tft.print(r.developer);
  tft.setTextSize(2); setDisplayTextColor(ILI9341_WHITE); tft.setCursor(8,48);
  if(filmStage==FILM_DEVELOP) tft.print("DEVELOPING");
  else if(filmStage==FILM_AGITATION_CONFIRM) { tft.print(r.agitationPrompt.length()?r.agitationPrompt:"AGITATION COMPLETE?"); }
  else if(filmStage==FILM_STOP_WAIT||filmStage==FILM_STOP_RUNNING) tft.print(r.stopName);
  else if(filmStage==FILM_FIX_WAIT||filmStage==FILM_FIX_RUNNING) tft.print(r.fixerName);
  else if(filmStage==FILM_WASH_STEP) tft.print("WASH"); else tft.print("PROCESS COMPLETE");
  if(filmStage==FILM_DEVELOP||filmStage==FILM_STOP_RUNNING||filmStage==FILM_FIX_RUNNING) drawFilmTime();
  drawFilmStatusLine();
}

// ---------- ENLARGER / PAPER CONFIGURATION MANAGER ----------
static const char *cfgGradeKeys[12] = {"00","0","0.5","1","1.5","2","2.5","3","3.5","4","4.5","5"};

const char *configArrayName(ConfigCategory c) {
  if (c == CONFIG_ENLARGERS) return "enlargers";
  if (c == CONFIG_PAPERS) return "papers";
  if (c == CONFIG_FILTRATION) return "filtration_profiles";
  return "calibration_overrides";
}

bool configReadDocument(DynamicJsonDocument &doc) {
  const char *path = SD.exists("/darkroom_setup.work") ? "/darkroom_setup.work" : "/darkroom_setup.json";
  File f = SD.open(path, FILE_READ);
  if (!f) return false;
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  return !e;
}

bool configValidate(DynamicJsonDocument &doc) {
  if ((int)(doc["schema_version"] | 0) != 1) return false;
  JsonObject active = doc["active_setup"].as<JsonObject>();
  if (active.isNull()) return false;
  const char *keys[3] = {"enlargers","papers","filtration_profiles"};
  const char *activeKeys[3] = {"enlarger_id","paper_id","filtration_id"};
  for (int c=0;c<3;c++) {
    JsonArray a = doc[keys[c]].as<JsonArray>();
    if (a.isNull() || a.size()==0) return false;
    bool activeFound=false;
    for (int i=0;i<a.size();i++) {
      JsonObject p=a[i];
      const char *id=p["id"] | ""; const char *name=p["name"] | "";
      if (!id[0] || !name[0]) return false;
      if (String(id)==String((const char *)(active[activeKeys[c]] | ""))) activeFound=true;
      for (int j=i+1;j<a.size();j++) if (String(id)==String((const char *)(a[j]["id"] | ""))) return false;
      if (p.containsKey("grade_factors")) {
        JsonObject gf=p["grade_factors"].as<JsonObject>();
        if (gf.isNull()) return false;
        for (int g=0;g<12;g++) {
          JsonVariant v=gf[cfgGradeKeys[g]];
          if (!v.isNull() && (!v.is<float>() && !v.is<double>() && !v.is<int>())) return false;
          if (!v.isNull() && (v.as<double>() <= 0.0 || v.as<double>() > 100.0)) return false;
        }
      }
    }
    if (!activeFound) return false;
  }
  if (!doc["calibration_overrides"].isNull() &&
      !doc["calibration_overrides"].is<JsonArray>()) return false;

  JsonArray overrides = doc["calibration_overrides"].as<JsonArray>();

  int overrideIndex = 0;

  for (JsonObject o : overrides) {
    const char *eid = o["enlarger_id"] | "";
    const char *pid = o["paper_id"] | "";
    const char *fid = o["filtration_id"] | "";

    if (!eid[0] || !pid[0] || !fid[0]) return false;

    // Optional descriptive fields must be strings if supplied.
    if (!o["note"].isNull() && !o["note"].is<const char*>()) return false;
    if (!o["name"].isNull() && !o["name"].is<const char*>()) return false;

    // Each override must contain an effective grade-factor object.
    JsonVariant factors = o["effective_grade_factors"];
    if (factors.isNull() || !factors.is<JsonObject>()) return false;

    JsonObject factorObject = factors.as<JsonObject>();
    if (factorObject.size() == 0) return false;

    // Validate every supplied grade and factor.
    for (JsonPair kv : factorObject) {
      bool gradeOK = false;
      for (int g = 0; g < 12; g++) {
        if (String(kv.key().c_str()) == cfgGradeKeys[g]) {
          gradeOK = true;
          break;
        }
      }
      if (!gradeOK) return false;

      JsonVariant value = kv.value();

      // Null means no adjustment (1.0).
      if (!value.isNull()) {
        if (!value.is<double>() && !value.is<int>()) return false;
        double factor = value.as<double>();
        if (factor <= 0.0 || factor > 100.0) return false;
      }
    }

    // Confirm that all referenced profiles exist.
    bool eOK = false;
    bool pOK = false;
    bool fOK = false;

    for (JsonObject x : doc["enlargers"].as<JsonArray>())
      if (String(x["id"] | "") == eid) eOK = true;
    for (JsonObject x : doc["papers"].as<JsonArray>())
      if (String(x["id"] | "") == pid) pOK = true;
    for (JsonObject x : doc["filtration_profiles"].as<JsonArray>())
      if (String(x["id"] | "") == fid) fOK = true;

    if (!eOK || !pOK || !fOK) return false;

    // Only one override record is permitted per combination.
    int j = 0;
    for (JsonObject prior : overrides) {
      if (j++ >= overrideIndex) break;
      if (String(prior["enlarger_id"] | "") == eid &&
          String(prior["paper_id"] | "") == pid &&
          String(prior["filtration_id"] | "") == fid) {
        return false;
      }
    }

    overrideIndex++;
  }
  return true;
}

bool configWriteWorkingDocument(DynamicJsonDocument &doc) {
  cachedGrade = -1;
  SD.remove("/darkroom_setup.work.tmp");
  File f=SD.open("/darkroom_setup.work.tmp",FILE_WRITE);
  if(!f)return false;
  size_t n=serializeJson(doc,f);f.flush();f.close();
  if(!n)return false;
  SD.remove("/darkroom_setup.work");
  return SD.rename("/darkroom_setup.work.tmp","/darkroom_setup.work");
}

bool saveDarkroomSetup() {
  DynamicJsonDocument doc(24576);
  if (!configReadDocument(doc) || !configValidate(doc)) { configStatus="CONFIG INVALID - NOT SAVED"; return false; }
  SD.remove("/darkroom_setup.tmp");
  File out=SD.open("/darkroom_setup.tmp", FILE_WRITE);
  if (!out) { configStatus="CANNOT WRITE TEMP FILE"; return false; }
  size_t written=serializeJsonPretty(doc,out);
  out.flush(); out.close();
  if (!written || !SD.exists("/darkroom_setup.tmp")) { SD.remove("/darkroom_setup.tmp"); configStatus="WRITE FAILED - ORIGINAL KEPT"; return false; }
  DynamicJsonDocument verify(24576);
  File check=SD.open("/darkroom_setup.tmp",FILE_READ);
  bool verified=check && !deserializeJson(verify,check) && configValidate(verify);
  if (check) check.close();
  if (!verified) { SD.remove("/darkroom_setup.tmp"); configStatus="VERIFY FAILED - ORIGINAL KEPT"; return false; }
  SD.remove("/darkroom_setup.bak");
  if (!SD.rename("/darkroom_setup.json","/darkroom_setup.bak")) {
    SD.remove("/darkroom_setup.tmp"); configStatus="BACKUP STEP FAILED"; return false;
  }
  if (!SD.rename("/darkroom_setup.tmp","/darkroom_setup.json")) {
    SD.rename("/darkroom_setup.bak","/darkroom_setup.json");
    configStatus="REPLACE FAILED - RESTORED BACKUP"; return false;
  }
  SD.remove("/darkroom_setup.work");
  configDirty=false; configStatus="SAVED - RELOAD VERIFIED";
  loadDarkroomSetup();
  return darkroomSetupLoaded;
}

void configRefreshSelection() {
  cachedGrade = -1;
  DynamicJsonDocument doc(24576);
  if (!configReadDocument(doc)) return;
  JsonObject a=doc["active_setup"].as<JsonObject>();
  activeEnlargerId=a["enlarger_id"] | "";
  activePaperId=a["paper_id"] | "";
  activeFiltrationId=a["filtration_id"] | "";
  const char *arr[3]={"enlargers","papers","filtration_profiles"};
  String *names[3]={&activeEnlargerName,&activePaperName,&activeFiltrationName};
  String ids[3]={activeEnlargerId,activePaperId,activeFiltrationId};
  for(int c=0;c<3;c++){ *names[c]=""; for(JsonObject o:doc[arr[c]].as<JsonArray>()) if(String(o["id"]|"")==ids[c]) *names[c]=o["name"]|""; }
}

// Resolve the effective paper/filtration exposure multiplier for a grade.
// NULL and missing values deliberately mean 1.0 (no adjustment).
// Combination-specific effective_grade_factors replace the normal product.
double getExposureCalibrationFactor(const char *grade) {
  DynamicJsonDocument doc(24576);
  if (!configReadDocument(doc) || !grade || !grade[0]) return 1.0;

  auto factorOrOne = [](JsonVariant v) -> double {
    if (v.isNull()) return 1.0;
    double x = v.as<double>();
    return (x > 0.0 && x <= 100.0) ? x : 1.0;
  };

  double paperFactor = 1.0;
  double filtrationFactor = 1.0;

  // Read the selected paper's grade factor.
  for (JsonObject p : doc["papers"].as<JsonArray>()) {
    if (String(p["id"] | "") == activePaperId) {
      paperFactor = factorOrOne(p["grade_factors"][grade]);
      break;
    }
  }

  // Read the selected filtration profile's grade factor.
  for (JsonObject f : doc["filtration_profiles"].as<JsonArray>()) {
    if (String(f["id"] | "") == activeFiltrationId) {
      filtrationFactor = factorOrOne(f["grade_factors"][grade]);
      break;
    }
  }

  // Normal calculation: paper factor multiplied by filtration factor.
  double combined = paperFactor * filtrationFactor;

  // A matching combination override replaces that product.
  for (JsonObject o : doc["calibration_overrides"].as<JsonArray>()) {
    if (String(o["enlarger_id"] | "") == activeEnlargerId &&
        String(o["paper_id"] | "") == activePaperId &&
        String(o["filtration_id"] | "") == activeFiltrationId) {
      JsonVariant effectiveFactors = o["effective_grade_factors"];
      if (!effectiveFactors.isNull() &&
          effectiveFactors.is<JsonObject>() &&
          effectiveFactors.containsKey(grade)) {
        return factorOrOne(effectiveFactors[grade]);
      }
    }
  }

  return combined;
}

const char *getCalculatorGrade() {
  return CALCULATOR_GRADES[calculatorGradeIndex];
}

double getCalculatorEffectiveBaseline() {
  if (cachedGrade != calculatorGradeIndex) {
    cachedFactor = getExposureCalibrationFactor(getCalculatorGrade());
    cachedGrade = calculatorGradeIndex;
  }
  return round((double)baselineSeconds * cachedFactor * 10.0) / 10.0;
}

void cycleCalculatorGrade() {
  // Grade cannot change during an active exposure.
  if (timerRunning) {
    Serial.println("GRADE CHANGE IGNORED: TIMER RUNNING");
    return;
  }

  // Once the F-Stop strip has started, grade is locked.
  // The SETUP screen is the only stage where it can change.
  if (fstopEntered &&
      lastCalculatorSection == CALC_FSTOP_TEST_STRIP &&
      fstopScreen != FSTOP_SCREEN_SETUP) {
    Serial.println("GRADE CHANGE IGNORED: F-STOP STRIP STARTED");
    return;
  }

  calculatorGradeIndex++;
  if (calculatorGradeIndex >= 12) calculatorGradeIndex = 0;

  // Refresh the preview calculations when changing grade
  // before starting an F-Stop strip.
  if (fstopEntered &&
      lastCalculatorSection == CALC_FSTOP_TEST_STRIP &&
      fstopScreen == FSTOP_SCREEN_SETUP) {
    calculateFStopStrip();
  }

  Serial.print("CALCULATOR GRADE: ");
  Serial.println(getCalculatorGrade());

  updateDisplay();
}

void updateEnlargerPaperDisplay() {
  tft.fillScreen(ILI9341_BLACK);
  setDisplayTextColor(ILI9341_GREEN); tft.setTextSize(2); tft.setCursor(8,8); tft.print("ENLARGER & PAPER");
  setDisplayTextColor(ILI9341_CYAN); tft.setTextSize(1); tft.setCursor(8,35); tft.print("ACTIVE CONFIGURATION");
  setDisplayTextColor(configActiveField==0?ILI9341_YELLOW:ILI9341_WHITE);
  tft.setCursor(12,65); tft.print(configActiveField==0?"> ENLARGER: ":"  ENLARGER: "); tft.print(activeEnlargerName);
  setDisplayTextColor(configActiveField==1?ILI9341_YELLOW:ILI9341_WHITE);
  tft.setCursor(12,91); tft.print(configActiveField==1?"> PAPER: ":"  PAPER: "); tft.print(activePaperName);
  setDisplayTextColor(configActiveField==2?ILI9341_YELLOW:ILI9341_WHITE);
  tft.setCursor(12,117); tft.print(configActiveField==2?"> FILTRATION: ":"  FILTRATION: "); tft.print(activeFiltrationName);
  setDisplayTextColor(ILI9341_CYAN); tft.setCursor(8,177); tft.print("LEFT: FIELD  RIGHT: CHANGE PROFILE");
  tft.setCursor(8,193); tft.print("LEFT PUSH: CONFIG MANAGER");
  tft.setCursor(8,209); tft.print("MODE: BACK");
  if(configStatus.length()){setDisplayTextColor(ILI9341_YELLOW);tft.setCursor(8,226);tft.print(configStatus.substring(0,38));}
}

void updateConfigManagerDisplay() {
  tft.fillScreen(ILI9341_BLACK);
  setDisplayTextColor(ILI9341_GREEN); tft.setTextSize(2); tft.setCursor(8,7); tft.print("CONFIGURATION MANAGER");
  setDisplayTextColor(ILI9341_CYAN); tft.setTextSize(1);
  if(configScreen==CONFIG_SCREEN_MENU){
    const char *items[6]={"ENLARGER PROFILES","PAPER PROFILES","FILTRATION PROFILES","CALIBRATION OVERRIDES","SAVE CHANGES","DISCARD CHANGES"};
    for(int i=0;i<6;i++){int y=42+i*28;setDisplayTextColor(i==configMenuSelection?ILI9341_YELLOW:ILI9341_WHITE);tft.setCursor(12,y);tft.print(i==configMenuSelection?"> ":"  ");tft.print(items[i]);}
    tft.setCursor(8,218);tft.print("LEFT: SELECT   PUSH: ENTER   MODE: BACK");
  } else if(configScreen==CONFIG_SCREEN_PROFILES){
    const char *title=configArrayName(configCategory); tft.setCursor(8,32);tft.print(title);
    DynamicJsonDocument doc(24576); if(configReadDocument(doc)){JsonArray a=doc[title].as<JsonArray>();int first=max(0,configProfileSelection-4);for(int i=first;i<a.size()&&i<first+6;i++){JsonObject o=a[i];int y=55+(i-first)*25;setDisplayTextColor(i==configProfileSelection?ILI9341_YELLOW:ILI9341_WHITE);tft.setCursor(12,y);tft.print(i==configProfileSelection?"> ":"  ");tft.print(o["name"]|"(unnamed)");if(configCategory!=CONFIG_OVERRIDES && !(o["user_defined"]|false)){setDisplayTextColor(ILI9341_DARKGREY);tft.print("  BUILT-IN");}}if(a.size()==0){setDisplayTextColor(ILI9341_WHITE);tft.setCursor(12,70);tft.print("No combination overrides yet.");}}
    setDisplayTextColor(ILI9341_CYAN);tft.setCursor(8,218);tft.print("LEFT: PROFILE  RIGHT: ACTION  PUSH: DO");
    const char *actionsNormal[5]={"USE","EDIT","DUPLICATE","DELETE","BACK"};const char *actionsOverride[4]={"EDIT","CREATE","DELETE","BACK"};setDisplayTextColor(ILI9341_YELLOW);tft.setCursor(8,201);tft.print("ACTION: ");if(configCategory==CONFIG_OVERRIDES)tft.print(actionsOverride[configActionSelection%4]);else tft.print(actionsNormal[configActionSelection]);
  } else if(configScreen==CONFIG_SCREEN_EDIT){
    DynamicJsonDocument doc(24576);if(configReadDocument(doc)){JsonArray a=doc[configArrayName(configCategory)].as<JsonArray>();if(configProfileSelection<a.size()){JsonObject o=a[configProfileSelection];tft.setCursor(8,34);tft.print(o["name"]|"PROFILE");
      if(configCategory==CONFIG_OVERRIDES){setDisplayTextColor(configEditField==0?ILI9341_YELLOW:ILI9341_WHITE);tft.setCursor(12,70);tft.print(configEditField==0?"> ":"  ");tft.print("GRADE: ");tft.print(o["grade"]|"2");setDisplayTextColor(configEditField==1?ILI9341_YELLOW:ILI9341_WHITE);tft.setCursor(12,100);tft.print(configEditField==1?"> ":"  ");tft.print("FACTOR: ");if(o["factor"].isNull())tft.print("NULL (1.0)");else tft.print(o["factor"].as<double>(),3);tft.setCursor(8,218);tft.print("LEFT: FIELD  RIGHT: VALUE  PUSH: NEXT");}
      else {
      int maxFields=configCategory==CONFIG_ENLARGERS?7:15;if(configEditField>=maxFields)configEditField=maxFields-1;
      int first=max(0,configEditField-3);for(int i=first;i<maxFields&&i<first+7;i++){int y=60+(i-first)*21;setDisplayTextColor(i==configEditField?ILI9341_YELLOW:ILI9341_WHITE);tft.setCursor(12,y);tft.print(i==configEditField?"> ":"  ");
        if(i==0){tft.print("PROFILE NAME: ");tft.print(o["name"]|"");if(i==configEditField){tft.print(" [");tft.print(configNameCharIndex+1);tft.print("]");}}
        else if(configCategory==CONFIG_ENLARGERS){const char *keys[]={"optical_system","head_type","light_source","filtration_system","filter_position","variable_contrast"};const char *labels[]={"OPTICAL SYSTEM","HEAD TYPE","LIGHT SOURCE","FILTRATION","FILTER POSITION","VARIABLE CONTRAST"};int f=i-1;tft.print(labels[f]);tft.print(": ");if(f==5)tft.print((o[keys[f]]|false)?"YES":"NO");else tft.print(o[keys[f]]|"");}
        else if(i==1){tft.print(configCategory==CONFIG_PAPERS?"PAPER BASE: ":"FILTER POSITION: ");tft.print(configCategory==CONFIG_PAPERS?String(o["base"]|""):String(o["position"]|""));}
        else if(i==2){tft.print(configCategory==CONFIG_PAPERS?"GENERATION: ":"MANUFACTURER: ");tft.print(configCategory==CONFIG_PAPERS?String(o["generation"]|""):String(o["manufacturer"]|""));}
        else {int g=i-3;tft.print("GRADE ");tft.print(cfgGradeKeys[g]);tft.print(": ");JsonVariant v=o["grade_factors"][cfgGradeKeys[g]];if(v.isNull())tft.print("NULL (1.0)");else tft.print(v.as<double>(),3);}}

      tft.setCursor(8,218);tft.print("LEFT: FIELD  RIGHT: VALUE  PUSH: NEXT");}}}
  } else if(configScreen==CONFIG_SCREEN_DELETE_CONFIRM){setDisplayTextColor(ILI9341_YELLOW);tft.setCursor(12,75);tft.print("DELETE CUSTOM PROFILE?");setDisplayTextColor(ILI9341_WHITE);tft.setCursor(12,105);tft.print("LEFT PUSH: CONFIRM");tft.setCursor(12,125);tft.print("RIGHT PUSH: CANCEL");}
  if(configStatus.length()){setDisplayTextColor(ILI9341_ORANGE);tft.setCursor(8,235);tft.print(configStatus.substring(0,38));}
}

void handleConfigEncoder(int direction, bool isLeft) {
  if(configScreen==CONFIG_SCREEN_ACTIVE){
    if(isLeft) configActiveField=(configActiveField+direction+3)%3;
    else {
      DynamicJsonDocument doc(24576); if(!configReadDocument(doc))return;
      const char *arr[3]={"enlargers","papers","filtration_profiles"};
      const char *key[3]={"enlarger_id","paper_id","filtration_id"};
      JsonArray a=doc[arr[configActiveField]].as<JsonArray>();
      int current=0; for(int i=0;i<a.size();i++) if(String(a[i]["id"]|"")==String((const char *)(doc["active_setup"][key[configActiveField]]|"")))current=i;
      current=(current+direction+(int)a.size())%(int)a.size();
      doc["active_setup"][key[configActiveField]]=a[current]["id"].as<const char*>();
      if(configWriteWorkingDocument(doc)){configDirty=true;configRefreshSelection();}
    }
    updateDisplay();return;
  }
  if(configScreen==CONFIG_SCREEN_MENU){if(isLeft)configMenuSelection=(configMenuSelection+direction+6)%6;updateDisplay();return;}
  if(configScreen==CONFIG_SCREEN_PROFILES){
    DynamicJsonDocument doc(24576);if(!configReadDocument(doc))return;
    JsonArray a=doc[configArrayName(configCategory)].as<JsonArray>();
    if(isLeft && a.size()>0)configProfileSelection=(configProfileSelection+direction+(int)a.size())%(int)a.size();
    else if(!isLeft)configActionSelection=(configActionSelection+direction+(configCategory==CONFIG_OVERRIDES?4:5))%(configCategory==CONFIG_OVERRIDES?4:5);
    updateDisplay();return;
  }
  if(configScreen==CONFIG_SCREEN_EDIT){
    if(isLeft){if(configCategory==CONFIG_OVERRIDES){configEditField=(configEditField+direction+2)%2;}else if(configEditField==0){DynamicJsonDocument d(24576);if(configReadDocument(d)){JsonArray a=d[configArrayName(configCategory)].as<JsonArray>();if(configProfileSelection<a.size()){int len=String(a[configProfileSelection]["name"]|"").length();if(len<1)len=1;configNameCharIndex=(configNameCharIndex+direction+len)%len;}}}else{int limit=configCategory==CONFIG_ENLARGERS?7:15;configEditField=(configEditField+direction+limit)%limit;}}
    else {
      DynamicJsonDocument doc(24576);if(!configReadDocument(doc))return;
      JsonArray a=doc[configArrayName(configCategory)].as<JsonArray>();if(configProfileSelection>=a.size())return;
      JsonObject o=a[configProfileSelection];
      if(configCategory==CONFIG_OVERRIDES){if(configEditField==0){int ix=0;for(int g=0;g<12;g++)if(String(o["grade"]|"2")==cfgGradeKeys[g])ix=g;ix=(ix+direction+12)%12;o["grade"]=cfgGradeKeys[ix];}else{double v=o["factor"].isNull()?1.0:o["factor"].as<double>();v*=direction>0?1.1:0.909090909;if(v<0.01)v=0.01;if(v>100)v=100;o["factor"]=round(v*1000.0)/1000.0;}}
      else if(configEditField==0){String name=o["name"]|"";if(name.length()<1)name="Custom";if(configNameCharIndex>=name.length())configNameCharIndex=name.length()-1;const char *alphabet=" ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";int n=strlen(alphabet),ix=0;for(int k=0;k<n;k++)if(name[configNameCharIndex]==alphabet[k])ix=k;ix=(ix+direction+n)%n;name.setCharAt(configNameCharIndex,alphabet[ix]);name.trim();if(!name.length())name="Custom";o["name"]=name;}
      else if(configCategory==CONFIG_ENLARGERS){
        const char *keys[]={"optical_system","head_type","light_source","filtration_system","filter_position","variable_contrast"};
        int f=(configEditField-1)%6; if(f==5)o[keys[f]]=!(o[keys[f]]|false);
        else {const char *vals0[]={"unknown","condenser","diffuser"};const char *vals1[]={"white_led","colour_led","other"};const char *vals2[]={"white_led","colour_led","other"};const char *vals3[]={"multigrade_filters","led_channel_mixing","fixed_filters","other"};const char *vals4[]={"head","below_lens","configured"};
          const char **vals=f==0?vals0:f==1?vals1:f==2?vals2:f==3?vals3:vals4;int count=f==0?3:f==4?3: f==3?4:3;int ix=0;for(int j=0;j<count;j++)if(String(o[keys[f]]|"")==vals[j])ix=j;ix=(ix+direction+count)%count;o[keys[f]]=vals[ix];}
      } else {
        JsonObject gf=o["grade_factors"].as<JsonObject>();
        int factorStart=3;
        int factorEnd=factorStart+12;
        if(configEditField>=factorStart && configEditField<factorEnd){int g=configEditField-factorStart;JsonVariant v=gf[cfgGradeKeys[g]];double value=v.isNull()?1.0:v.as<double>();value*=direction>0?1.1:0.909090909; if(value<0.01)value=0.01;if(value>100)value=100;gf[cfgGradeKeys[g]]=round(value*1000.0)/1000.0;}
        else if(configEditField==1){o[configCategory==CONFIG_PAPERS?"base":"position"] = configCategory==CONFIG_PAPERS ? ((String(o["base"]|"rc")=="rc")?"fb":"rc") : ((String(o["position"]|"configured")=="below_lens")?"configured":"below_lens");}
        else if(configEditField==2){o[configCategory==CONFIG_PAPERS?"generation":"manufacturer"] = configCategory==CONFIG_PAPERS ? ((String(o["generation"]|"current")=="current")?"iv":"current") : ((String(o["manufacturer"]|"user_configured")=="user_configured")?"custom":"user_configured");}
      }
      if(configWriteWorkingDocument(doc)){configDirty=true;configStatus="EDITED - SAVE FROM MANAGER MENU";}
    }
    updateDisplay();return;
  }
}

void handleConfigButton(bool isLeft) {
  if(configScreen==CONFIG_SCREEN_ACTIVE){
    if(isLeft){configScreen=CONFIG_SCREEN_MENU;configMenuSelection=0;}
    else {configScreen=CONFIG_SCREEN_NONE;fstopEntered=false;}
    updateDisplay();return;
  }
  if(configScreen==CONFIG_SCREEN_MENU){
    if(!isLeft){configScreen=CONFIG_SCREEN_ACTIVE;updateDisplay();return;}
    if(configMenuSelection<4){configCategory=(ConfigCategory)configMenuSelection;configProfileSelection=0;configActionSelection=0;configScreen=CONFIG_SCREEN_PROFILES;}
    else if(configMenuSelection==4){saveDarkroomSetup();}
    else {SD.remove("/darkroom_setup.work");configDirty=false;configRefreshSelection();configStatus="UNSAVED CHANGES DISCARDED";configScreen=CONFIG_SCREEN_ACTIVE;}
    updateDisplay();return;
  }
  if(configScreen==CONFIG_SCREEN_PROFILES){
    if(!isLeft){int n=configCategory==CONFIG_OVERRIDES?4:5;configActionSelection=(configActionSelection+1)%n;updateDisplay();return;}
    DynamicJsonDocument doc(24576);if(!configReadDocument(doc))return;
    JsonArray a=doc[configArrayName(configCategory)].as<JsonArray>();
    if(configCategory==CONFIG_OVERRIDES){
      if(configActionSelection==0){if(a.size()>0){configScreen=CONFIG_SCREEN_EDIT;configEditField=0;}}
      else if(configActionSelection==1){JsonObject nw=a.createNestedObject();nw["name"]="Combination override";nw["enlarger_id"]=activeEnlargerId;nw["paper_id"]=activePaperId;nw["filtration_id"]=activeFiltrationId;nw["grade"]="2";nw["factor"]=1.0;nw["user_defined"]=true;if(configWriteWorkingDocument(doc)){configDirty=true;configProfileSelection=a.size()-1;configStatus="OVERRIDE CREATED FOR ACTIVE SETUP";}}
      else if(configActionSelection==2){if(a.size()>0)configScreen=CONFIG_SCREEN_DELETE_CONFIRM;}
      else configScreen=CONFIG_SCREEN_MENU;
      updateDisplay();return;
    }
    if(configProfileSelection>=a.size())return;
    JsonObject o=a[configProfileSelection];
    if(configActionSelection==0){const char *key=configCategory==CONFIG_ENLARGERS?"enlarger_id":configCategory==CONFIG_PAPERS?"paper_id":"filtration_id";doc["active_setup"][key]=o["id"].as<const char*>();if(configWriteWorkingDocument(doc)){configDirty=true;configRefreshSelection();configStatus="ACTIVE PROFILE SELECTED";}}
    else if(configActionSelection==1){if(!(o["user_defined"]|false))configStatus="BUILT-IN - DUPLICATE TO EDIT";else{configScreen=CONFIG_SCREEN_EDIT;configEditField=0;configNameCharIndex=0;}}
    else if(configActionSelection==2){JsonObject copy=a.createNestedObject();copy.set(o);String base=String(o["id"].as<const char*>())+"_copy";String id=base;int n=2;bool exists=true;while(exists){exists=false;for(JsonObject q:a)if(String(q["id"]|"")==id)exists=true;if(exists)id=base+String(n++);}copy["id"]=id;copy["name"]=String(o["name"].as<const char*>())+" Copy";copy["user_defined"]=true;if(configWriteWorkingDocument(doc)){configDirty=true;configProfileSelection=a.size()-1;configStatus="CUSTOM COPY CREATED";}}
    else if(configActionSelection==3){if(!(o["user_defined"]|false))configStatus="BUILT-IN PROFILES PROTECTED";else configScreen=CONFIG_SCREEN_DELETE_CONFIRM;}
    else configScreen=CONFIG_SCREEN_MENU;
    updateDisplay();return;
  }
  if(configScreen==CONFIG_SCREEN_EDIT){
    if(isLeft){int limit=configCategory==CONFIG_OVERRIDES?2:(configCategory==CONFIG_ENLARGERS?7:15);configEditField=(configEditField+1)%limit;}
    else {configScreen=CONFIG_SCREEN_PROFILES;configStatus="EDIT STORED - SAVE REQUIRED";}
    updateDisplay();return;
  }
  if(configScreen==CONFIG_SCREEN_DELETE_CONFIRM){
    if(isLeft){DynamicJsonDocument d(24576);if(configReadDocument(d)){JsonArray a=d[configArrayName(configCategory)].as<JsonArray>();if(configProfileSelection<a.size()){String id=a[configProfileSelection]["id"].as<String>();String active=configCategory==CONFIG_ENLARGERS?activeEnlargerId:configCategory==CONFIG_PAPERS?activePaperId:activeFiltrationId;if(configCategory!=CONFIG_OVERRIDES && id==active)configStatus="SELECT ANOTHER ACTIVE PROFILE FIRST";else{a.remove(configProfileSelection);if(configWriteWorkingDocument(d)){configDirty=true;configStatus="PROFILE DELETED";if(configProfileSelection>=a.size())configProfileSelection=max(0,(int)a.size()-1);}}}}}
    configScreen=CONFIG_SCREEN_PROFILES;updateDisplay();return;
  }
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
  leftEncoder.lastAB = (digitalRead(LEFT_CLK) << 1) | digitalRead(LEFT_DT);
  rightEncoder.lastAB = (digitalRead(RIGHT_CLK) << 1) | digitalRead(RIGHT_DT);

  // Initialise buttons
  initialiseButton(startButton, START_BUTTON);
  initialiseButton(modeButton, MODE_BUTTON);
  initialiseButton(leftEncoderButton, LEFT_SW);
  initialiseButton(rightEncoderButton, RIGHT_SW);
  calculatorRightLastRawState = digitalRead(RIGHT_SW);
  calculatorRightStableState = calculatorRightLastRawState;
  calculatorRightLastChange = millis();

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

  currentMode = determineMode(stableSwitch1, stableSwitch2);

  lastModeChange = millis();

  // Mount microSD and load the external editable film recipe database.
  loadFilmRecipes();
  // An interrupted editing session is never promoted automatically; the original JSON remains authoritative.
  SD.remove("/darkroom_setup.work");
  SD.remove("/darkroom_setup.work.tmp");
  loadDarkroomSetup();
  if (currentMode == MODE_FILM) buildFilmOptions();

  // Initialise exposure.
  refreshExposure();

  Serial.println();
  Serial.println("DARKROOM COMPANION");
  Serial.println("SOFTWARE VERSION 0.1.12.1");
  Serial.println("--------------------");
  Serial.println(darkroomSetupLoaded ? "DARKROOM SETUP: READY" : "DARKROOM SETUP: UNAVAILABLE");

  printModeStatus();
  printSoftwareMode();
  printTime();

  updateDisplay();
}

// ---------- MAIN LOOP ----------

void readInputs() {
  updateModeSelector();

  // MODE is global outside calculator subsections. Inside the F-stop
  // strip it is context-sensitive BACK / UNDO; long press requests a new strip.
  updateModeButton();

  // Encoders.
  readEncoder(LEFT_CLK, LEFT_DT, leftEncoder, true);
  readEncoder(RIGHT_CLK, RIGHT_DT, rightEncoder, false);

  // Calculator encoder buttons.
  if (softwareMode == SOFTWARE_CALCULATOR && currentMode != MODE_FILM) {
    if (configScreen != CONFIG_SCREEN_NONE) {
      // Configuration Manager retains its original button behaviour.
      if (buttonPressed(LEFT_SW, leftEncoderButton)) handleConfigButton(true);
      if (buttonPressed(RIGHT_SW, rightEncoderButton)) handleConfigButton(false);
    } else {
      // Calculator screens use short/long right-encoder press detection.
      updateCalculatorRightEncoderButton();

      if (buttonPressed(LEFT_SW, leftEncoderButton)) {
        if (fstopEntered && lastCalculatorSection == CALC_DODGE_BURN) addOperation();
        else handleCalculatorLeftButton();
      }
    }
  }

  // In Film mode, right encoder button confirms timed prompts; encoder rotation edits setup fields.
  if (currentMode == MODE_FILM) {
    if (buttonPressed(RIGHT_SW, rightEncoderButton)) handleFilmRightButton();
  }

  // Start / pause button.
  if (buttonPressed(START_BUTTON, startButton)) toggleTimer();
}

void updateOutputs() {
  updateBuzzer();
  updateRunLed();
}

void loop() {
  // Keep polling continuous; do not add a blocking delay here.
  readInputs();

  // Restore normal display after calculator warning.
  if (calculatorWarningActive &&
      millis() - calculatorWarningStart >= CALCULATOR_WARNING_MS) {
    calculatorWarningActive = false;
    updateDisplay();
  }

  updateTimer();
  if (currentMode == MODE_FILM) updateFilmAgitation();
  updateOutputs();
  renderScreen();  // slow work goes last
}
