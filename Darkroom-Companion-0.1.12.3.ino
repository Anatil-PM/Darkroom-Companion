/*
  DARKROOM COMPANION — ESP32-S3 PORT
  Version 0.1.12.3 (ESP32-S3 N16R8 safety, pinout alignment & efficiency pass):
    - Locked N16R8 pin map (vacated Octal PSRAM 35-37 and RGB LEDs 38/48).
    - Added TFT_RST (GPIO 8) and hardware backlight control TFT_BL (GPIO 2).
    - MODE_SWITCH_1/2 configured as INPUT_PULLUP (passive DPDT safe; HIGH/HIGH = Colour/dark).
    - Dark-first setup(): selector read before TFT/LEDs; backlight enabled after first frame.
    - Cross-mode safety: pauses any running timer on physical mode change, preserves
      in-progress Film stage on accidental selector bump, guards selectedRecipeIndex
      bounds, and ignores controls in MODE_INVALID.
    - Unified dual-encoder MODE chord (LEFT_SW + RIGHT_SW) + Wokwi GPIO 42 MODE button.
    - Calibration overrides fixed (effective_grade_factors) with atomic .tmp/.bak saves
      and in-RAM Config Manager editing + 12-grade RAM factor cache.
    - Efficiency pass: removed duplicate fillScreen() calls, eliminated per-loop String
      allocations, flicker-free Film countdown + PAUSED indicator, hardware exp2f()/LUT math.

  SOFTWARE MODES: TIME -> F-STOP -> CALCULATOR -> TIME

  S3 N16R8 PIN MAP (must match diagram.json & Darkroom_Companion_Physical_Build_Plan_v2.md):
    TFT: CS 10, D/C 9, RST 8, BL 2, SCK 12, MOSI 11, MISO 13
    microSD CS 14 (shared SPI bus)
    Left encoder: CLK 16, DT 17, SW 18
    Right encoder: CLK 21, DT 39, SW 40
    START: 41   MODE (Wokwi only): 42
    Selector 1: 47   Selector 2: 15 (INPUT_PULLUP, Centre OFF = Colour/dark)
    Running LED: 4   Countdown LEDs: 5 (3s), 6 (2s), 7 (1s)
    Buzzer: 1

  Film recipes are loaded ONLY from /recipes.json on microSD.
  There is no embedded recipe database and no network dependency.
  Home Assistant / MQTT are optional future additions.
*/

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <math.h>
#include <string.h>
#include <SD.h>
#include <ArduinoJson.h>
#include "FilmRecipe.h"  // Keep custom recipe types visible to Arduino auto-generated prototypes.

// Set to 0 to suppress high-frequency countdown Serial logging in darkroom builds.
#define DEBUG_SERIAL 1

// ---------- TFT ----------

#define TFT_CS 10
#define TFT_DC 9
#define TFT_RST 8
#define TFT_BL 2
#define SD_CS 14
#define SPI_SCK 12
#define SPI_MISO 13
#define SPI_MOSI 11

Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);

// ---------- PIN ASSIGNMENTS ----------

#define LEFT_CLK 16
#define LEFT_DT 17
#define LEFT_SW 18

#define RIGHT_CLK 21
#define RIGHT_DT 39
#define RIGHT_SW 40

#define START_BUTTON 41
#define MODE_BUTTON 42

#define RUN_LED 4
#define LED_3 5
#define LED_2 6
#define LED_1 7

#define BUZZER_PIN 1

#define MODE_SWITCH_1 47
#define MODE_SWITCH_2 15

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

// Calculator exposure grade selection.
// Starts at grade 2; shared by Dodge & Burn and F-Stop Test Strip.
const char *CALCULATOR_GRADES[12] = {
  "00", "0", "0.5", "1", "1.5", "2",
  "2.5", "3", "3.5", "4", "4.5", "5"
};
int calculatorGradeIndex = 5;      // Default grade 2
int configOverrideGradeIndex = 5;  // Default grade "2" in CALCULATOR_GRADES[12]

// Pre-cached calibration factors for all 12 grades (from saved /darkroom_setup.json).
double cachedGradeFactors[12] = {
  1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
  1.0, 1.0, 1.0, 1.0, 1.0, 1.0
};
bool cachedGradeUncal[12] = {false};
bool cachedFactorUncalibrated = false;

// Persistent in-RAM Config Manager JSON document (avoids SD I/O on every encoder detent).
DynamicJsonDocument cfgDoc(24576);
bool cfgDocLoaded = false;

// Unified left/right encoder button & dual-press MODE chord tracking.
bool leftPressActive = false;
bool leftChordConsumed = false;
bool rightPressActive = false;
bool rightLongHandled = false;
bool rightChordConsumed = false;
unsigned long rightPressStarted = 0;
bool chordActive = false;
bool chordLongHandled = false;
unsigned long chordPressStarted = 0;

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
int fstopSelectedStep = 0;        // Start at step 1; step 4 is the baseline target.
int fstopIntervalIndex = 1;       // 0.25, 0.5, or 1 stop; default 0.5.
// Exact step multipliers 2^(interval) and step-0 multipliers 2^(-3 * interval).
static constexpr double FSTOP_STEP_RATIO[3]  = { 1.1892071150027210, 1.4142135623730951, 2.0 };
static constexpr double FSTOP_START_RATIO[3] = { 0.5946035575013605, 0.35355339059327376, 0.125 };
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

// B&W paper mode uses red for every TFT text/UI element. Film retains its
// established colour palette; colour/invalid modes blank the TFT upstream.
uint16_t uiColor(uint16_t color) {
  return currentMode == MODE_BW ? ILI9341_RED : color;
}

void setDisplayTextColor(uint16_t color) {
  tft.setTextColor(uiColor(color));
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
  for (int i = 0; i < 8; ++i) {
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

int stopChangesCompleted = 0, washStepIndex = 0;
bool filmPromptActive = false, genericAgitationWindow = false;
bool lastAgitationWindow = false;
String activeAgitationPrompt = "";
bool agitationEventsShown[8] = {false};

// Film countdown partial-redraw tracking (avoids 1 Hz fillRect flicker).
bool filmTimeDrawnOnce = false;
bool lastFilmPromptShown = false;
String lastFilmPromptRendered = "";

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

// ---------- RUNNING & COUNTDOWN LED STATE ----------

unsigned long lastRunLedToggle = 0;
bool runLedState = false;
int8_t lastRunLedPinState = -1;
uint8_t lastCountdownLedMask = 0xFF;

// ---------- BUZZER ----------

struct Beep {
  int frequency;
  unsigned long duration;
  unsigned long gap;
};

const int MAX_BEEP_QUEUE = 4;
Beep beepQueue[MAX_BEEP_QUEUE];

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
void updateBacklight();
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
bool configValidate(DynamicJsonDocument &doc);
void configRefreshSelectionFromDoc(DynamicJsonDocument &doc);
void cacheActiveCalibrationFactors(DynamicJsonDocument &doc);
bool saveDarkroomSetup();
void buildFilmOptions();
void handleFilmEncoder(int direction);
void handleFilmRightButton();
void handleFilmValue(int direction);
void drawFilmTime(bool fullRedraw = false);
void formatTimeMMSS(unsigned long ms, char *buf, size_t len);
bool isFilmTimerPaused();
void resolveSelectedRecipe();
void handleFilmStartButton();
void startFilmTimer(unsigned long seconds);
void handleFilmTimerComplete();
void updateFilmAgitation();
const char *getCalculatorGrade();
double getCalculatorEffectiveBaseline();
void cycleCalculatorGrade();
void updateEncoderButtons();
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

void updateBacklight() {
  bool allowLight = (currentMode == MODE_BW || currentMode == MODE_FILM);
  digitalWrite(TFT_BL, allowLight ? HIGH : LOW);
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

  // Pause any active timer (paper or film) when the physical selector moves
  // so nothing keeps running invisibly or triggers the wrong completion handler.
  if (timerRunning) {
    bankElapsed();
    timerRunning = false;
    stopBuzzer();
    lastDisplayedTenth = -1;
    Serial.println("TIMER PAUSED: physical mode selector changed.");
  }

  currentMode = newMode;

  // Enforce hardware backlight cutoff immediately before deferred rendering.
  updateBacklight();

  // Preserve an active/paused Film processing stage if the selector was bumped;
  // only reset to FILM_SETUP when idle or finished.
  if (currentMode == MODE_FILM) {
    if (filmStage == FILM_SETUP || filmStage == FILM_FINISHED) {
      filmStage = FILM_SETUP;
      filmSetupField = 0;
      buildFilmOptions();
    }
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
  Serial.print(quarterStops * 0.25f, 2);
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
  Serial.print(removedStops * 0.25f, 2);
  Serial.println(" stops");
  Serial.println("--------------------");

  showCalculatorMessage("LAST OP REMOVED");
}

// ---------- EXPOSURE CALCULATION ----------

void refreshExposure() {
  if (softwareMode == SOFTWARE_TIME) {
    exposureTenths = (unsigned long)baselineSeconds * 10UL;
  } else {
    // Exposure = baseline x 2^(stop adjustment) using single-precision FPU.
    float stopAdjustment = quarterStops * 0.25f;
    float calculated = (float)baselineSeconds * exp2f(stopAdjustment);

    // Round to nearest 0.1 second.
    long rounded = lroundf(calculated * 10.0f);
    if (rounded < 1L) rounded = 1L;
    if (rounded > 59990L) rounded = 59990L;
    exposureTenths = (unsigned long)rounded;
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
  Serial.print(quarterStops * 0.25f, 2);
  Serial.println(" stops");

  refreshExposure();
}

// ---------- RUNNING LED ----------

void setRunLedOutput(bool on) {
  int8_t nextState = on ? 1 : 0;
  runLedState = on;
  if (nextState != lastRunLedPinState) {
    lastRunLedPinState = nextState;
    digitalWrite(RUN_LED, on ? HIGH : LOW);
  }
}

void updateRunLed() {
  if (currentMode == MODE_COLOUR || currentMode == MODE_INVALID) {
    setRunLedOutput(false);
    return;
  }

  if (!timerRunning) {
    setRunLedOutput(true);
    return;
  }

  unsigned long now = millis();

  if (now - lastRunLedToggle >= RUN_LED_INTERVAL) {
    lastRunLedToggle = now;
    setRunLedOutput(!runLedState);
  }
}

// ---------- COUNTDOWN LEDS ----------

void setCountdownLedMask(uint8_t mask) {
  if (mask == lastCountdownLedMask) return;
  lastCountdownLedMask = mask;
  digitalWrite(LED_3, (mask & 0x04) ? HIGH : LOW);
  digitalWrite(LED_2, (mask & 0x02) ? HIGH : LOW);
  digitalWrite(LED_1, (mask & 0x01) ? HIGH : LOW);
}

void updateCountdownLeds() {
  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID ||
      !timerRunning ||
      (currentMode == MODE_FILM && filmStage != FILM_DEVELOP && filmStage != FILM_FIX_RUNNING)) {
    setCountdownLedMask(0);
    return;
  }

  unsigned long secondsRemaining = (remainingMs + 999UL) / 1000UL;
  uint8_t mask = 0;
  if (secondsRemaining >= 3) mask |= 0x04;
  if (secondsRemaining >= 2) mask |= 0x02;
  if (secondsRemaining >= 1) mask |= 0x01;
  setCountdownLedMask(mask);
}

// ---------- CALCULATOR SUBSECTION / F-STOP TEST STRIP ----------

void calculateFStopStrip() {
  const double ratio = FSTOP_STEP_RATIO[fstopIntervalIndex];

  // Use the grade-calibrated baseline for all strip exposures.
  double target = getCalculatorEffectiveBaseline() * FSTOP_START_RATIO[fstopIntervalIndex];

  for (int i = 0; i < 7; i++) {
    fstopTargets[i] = target;

    // Preserve additive test-strip exposure times.
    fstopAdditional[i] = (i == 0)
      ? target
      : target - fstopTargets[i - 1];

    target *= ratio;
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
  double rawMs = fstopAdditional[step] * 1000.0;
  if (!isfinite(rawMs) || rawMs < 1.0) rawMs = 1.0;
  if (rawMs > 5999000.0) rawMs = 5999000.0;
  unsigned long duration = (unsigned long)llround(rawMs);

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
      if (currentMode != MODE_BW) {
        tft.fillRoundRect(7, y - 4, 306, 32, 4, ILI9341_DARKCYAN);
      }
      tft.drawRoundRect(7, y - 4, 306, 32, 4, uiColor(ILI9341_YELLOW));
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
  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(8, 7);
  tft.print("F-STOP TEST STRIP");

  tft.setTextSize(1);
  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(8, 30);

  const char *intervalLabels[3] = {"1/4", "1/2", "1"};
  double effBase = getCalculatorEffectiveBaseline();
  tft.print("G:");
  tft.print(getCalculatorGrade());
  tft.print("  INT:");
  tft.print(intervalLabels[fstopIntervalIndex]);
  tft.print("  BASE:");
  tft.print(baselineSeconds);
  tft.print("s  EFF:");
  tft.print(effBase, 1);
  tft.print("s");
  if (cachedFactorUncalibrated) tft.print(" *UNCAL");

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
    tft.print("LEFT: INTERVAL     RIGHT: BASELINE");
    tft.setCursor(8, 224);
    tft.print("PUSH L: START  MODE: BACK  HOLD R: GRADE");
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
  setDisplayTextColor(ILI9341_YELLOW);
  tft.setTextSize(4);
  tft.setCursor(8, 91);
  if (timerRunning || (elapsedMs > 0 && remainingMs > 0)) {
    // Match updateDisplayTime(): round UP to tenths so 0.0s never shows while running.
    unsigned long tenths = (remainingMs + 99UL) / 100UL;
    tft.print(tenths / 10UL);
    tft.print(".");
    tft.print(tenths % 10UL);
  } else {
    tft.print(fstopAdditional[fstopSelectedStep], 1);
  }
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
  unsigned long tenths = (remainingMs + 99UL) / 100UL;
  char value[16];
  char padded[16];
  snprintf(value, sizeof(value), "%lu.%lus", tenths / 10UL, tenths % 10UL);
  snprintf(padded, sizeof(padded), "%-7s", value);

  tft.setTextColor(uiColor(ILI9341_YELLOW), ILI9341_BLACK);
  tft.setTextSize(4);
  tft.setCursor(8, 91);
  tft.print(padded);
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
    fstopSelectedStep = 0;
    fstopAwaitingConfirmation = false;
    fstopUndoStep = -1;
    timerRunning = false;
    fstopScreen = FSTOP_SCREEN_SETUP;
    calculateFStopStrip();
    updateCountdownLeds();
    updateRunLed();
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
      if (configScreen == CONFIG_SCREEN_EDIT) {
        configScreen = CONFIG_SCREEN_PROFILES;
        configStatus = configDirty ? "DRAFT UPDATED - MODE FOR SAVE MENU" : "";
      } else if (configScreen == CONFIG_SCREEN_DELETE_CONFIRM) {
        configScreen = CONFIG_SCREEN_PROFILES;
      } else if (configScreen == CONFIG_SCREEN_PROFILES) {
        configScreen = CONFIG_SCREEN_MENU;
        if (configDirty) {
          configMenuSelection = 4;  // Auto-highlight SAVE CHANGES
          configStatus = "UNSAVED: PUSH LEFT TO SAVE OR DISCARD";
        }
      } else if (configScreen == CONFIG_SCREEN_MENU) {
        if (configDirty) {
          configMenuSelection = 4;
          configStatus = "SAVE OR DISCARD BEFORE LEAVING";
        } else {
          configScreen = CONFIG_SCREEN_ACTIVE;
          configStatus = "";
        }
      } else if (configScreen == CONFIG_SCREEN_ACTIVE) {
        if (configDirty) {
          configScreen = CONFIG_SCREEN_MENU;
          configMenuSelection = 4;
          configStatus = "UNSAVED: SAVE OR DISCARD FIRST";
        } else {
          configScreen = CONFIG_SCREEN_NONE;
          fstopEntered = false;
          configStatus = "";
        }
      }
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

void updateButtonEdges(int pin, ButtonState &button, bool &wentLow, bool &wentHigh) {
  wentLow = false;
  wentHigh = false;

  int rawState = digitalRead(pin);
  unsigned long now = millis();

  if (rawState != button.lastRawState) {
    button.lastRawState = rawState;
    button.lastChange = now;
  }

  if (now - button.lastChange >= DEBOUNCE_MS && rawState != button.stableState) {
    button.stableState = rawState;
    if (button.stableState == LOW) wentLow = true;
    else wentHigh = true;
  }
}

void dispatchLeftEncoderShortPress() {
  if (currentMode == MODE_FILM) return;
  if (softwareMode != SOFTWARE_CALCULATOR) return;

  if (configScreen != CONFIG_SCREEN_NONE) {
    handleConfigButton(true);
  } else if (fstopEntered && lastCalculatorSection == CALC_DODGE_BURN) {
    addOperation();
  } else {
    handleCalculatorLeftButton();
  }
}

void dispatchRightEncoderShortPress() {
  if (currentMode == MODE_FILM) {
    handleFilmRightButton();
    return;
  }
  if (softwareMode != SOFTWARE_CALCULATOR) return;

  if (configScreen != CONFIG_SCREEN_NONE) {
    handleConfigButton(false);
  } else {
    handleCalculatorRightEncoderShortPress();
  }
}

void updateEncoderButtons() {
  unsigned long now = millis();
  bool leftLow = false, leftHigh = false;
  bool rightLow = false, rightHigh = false;

  // Always poll both encoder switches so debouncers never go stale across modes.
  updateButtonEdges(LEFT_SW, leftEncoderButton, leftLow, leftHigh);
  updateButtonEdges(RIGHT_SW, rightEncoderButton, rightLow, rightHigh);

  if (leftLow) {
    leftPressActive = true;
    leftChordConsumed = false;
  }
  if (rightLow) {
    rightPressActive = true;
    rightLongHandled = false;
    rightChordConsumed = false;
    rightPressStarted = now;
  }

  // Dual-encoder press (LEFT + RIGHT held together) acts as physical MODE.
  if (leftEncoderButton.stableState == LOW &&
      rightEncoderButton.stableState == LOW &&
      !chordActive &&
      !rightLongHandled) {
    chordActive = true;
    chordLongHandled = false;
    chordPressStarted = now;
    leftChordConsumed = true;
    rightChordConsumed = true;
  }

  // Long dual-press (>= 1200ms) fires long MODE (e.g. NEW STRIP).
  if (chordActive && !chordLongHandled &&
      now - chordPressStarted >= 1200UL) {
    chordLongHandled = true;
    handleCalculatorMode(true);
  }

  // Short dual-press fires once as soon as either encoder button releases.
  if (chordActive && (leftHigh || rightHigh)) {
    if (!chordLongHandled) {
      chordLongHandled = true;
      handleCalculatorMode(false);
    }
  }

  // Single LEFT release (only if not part of a MODE chord).
  if (leftHigh) {
    if (leftPressActive && !leftChordConsumed) {
      dispatchLeftEncoderShortPress();
    }
    leftPressActive = false;
  }

  // Single RIGHT release (only if not part of a chord or grade long-press).
  if (rightHigh) {
    if (rightPressActive && !rightLongHandled && !rightChordConsumed) {
      dispatchRightEncoderShortPress();
    }
    rightPressActive = false;
  }

  // Clear chord lock once both encoder buttons are released.
  if (leftEncoderButton.stableState == HIGH &&
      rightEncoderButton.stableState == HIGH) {
    chordActive = false;
    chordLongHandled = false;
    leftChordConsumed = false;
    rightChordConsumed = false;
  }

  // Single RIGHT long-press (>= 1000ms) cycles grade in calculator screens.
  if (rightPressActive &&
      rightEncoderButton.stableState == LOW &&
      !rightLongHandled &&
      !chordActive &&
      !rightChordConsumed &&
      currentMode != MODE_FILM &&
      softwareMode == SOFTWARE_CALCULATOR &&
      configScreen == CONFIG_SCREEN_NONE &&
      now - rightPressStarted >= 1000UL) {
    rightLongHandled = true;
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

  // Compute effective baseline first so cachedFactorUncalibrated is up to date.
  const double effectiveBaseline = getCalculatorEffectiveBaseline();

  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(8, 6);
  tft.print("DODGE & BURN");

  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(8, 28);
  tft.print(currentMode == MODE_BW ? "B&W PAPER" : "FILM");
  tft.setCursor(92, 28);
  tft.print("G:");
  tft.print(getCalculatorGrade());
  tft.print("  EFF:");
  tft.print(effectiveBaseline, 1);
  tft.print("s");
  if (cachedFactorUncalibrated) tft.print(" *UNCAL");

  setDisplayTextColor(ILI9341_WHITE);
  tft.setCursor(8, 42);
  tft.print("BASE: ");
  tft.print((double)baselineSeconds, 1);
  tft.print("s");

  tft.setCursor(132, 42);
  tft.print("NEXT: ");
  if (quarterStops < 0) tft.print("DODGE");
  else if (quarterStops > 0) tft.print("BURN");
  else tft.print("NO ADJUST");

  tft.setCursor(8, 56);
  tft.print("ADJUST: ");
  if (quarterStops > 0) tft.print("+");
  tft.print(quarterStops * 0.25f, 2);
  tft.print(" STOP");

  tft.drawFastHLine(8, 69, 304, uiColor(ILI9341_RED));

  tft.setCursor(8, 74);
  setDisplayTextColor(ILI9341_YELLOW);
  tft.print("EXPOSURE PLAN");

  setDisplayTextColor(ILI9341_WHITE);

  int row = 0;
  const int firstY = 88;
  const int rowHeight = 12;

  double dodgeTotalSeconds = 0.0;
  double cumulativeBurnSeconds = effectiveBaseline;

  // PASS 1: DODGES
  int dodgeNumber = 0;
  for (int i = 0; i < operationCount; i++) {
    if (operationPlan[i].type != OPERATION_DODGE) continue;

    dodgeNumber++;
    int savedStops = operationPlan[i].quarterStops;

    double targetExposure = effectiveBaseline * (double)exp2f((float)savedStops * 0.25f);
    double dodgeSeconds = effectiveBaseline - targetExposure;
    dodgeTotalSeconds += dodgeSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(8, y);
    tft.print("DODGE ");
    tft.print(dodgeNumber);

    tft.setCursor(64, y);
    tft.print(savedStops * 0.25f, 2);
    tft.print("st");

    tft.setCursor(122, y);
    tft.print("EXP ");
    tft.print(dodgeSeconds, 1);
    tft.print("s");
  }

  // MAKE UP TO BASELINE
  if (dodgeNumber > 0) {
    double makeUpSeconds = effectiveBaseline - dodgeTotalSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(8, y);
    setDisplayTextColor(ILI9341_CYAN);
    tft.print("MAKE UP TO BASE");

    tft.setCursor(122, y);
    if (makeUpSeconds < -0.000001) {
      setDisplayTextColor(ILI9341_RED);
      tft.print("INVALID PLAN");
    } else {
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

    double burnSeconds = effectiveBaseline * ((double)exp2f((float)savedStops * 0.25f) - 1.0);
    cumulativeBurnSeconds += burnSeconds;

    int y = firstY + (row * rowHeight);
    row++;

    tft.setCursor(8, y);
    tft.print("BURN ");
    tft.print(burnNumber);

    tft.setCursor(64, y);
    if (savedStops > 0) tft.print("+");
    tft.print(savedStops * 0.25f, 2);
    tft.print("st");

    tft.setCursor(122, y);
    tft.print("EXP ");
    tft.print(burnSeconds, 1);
    tft.print("s");

    tft.setCursor(202, y);
    tft.print("TOT ");
    tft.print(cumulativeBurnSeconds, 1);
    tft.print("s");
  }

  // PLAN STATUS
  if (operationCount >= MAX_OPERATIONS) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 198);
    tft.print("PLAN FULL (MAX 8 OPERATIONS)");
  }

  // Persistent control guidance, safely within 320x240.
  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(8, 212);
  tft.print("LEFT: STOPS   RIGHT: BASE   HOLD R: GRADE");
  tft.setCursor(8, 224);
  tft.print("PUSH L: ADD   PUSH R: UNDO  MODE: BACK");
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
      drawFilmTime(false);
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

  // Static "SEC" label drawn once; updateDisplayTime() updates digits only.
  setDisplayTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(235, 95);
  tft.print("SEC");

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
    tft.print(quarterStops * 0.25f, 2);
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
  if (currentMode == MODE_FILM) { drawFilmTime(false); return; }
  if (currentMode == MODE_COLOUR || currentMode == MODE_INVALID) return;

  unsigned long tenths = (remainingMs + 99UL) / 100UL;

  char value[16];
  char padded[16];
  snprintf(value, sizeof(value), "%lu.%lu", tenths / 10UL, tenths % 10UL);
  snprintf(padded, sizeof(padded), "%-6s", value);

  tft.setTextColor(uiColor(ILI9341_WHITE), ILI9341_BLACK);
  tft.setTextSize(5);
  tft.setCursor(25, 75);
  tft.print(padded);
}

// ---------- BUZZER ----------

void queueBeeps(int count, int frequency, int duration) {
  // Always silence any active tone before replacing the queue.
  noTone(BUZZER_PIN);
  buzzerActive = false;
  beepGap = false;
  beepIndex = 0;

  if (count <= 0 || frequency <= 0 || duration <= 0) {
    beepCount = 0;
    return;
  }

  if (count > MAX_BEEP_QUEUE) count = MAX_BEEP_QUEUE;
  beepCount = count;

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
    setRunLedOutput(true);
    updateCountdownLeds();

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
  bool isFilm = (currentMode == MODE_FILM);

  // Film stop baths are deliberately silent. Film development/fixer retain
  // only the final 3/2/1 countdown; quarter/half progress alerts are disabled.
  if (isFilm && filmStage != FILM_DEVELOP && filmStage != FILM_FIX_RUNNING) return;

  // Priority 1: final 3/2/1 countdown (most urgent crossed threshold wins).
  for (int seconds = 1; seconds <= 3; seconds++) {
    unsigned long leadMs = (unsigned long)seconds * 1000UL;
    if (totalMs <= leadMs) continue;
    unsigned long threshold = totalMs - leadMs;
    if (previousElapsed < threshold && currentElapsed >= threshold) {
      queueBeeps(seconds, 2000, 90);
      Serial.print(seconds);
      Serial.println(" SECONDS REMAINING");
      return;  // Avoid overwriting with a lower-priority progress alert on the same tick.
    }
  }

  // Priority 2: paper progress alerts (quarter / halfway / three-quarters).
  if (!isFilm && totalMs >= 5000UL) {
    unsigned long q1 = totalMs / 4UL;
    unsigned long q2 = totalMs / 2UL;
    unsigned long q3 = (totalMs * 3UL) / 4UL;

    if (totalMs > 20000UL && previousElapsed < q3 && currentElapsed >= q3) {
      queueBeeps(3, 1500, 100);
      Serial.println("THREE QUARTERS WAY");
    } else if (previousElapsed < q2 && currentElapsed >= q2) {
      queueBeeps(2, 1500, 100);
      Serial.println("HALFWAY");
    } else if (previousElapsed < q1 && currentElapsed >= q1) {
      queueBeeps(1, 1500, 100);
      Serial.println("QUARTER WAY");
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

    timerRunning = false;

    setCountdownLedMask(0);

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

  int tenth = (currentMode == MODE_FILM) ? (int)((remainingMs + 999UL) / 1000UL) : (int)((remainingMs + 99UL) / 100UL);

  if (tenth != lastDisplayedTenth) {
    lastDisplayedTenth = tenth;
    printTime();
    timeDirty = true;
  }
}

// ---------- SERIAL DISPLAY ----------

void printTime() {
#if DEBUG_SERIAL
  if (currentMode == MODE_FILM) {
    char buf[12];
    formatTimeMMSS(remainingMs, buf, sizeof(buf));
    Serial.println(buf);
    return;
  }

  unsigned long tenths = (remainingMs + 99UL) / 100UL;

  Serial.print(tenths / 10UL);
  Serial.print(".");
  Serial.print(tenths % 10UL);
  Serial.println(" seconds");
#endif
}

// ---------- RECIPE DATABASE / JSON PROCESS ENGINE ----------

void clearRecipe(FilmRecipe &r) {
  r.film = ""; r.format = ""; r.developer = ""; r.dilution = "";
  r.stopName = "None"; r.stopMethod = "none"; r.fixerName = "None";
  r.agitationType = "none"; r.agitationPrompt = ""; r.fixerAgitationType = "none";
  r.ei = 0; r.baseSeconds = 0; r.agitationInitialSeconds = 0;
  r.agitationIntervalSeconds = 0; r.agitationDurationSeconds = 0;
  r.fixerAgitationInitialSeconds = 60; r.fixerAgitationIntervalSeconds = 60; r.fixerAgitationDurationSeconds = 10;
  r.devBeepEnabled = true; r.fixBeepEnabled = true; r.devBeepFrequency = 1800; r.fixBeepFrequency = 1800;
  r.devBeepDuration = 100; r.fixBeepDuration = 100;
  r.stopSeconds = 0; r.fixSeconds = 0; r.stopChanges = 0; r.testRecipe = false;
  r.agitationEventCount = 0; r.washStepCount = 0;
}

void clearRecipeDatabase() {
  filmRecipeCount = 0;
  selectedRecipeIndex = -1;
  selectedFilm = "";
  selectedFormat = "";
  selectedDeveloper = "";
  selectedStop = "";
  selectedFixer = "";
  selectedEI = 0;
}

bool sameDefault(JsonObject d, const FilmRecipe &r) {
  if (d.isNull()) return false;
  if (strcmp(d["film"] | "", r.film.c_str()) != 0) return false;
  if (strcmp(d["format"] | "", r.format.c_str()) != 0) return false;
  if ((int)(d["ei"] | 0) != r.ei) return false;
  if (d.containsKey("developer") && strcmp(d["developer"] | "", r.developer.c_str()) != 0) return false;
  if (d.containsKey("dilution") && strcmp(d["dilution"] | "", r.dilution.c_str()) != 0) return false;
  return true;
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

  DynamicJsonDocument doc(49152);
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

// Load the user-editable enlarger, paper and filtration configuration into
// cfgDoc and pre-cache all 12 active grade calibration factors in RAM.
void loadDarkroomSetup() {
  cfgDoc.clear();
  cfgDocLoaded = false;
  darkroomSetupLoaded = false;
  cachedFactorUncalibrated = false;
  for (int g = 0; g < 12; g++) {
    cachedGradeFactors[g] = 1.0;
    cachedGradeUncal[g] = false;
  }
  activeEnlargerId = "";
  activePaperId = "";
  activeFiltrationId = "";
  activeEnlargerName = "";
  activePaperName = "";
  activeFiltrationName = "";

  // Power-loss recovery: if a save was interrupted between renaming
  // /darkroom_setup.json -> .bak and .tmp -> .json, restore the valid backup.
  if (!SD.exists("/darkroom_setup.json") && SD.exists("/darkroom_setup.bak")) {
    File bak = SD.open("/darkroom_setup.bak", FILE_READ);
    bool bakOK = bak && !deserializeJson(cfgDoc, bak) && configValidate(cfgDoc);
    if (bak) bak.close();
    cfgDoc.clear();
    if (bakOK && SD.rename("/darkroom_setup.bak", "/darkroom_setup.json")) {
      Serial.println("WARNING: restored /darkroom_setup.json from valid .bak backup.");
    }
  }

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

  DeserializationError err = deserializeJson(cfgDoc, file);
  file.close();
  if (err) {
    Serial.print("ERROR parsing darkroom_setup.json: ");
    Serial.println(err.c_str());
    cfgDoc.clear();
    return;
  }

  if (!configValidate(cfgDoc)) {
    Serial.println("ERROR: /darkroom_setup.json failed schema validation.");
    cfgDoc.clear();
    return;
  }

  configRefreshSelectionFromDoc(cfgDoc);

  if (!activeEnlargerName.length() ||
      !activePaperName.length() ||
      !activeFiltrationName.length()) {
    Serial.println("ERROR: active_setup references an unknown enlarger, paper or filtration profile.");
    cfgDoc.clear();
    return;
  }

  cacheActiveCalibrationFactors(cfgDoc);
  cfgDocLoaded = true;
  darkroomSetupLoaded = true;

  Serial.println("SUCCESS: loaded darkroom setup configuration.");
  Serial.print("Active enlarger: "); Serial.println(activeEnlargerName);
  Serial.print("Active paper: "); Serial.println(activePaperName);
  Serial.print("Active filtration: "); Serial.println(activeFiltrationName);
}

bool recipeMatchesThrough(const FilmRecipe &r, int field) {
  if (field >= 1 && r.film != selectedFilm) return false;
  if (field >= 2 && r.format != selectedFormat) return false;
  if (field >= 3 && r.ei != selectedEI) return false;
  if (field >= 4 && r.developer != selectedDeveloper) return false;
  if (field >= 5 && r.stopName != selectedStop) return false;
  return true;
}

bool sameFieldValue(const FilmRecipe &a, const FilmRecipe &b, int field) {
  switch (field) {
    case 0: return a.film == b.film;
    case 1: return a.format == b.format;
    case 2: return a.ei == b.ei;
    case 3: return a.developer == b.developer;
    case 4: return a.stopName == b.stopName;
    case 5: return a.fixerName == b.fixerName;
  }
  return false;
}

bool recipeMatchesSelectedField(const FilmRecipe &r, int field) {
  switch (field) {
    case 0: return r.film == selectedFilm;
    case 1: return r.format == selectedFormat;
    case 2: return r.ei == selectedEI;
    case 3: return r.developer == selectedDeveloper;
    case 4: return r.stopName == selectedStop;
    case 5: return r.fixerName == selectedFixer;
  }
  return false;
}

// Single-pass O(N) unique option collector with zero String heap allocations.
int collectFieldOptions(int field, int outIdx[MAX_FILM_RECIPES]) {
  int count = 0;
  for (int i = 0; i < filmRecipeCount; i++) {
    if (!recipeMatchesThrough(filmRecipes[i], field)) continue;
    bool duplicate = false;
    for (int j = 0; j < count; j++) {
      if (sameFieldValue(filmRecipes[i], filmRecipes[outIdx[j]], field)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate && count < MAX_FILM_RECIPES) {
      outIdx[count++] = i;
    }
  }
  return count;
}

void resolveSelectedRecipe() {
  selectedRecipeIndex = -1;
  for (int i = 0; i < filmRecipeCount; i++) {
    const FilmRecipe &r = filmRecipes[i];
    if (r.film == selectedFilm && r.format == selectedFormat && r.ei == selectedEI &&
        r.developer == selectedDeveloper && r.stopName == selectedStop && r.fixerName == selectedFixer) {
      selectedRecipeIndex = i;
      break;
    }
  }
  if (selectedRecipeIndex < 0) Serial.println("WARNING: selected parameter combination has no complete recipe.");
}

void buildFilmOptions() { resolveSelectedRecipe(); }

void handleFilmEncoder(int direction) {
  if (filmStage != FILM_SETUP || timerRunning) return;
  filmSetupField += direction;
  if (filmSetupField < 0) filmSetupField = 6;
  if (filmSetupField > 6) filmSetupField = 0;
  updateDisplay();
}

void handleFilmRightButton() {
  if (currentMode != MODE_FILM) return;
  if (filmStage == FILM_AGITATION_CONFIRM) {
    filmPromptActive = false;
    activeAgitationPrompt = "";
    if (selectedRecipeIndex >= 0 && selectedRecipeIndex < filmRecipeCount) {
      FilmRecipe &r = filmRecipes[selectedRecipeIndex];
      if (r.stopMethod != "none" && r.stopChanges > 0) filmStage = FILM_STOP_WAIT;
      else if (r.fixSeconds > 0) filmStage = FILM_FIX_WAIT;
      else if (r.washStepCount > 0) { filmStage = FILM_WASH_STEP; washStepIndex = 0; }
      else filmStage = FILM_FINISHED;
    }
    updateDisplay();
    Serial.println("Agitation confirmation accepted.");
    return;
  }
  if (filmStage == FILM_DEVELOP && filmPromptActive) {
    filmPromptActive = false;
    activeAgitationPrompt = "";
    if (selectedRecipeIndex >= 0 && selectedRecipeIndex < filmRecipeCount &&
        filmRecipes[selectedRecipeIndex].devBeepEnabled) {
      queueBeeps(1, filmRecipes[selectedRecipeIndex].devBeepFrequency,
                    filmRecipes[selectedRecipeIndex].devBeepDuration);
    }
    filmPanelDirty = true;
    Serial.println("Agitation event confirmed.");
    return;
  }
  // In setup, values are changed by rotating the RIGHT encoder, not pressing it.
}

void handleFilmValue(int direction) {
  if (filmStage != FILM_SETUP || timerRunning) return;
  if (filmSetupField == 6) {
    selectedTemperatureC += direction;
    if (selectedTemperatureC < 18) selectedTemperatureC = 27;
    if (selectedTemperatureC > 27) selectedTemperatureC = 18;
    updateDisplay();
    return;
  }

  int optIdx[MAX_FILM_RECIPES];
  int n = collectFieldOptions(filmSetupField, optIdx);
  if (n <= 1) return;

  int idx = 0;
  for (int i = 0; i < n; i++) {
    if (recipeMatchesSelectedField(filmRecipes[optIdx[i]], filmSetupField)) {
      idx = i;
      break;
    }
  }

  int nextIndex = (idx + direction + n) % n;
  int match = optIdx[nextIndex];
  selectedRecipeIndex = match;
  const FilmRecipe &r = filmRecipes[match];
  selectedFilm = r.film;
  selectedFormat = r.format;
  selectedEI = r.ei;
  selectedDeveloper = r.developer;
  selectedStop = r.stopName;
  selectedFixer = r.fixerName;
  resolveSelectedRecipe();
  updateDisplay();
}

void startFilmTimer(unsigned long seconds) {
  configuredExposureMs = seconds * 1000UL;
  remainingMs = configuredExposureMs;
  elapsedMs = 0;
  timerRunning = true;
  lastDisplayedTenth = -1;
  genericAgitationWindow = false;
  lastAgitationWindow = false;
  stopBuzzer();
  // The recipe-configured agitation-window transition supplies the start cue.
  updateDisplay();
  renderScreen();  // draw before the clock starts
  lastTick = millis();
  updateCountdownLeds();
  updateRunLed();
}

void handleFilmStartButton() {
  if (filmStage == FILM_SETUP) {
    resolveSelectedRecipe();
    if (selectedRecipeIndex < 0) {
      Serial.println("No complete matching recipe. Check selected fields.");
      return;
    }
    FilmRecipe &r = filmRecipes[selectedRecipeIndex];
    unsigned long compensatedSeconds = 0;
    if (!getIlfordCompensatedSeconds(r.baseSeconds, selectedTemperatureC, compensatedSeconds)) {
      Serial.println("ERROR: Ilford chart has no supported value for this base time/temperature.");
      Serial.println("Use a 4:00-25:00 base time on a 30-second row, or select 20C for the unchanged recipe time.");
      updateDisplay();
      return;
    }
    filmStage = FILM_DEVELOP;
    filmPromptActive = false;
    genericAgitationWindow = false;
    lastAgitationWindow = false;
    stopChangesCompleted = 0;
    washStepIndex = 0;
    for (int i = 0; i < 8; i++) agitationEventsShown[i] = false;

    char baseBuf[12], compBuf[12];
    formatTimeMMSS(r.baseSeconds * 1000UL, baseBuf, sizeof(baseBuf));
    formatTimeMMSS(compensatedSeconds * 1000UL, compBuf, sizeof(compBuf));
    Serial.println("FILM DEVELOPMENT STARTED");
    Serial.print("Recipe: "); Serial.print(r.film); Serial.print(" / ");
    Serial.print(r.format); Serial.print(" / EI "); Serial.println(r.ei);
    Serial.print("Developer base: "); Serial.print(baseBuf);
    Serial.print(" | Temperature: "); Serial.print(selectedTemperatureC);
    Serial.print("C | Compensated: "); Serial.println(compBuf);
    if (compensatedSeconds < 300) {
      Serial.println("WARNING: Ilford does not recommend development times below 5:00 due to uneven-development risk.");
    }
    startFilmTimer(compensatedSeconds);
    return;
  }

  if (filmStage == FILM_AGITATION_CONFIRM) { handleFilmRightButton(); return; }
  if (selectedRecipeIndex < 0 || selectedRecipeIndex >= filmRecipeCount) {
    Serial.println("ERROR: no valid recipe selected.");
    filmStage = FILM_SETUP;
    updateDisplay();
    return;
  }
  if (filmStage == FILM_STOP_WAIT) { filmStage = FILM_STOP_RUNNING; startFilmTimer(filmRecipes[selectedRecipeIndex].stopSeconds); return; }
  if (filmStage == FILM_FIX_WAIT) { filmStage = FILM_FIX_RUNNING; startFilmTimer(filmRecipes[selectedRecipeIndex].fixSeconds); return; }
  if (filmStage == FILM_WASH_STEP) {
    washStepIndex++;
    if (washStepIndex >= filmRecipes[selectedRecipeIndex].washStepCount) filmStage = FILM_FINISHED;
    updateDisplay();
    return;
  }
  if (filmStage == FILM_FINISHED) {
    filmStage = FILM_SETUP;
    stopChangesCompleted = 0;
    washStepIndex = 0;
    updateDisplay();
    return;
  }
  if (filmStage == FILM_DEVELOP || filmStage == FILM_FIX_RUNNING || filmStage == FILM_STOP_RUNNING) {
    if (timerRunning) {
      bankElapsed();
      if (remainingMs == 0) return;  // updateTimer() will complete it
      timerRunning = false;
      stopBuzzer();
      updateDisplay();
      Serial.println("FILM TIMER PAUSED");
    } else if (remainingMs > 0) {
      timerRunning = true;
      updateDisplay();
      renderScreen();
      lastTick = millis();
      Serial.println("FILM TIMER RESUMED");
    }
    updateCountdownLeds();
    updateRunLed();
  }
}

void handleFilmTimerComplete() {
  if (selectedRecipeIndex < 0 || selectedRecipeIndex >= filmRecipeCount) {
    Serial.println("ERROR: film completion ignored (no valid recipe selected).");
    filmStage = FILM_SETUP;
    updateDisplay();
    return;
  }
  FilmRecipe &r = filmRecipes[selectedRecipeIndex];
  // If a timed stage ends during an agitation window, announce that the
  // prompt has ended before moving to the next process stage.
  bool customPromptWasActive = (filmStage == FILM_DEVELOP && filmPromptActive);
  if (genericAgitationWindow || customPromptWasActive) {
    bool enabled = (filmStage == FILM_DEVELOP) ? r.devBeepEnabled : r.fixBeepEnabled;
    int frequency = (filmStage == FILM_DEVELOP) ? r.devBeepFrequency : r.fixBeepFrequency;
    int duration = (filmStage == FILM_DEVELOP) ? r.devBeepDuration : r.fixBeepDuration;
    if (enabled) queueBeeps(1, frequency, duration);
  }
  genericAgitationWindow = false;
  lastAgitationWindow = false;
  filmPromptActive = false;
  activeAgitationPrompt = "";
  if (filmStage == FILM_DEVELOP) {
    if (r.stopMethod != "none" && r.stopChanges > 0) {
      filmStage = FILM_STOP_WAIT;
      stopChangesCompleted = 0;
      Serial.println("DEVELOPMENT COMPLETE. Stop bath ready.");
    } else if (r.fixSeconds > 0) {
      filmStage = FILM_FIX_WAIT;
      Serial.println("DEVELOPMENT COMPLETE. Fixer ready.");
    } else {
      filmStage = FILM_FINISHED;
      Serial.println("DEVELOPMENT COMPLETE. Process finished.");
    }
  } else if (filmStage == FILM_STOP_RUNNING) {
    stopChangesCompleted++;
    if (stopChangesCompleted >= r.stopChanges) {
      filmStage = (r.fixSeconds > 0 ? FILM_FIX_WAIT : (r.washStepCount ? FILM_WASH_STEP : FILM_FINISHED));
    } else {
      filmStage = FILM_STOP_WAIT;
    }
  } else if (filmStage == FILM_FIX_RUNNING) {
    washStepIndex = 0;
    filmStage = r.washStepCount ? FILM_WASH_STEP : FILM_FINISHED;
    Serial.println("FIX COMPLETE.");
  }
  updateDisplay();
}

void updateFilmAgitation() {
  if (!timerRunning || selectedRecipeIndex < 0 || selectedRecipeIndex >= filmRecipeCount) return;
  bool isDeveloper = (filmStage == FILM_DEVELOP);
  bool isFixer = (filmStage == FILM_FIX_RUNNING);
  if (!isDeveloper && !isFixer) return;

  const FilmRecipe &r = filmRecipes[selectedRecipeIndex];
  const String &type = isDeveloper ? r.agitationType : r.fixerAgitationType;
  unsigned long initial = (isDeveloper ? r.agitationInitialSeconds : r.fixerAgitationInitialSeconds) * 1000UL;
  unsigned long interval = (isDeveloper ? r.agitationIntervalSeconds : r.fixerAgitationIntervalSeconds) * 1000UL;
  unsigned long duration = (isDeveloper ? r.agitationDurationSeconds : r.fixerAgitationDurationSeconds) * 1000UL;
  bool enabled = isDeveloper ? r.devBeepEnabled : r.fixBeepEnabled;
  int frequency = isDeveloper ? r.devBeepFrequency : r.fixBeepFrequency;
  int beepDuration = isDeveloper ? r.devBeepDuration : r.fixBeepDuration;

  bool wasWindow = genericAgitationWindow;
  if (type == "ilford_standard") {
    if (elapsedMs < initial) {
      genericAgitationWindow = true;
    } else if (interval > 0) {
      if (duration >= interval) {
        genericAgitationWindow = true;
      } else {
        unsigned long phase = elapsedMs % interval;
        genericAgitationWindow = (phase >= (interval - duration));
      }
    } else {
      genericAgitationWindow = false;
    }
  } else if (type == "zone_custom") {
    genericAgitationWindow = (elapsedMs < initial);
  } else {
    genericAgitationWindow = false;
  }

  if (wasWindow != genericAgitationWindow) {
    if (enabled) queueBeeps(1, frequency, beepDuration);
    filmPanelDirty = true;
    Serial.println(genericAgitationWindow ? "AGITATION PROMPT ON" : "AGITATION PROMPT OFF");
  }
  lastAgitationWindow = genericAgitationWindow;

  // Custom timed prompts are development-only and remain dismissible with RIGHT.
  if (isDeveloper) {
    for (int i = 0; i < r.agitationEventCount; i++) {
      if (!agitationEventsShown[i] && elapsedMs >= r.agitationEvents[i].atSeconds * 1000UL) {
        agitationEventsShown[i] = true;
        filmPromptActive = true;
        activeAgitationPrompt = r.agitationEvents[i].prompt;
        if (enabled) queueBeeps(1, frequency, beepDuration);
        filmPanelDirty = true;
        Serial.print("AGITATION: "); Serial.println(activeAgitationPrompt);
        break;
      }
    }
  }
}

// ---------- FILM TFT DISPLAY ----------

void formatTimeMMSS(unsigned long ms, char *buf, size_t len) {
  unsigned long sec = (ms + 999UL) / 1000UL;
  snprintf(buf, len, "%lu:%02lu", sec / 60UL, sec % 60UL);
}

bool isFilmTimerPaused() {
  return (filmStage == FILM_DEVELOP ||
          filmStage == FILM_STOP_RUNNING ||
          filmStage == FILM_FIX_RUNNING) &&
         !timerRunning && elapsedMs > 0 && remainingMs > 0;
}

void drawFilmTime(bool fullRedraw) {
  bool showPrompt = (filmStage == FILM_DEVELOP || filmStage == FILM_FIX_RUNNING) &&
                    (genericAgitationWindow || filmPromptActive);

  char timeBuf[12];
  char padded[12];
  formatTimeMMSS(remainingMs, timeBuf, sizeof(timeBuf));
  snprintf(padded, sizeof(padded), "%-6s", timeBuf);

  const char *promptText = filmPromptActive ? activeAgitationPrompt.c_str() : "AGITATE NOW";
  bool layoutChanged = fullRedraw || !filmTimeDrawnOnce || (showPrompt != lastFilmPromptShown) ||
                       (showPrompt && lastFilmPromptRendered != promptText);

  if (layoutChanged && !fullRedraw) {
    tft.fillRect(10, 68, 300, 78, ILI9341_BLACK);
  }

  if (showPrompt) {
    // Keep remaining time visible above the agitation prompt (flicker-free in-place update).
    tft.setTextColor(uiColor(ILI9341_WHITE), ILI9341_BLACK);
    tft.setTextSize(2);
    tft.setCursor(24, 70);
    tft.print("REM: ");
    tft.print(padded);

    if (layoutChanged) {
      setDisplayTextColor(ILI9341_YELLOW);
      tft.setTextSize(3);
      int16_t x1, y1;
      uint16_t w, h;
      tft.getTextBounds(promptText, 0, 0, &x1, &y1, &w, &h);
      int x = (320 - (int)w) / 2;
      if (x < 4) x = 4;
      tft.setCursor(x, 100);
      tft.print(promptText);
      lastFilmPromptRendered = promptText;
    }
  } else {
    tft.setTextColor(uiColor(ILI9341_WHITE), ILI9341_BLACK);
    tft.setTextSize(5);
    tft.setCursor(24, 82);
    tft.print(padded);
    lastFilmPromptRendered = "";
  }

  filmTimeDrawnOnce = true;
  lastFilmPromptShown = showPrompt;
}

void drawFilmStatusLine() {
  if (selectedRecipeIndex < 0 || selectedRecipeIndex >= filmRecipeCount) return;
  FilmRecipe &r = filmRecipes[selectedRecipeIndex];
  tft.fillRect(0, 170, 320, 30, ILI9341_BLACK);
  tft.setTextSize(1);
  setDisplayTextColor(ILI9341_YELLOW);
  tft.setCursor(8, 172);

  if (isFilmTimerPaused()) {
    tft.print("PAUSED - START: resume");
    return;
  }

  if (filmStage == FILM_DEVELOP) {
    if (filmPromptActive) tft.print("RIGHT: confirm timed instruction");
    else if (genericAgitationWindow) tft.print("Agitation window active");
    else tft.print("START: pause / resume");
  } else if (filmStage == FILM_AGITATION_CONFIRM) {
    tft.print("RIGHT encoder or START: confirm");
  } else if (filmStage == FILM_STOP_WAIT) {
    tft.print("CHANGE "); tft.print(stopChangesCompleted + 1);
    tft.print(" / "); tft.print(r.stopChanges); tft.print("  START: begin");
  } else if (filmStage == FILM_FIX_WAIT) {
    tft.print("START: begin fixer timer");
  } else if (filmStage == FILM_FIX_RUNNING) {
    if (genericAgitationWindow) tft.print("Agitation window active");
    else tft.print("START: pause / resume");
  } else if (filmStage == FILM_WASH_STEP) {
    tft.print(r.washSteps[washStepIndex].instruction); tft.print("  START: confirm");
  } else if (filmStage == FILM_FINISHED) {
    tft.print("START: new film");
  } else {
    tft.print("START: pause / resume");
  }
}

void updateFilmDisplay() {
  tft.fillScreen(ILI9341_BLACK);
  filmTimeDrawnOnce = false;
  lastFilmPromptRendered = "";

  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(8, 5);
  tft.print("FILM WORKFLOW");

  if (filmStage == FILM_SETUP) {
    if (filmRecipeCount == 0) {
      setDisplayTextColor(ILI9341_RED);
      tft.setTextSize(2);
      tft.setCursor(12, 70);
      tft.print("NO RECIPE DATABASE");
      setDisplayTextColor(ILI9341_WHITE);
      tft.setTextSize(1);
      tft.setCursor(12, 105);
      tft.print("Insert microSD containing /recipes.json.");
      return;
    }

    const char *labels[7] = {"Film", "Format", "EI", "Developer", "Stop bath", "Fixer", "Temp"};
    char valBuf[24];
    tft.setTextSize(2);
    for (int i = 0; i < 7; i++) {
      int y = 36 + i * 25;
      if (i == filmSetupField) {
        tft.fillRect(4, y - 2, 312, 23, ILI9341_DARKCYAN);
        setDisplayTextColor(ILI9341_YELLOW);
      } else {
        setDisplayTextColor(ILI9341_WHITE);
      }
      tft.setCursor(10, y);
      tft.print(labels[i]);
      tft.setCursor(132, y);

      switch (i) {
        case 0: snprintf(valBuf, sizeof(valBuf), "%.15s", selectedFilm.c_str()); break;
        case 1: snprintf(valBuf, sizeof(valBuf), "%.15s", selectedFormat.c_str()); break;
        case 2: snprintf(valBuf, sizeof(valBuf), "%d", selectedEI); break;
        case 3:
          if (selectedRecipeIndex >= 0 && selectedRecipeIndex < filmRecipeCount) {
            snprintf(valBuf, sizeof(valBuf), "%.10s %.4s",
                     selectedDeveloper.c_str(), filmRecipes[selectedRecipeIndex].dilution.c_str());
          } else {
            snprintf(valBuf, sizeof(valBuf), "%.15s", selectedDeveloper.c_str());
          }
          break;
        case 4: snprintf(valBuf, sizeof(valBuf), "%.15s", selectedStop.c_str()); break;
        case 5: snprintf(valBuf, sizeof(valBuf), "%.15s", selectedFixer.c_str()); break;
        case 6: snprintf(valBuf, sizeof(valBuf), "%d C", selectedTemperatureC); break;
      }
      tft.print(valBuf);
    }

    tft.setTextSize(1);
    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(8, 211);
    if (selectedRecipeIndex >= 0 && selectedRecipeIndex < filmRecipeCount) {
      FilmRecipe &r = filmRecipes[selectedRecipeIndex];
      unsigned long compensated = 0;
      char baseBuf[12], compBuf[12], fixBuf[12];
      formatTimeMMSS(r.baseSeconds * 1000UL, baseBuf, sizeof(baseBuf));
      formatTimeMMSS(r.fixSeconds * 1000UL, fixBuf, sizeof(fixBuf));
      tft.print("DEV "); tft.print(baseBuf); tft.print(" -> ");
      if (getIlfordCompensatedSeconds(r.baseSeconds, selectedTemperatureC, compensated)) {
        formatTimeMMSS(compensated * 1000UL, compBuf, sizeof(compBuf));
        tft.print(compBuf); tft.print(" @"); tft.print(selectedTemperatureC); tft.print("C");
        if (compensated < 300) { setDisplayTextColor(ILI9341_RED); tft.print(" !<5m"); }
      } else {
        setDisplayTextColor(ILI9341_RED);
        tft.print("UNAVAILABLE");
      }
      setDisplayTextColor(ILI9341_CYAN);
      tft.setCursor(8, 221);
      tft.print("FIX "); tft.print(fixBuf); tft.print(" (unchanged)  STOP/WASH unchanged");
    } else {
      tft.print("NO MATCHING RECIPE");
    }
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 232);
    tft.print("LEFT: select  RIGHT: change  START: go");
    return;
  }

  if (selectedRecipeIndex < 0 || selectedRecipeIndex >= filmRecipeCount) return;
  FilmRecipe &r = filmRecipes[selectedRecipeIndex];
  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(8, 28);
  tft.print(r.film); tft.print(" / "); tft.print(r.developer);

  tft.setTextSize(2);
  setDisplayTextColor(ILI9341_WHITE);
  tft.setCursor(8, 48);
  if (filmStage == FILM_DEVELOP) tft.print("DEVELOPING");
  else if (filmStage == FILM_AGITATION_CONFIRM) { tft.print(r.agitationPrompt.length() ? r.agitationPrompt : "AGITATION COMPLETE?"); }
  else if (filmStage == FILM_STOP_WAIT || filmStage == FILM_STOP_RUNNING) tft.print(r.stopName);
  else if (filmStage == FILM_FIX_WAIT || filmStage == FILM_FIX_RUNNING) tft.print(r.fixerName);
  else if (filmStage == FILM_WASH_STEP) tft.print("WASH");
  else tft.print("PROCESS COMPLETE");

  if (isFilmTimerPaused()) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(236, 48);
    tft.print("PAUSED");
  }

  if (filmStage == FILM_DEVELOP || filmStage == FILM_STOP_RUNNING || filmStage == FILM_FIX_RUNNING) {
    drawFilmTime(true);
  }
  drawFilmStatusLine();
}

// ---------- ENLARGER / PAPER CONFIGURATION MANAGER ----------

const char *configArrayName(ConfigCategory c) {
  if (c == CONFIG_ENLARGERS) return "enlargers";
  if (c == CONFIG_PAPERS) return "papers";
  if (c == CONFIG_FILTRATION) return "filtration_profiles";
  return "calibration_overrides";
}

bool configValidate(DynamicJsonDocument &doc) {
  if ((int)(doc["schema_version"] | 0) != 1) return false;
  JsonObject active = doc["active_setup"].as<JsonObject>();
  if (active.isNull()) return false;

  const char *keys[3] = {"enlargers", "papers", "filtration_profiles"};
  const char *activeKeys[3] = {"enlarger_id", "paper_id", "filtration_id"};

  for (int c = 0; c < 3; c++) {
    JsonArray a = doc[keys[c]].as<JsonArray>();
    if (a.isNull() || a.size() == 0) return false;
    const char *activeId = active[activeKeys[c]] | "";
    bool activeFound = false;

    for (size_t i = 0; i < a.size(); i++) {
      JsonObject p = a[i];
      const char *id = p["id"] | "";
      const char *name = p["name"] | "";
      if (!id[0] || !name[0]) return false;
      if (strcmp(id, activeId) == 0) activeFound = true;

      for (size_t j = i + 1; j < a.size(); j++) {
        const char *otherId = a[j]["id"] | "";
        if (strcmp(id, otherId) == 0) return false;
      }

      if (p.containsKey("grade_factors")) {
        JsonObject gf = p["grade_factors"].as<JsonObject>();
        if (gf.isNull()) return false;
        for (int g = 0; g < 12; g++) {
          JsonVariant v = gf[CALCULATOR_GRADES[g]];
          if (!v.isNull() && !v.is<float>() && !v.is<double>() && !v.is<int>()) return false;
          if (!v.isNull()) {
            double fv = v.as<double>();
            if (!isfinite(fv) || fv <= 0.0 || fv > 100.0) return false;
          }
        }
      }
    }
    if (!activeFound) return false;
  }

  if (!doc["calibration_overrides"].isNull() &&
      !doc["calibration_overrides"].is<JsonArray>()) return false;

  JsonArray overrides = doc["calibration_overrides"].as<JsonArray>();
  JsonArray enlargers = doc["enlargers"].as<JsonArray>();
  JsonArray papers = doc["papers"].as<JsonArray>();
  JsonArray filtrations = doc["filtration_profiles"].as<JsonArray>();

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
      const char *gKey = kv.key().c_str();
      bool gradeOK = false;
      for (int g = 0; g < 12; g++) {
        if (strcmp(gKey, CALCULATOR_GRADES[g]) == 0) {
          gradeOK = true;
          break;
        }
      }
      if (!gradeOK) return false;

      JsonVariant value = kv.value();
      // Null means no adjustment (1.0).
      if (!value.isNull()) {
        if (!value.is<double>() && !value.is<float>() && !value.is<int>()) return false;
        double factor = value.as<double>();
        if (!isfinite(factor) || factor <= 0.0 || factor > 100.0) return false;
      }
    }

    // Confirm that all referenced profiles exist.
    bool eOK = false, pOK = false, fOK = false;
    for (JsonObject x : enlargers) {
      if (strcmp(x["id"] | "", eid) == 0) { eOK = true; break; }
    }
    for (JsonObject x : papers) {
      if (strcmp(x["id"] | "", pid) == 0) { pOK = true; break; }
    }
    for (JsonObject x : filtrations) {
      if (strcmp(x["id"] | "", fid) == 0) { fOK = true; break; }
    }
    if (!eOK || !pOK || !fOK) return false;

    // Only one override record is permitted per combination.
    int j = 0;
    for (JsonObject prior : overrides) {
      if (j++ >= overrideIndex) break;
      if (strcmp(prior["enlarger_id"] | "", eid) == 0 &&
          strcmp(prior["paper_id"] | "", pid) == 0 &&
          strcmp(prior["filtration_id"] | "", fid) == 0) {
        return false;
      }
    }

    overrideIndex++;
  }
  return true;
}

void configRefreshSelectionFromDoc(DynamicJsonDocument &doc) {
  JsonObject a = doc["active_setup"].as<JsonObject>();
  if (a.isNull()) return;
  activeEnlargerId = a["enlarger_id"] | "";
  activePaperId = a["paper_id"] | "";
  activeFiltrationId = a["filtration_id"] | "";

  const char *arr[3] = {"enlargers", "papers", "filtration_profiles"};
  String *names[3] = {&activeEnlargerName, &activePaperName, &activeFiltrationName};
  const char *ids[3] = {activeEnlargerId.c_str(), activePaperId.c_str(), activeFiltrationId.c_str()};

  for (int c = 0; c < 3; c++) {
    *names[c] = "";
    for (JsonObject o : doc[arr[c]].as<JsonArray>()) {
      if (strcmp(o["id"] | "", ids[c]) == 0) {
        *names[c] = o["name"] | "";
        break;
      }
    }
  }
}

// Pre-compute all 12 effective grade factors once from the saved, validated doc.
// Unsaved edits in cfgDoc never affect live exposures until saved & reloaded.
void cacheActiveCalibrationFactors(DynamicJsonDocument &doc) {
  auto factorOrOne = [](JsonVariant v, bool &usedNull) -> double {
    if (v.isNull()) { usedNull = true; return 1.0; }
    double x = v.as<double>();
    return (isfinite(x) && x > 0.0 && x <= 100.0) ? x : 1.0;
  };

  JsonObject activePaper;
  for (JsonObject p : doc["papers"].as<JsonArray>()) {
    if (strcmp(p["id"] | "", activePaperId.c_str()) == 0) { activePaper = p; break; }
  }

  JsonObject activeFiltration;
  for (JsonObject f : doc["filtration_profiles"].as<JsonArray>()) {
    if (strcmp(f["id"] | "", activeFiltrationId.c_str()) == 0) { activeFiltration = f; break; }
  }

  JsonObject activeOverrideFactors;
  for (JsonObject o : doc["calibration_overrides"].as<JsonArray>()) {
    if (strcmp(o["enlarger_id"] | "", activeEnlargerId.c_str()) == 0 &&
        strcmp(o["paper_id"] | "", activePaperId.c_str()) == 0 &&
        strcmp(o["filtration_id"] | "", activeFiltrationId.c_str()) == 0) {
      JsonVariant ef = o["effective_grade_factors"];
      if (!ef.isNull() && ef.is<JsonObject>()) {
        activeOverrideFactors = ef.as<JsonObject>();
      }
      break;
    }
  }

  for (int g = 0; g < 12; g++) {
    const char *grade = CALCULATOR_GRADES[g];
    if (!activeOverrideFactors.isNull() && activeOverrideFactors.containsKey(grade)) {
      bool usedNull = false;
      cachedGradeFactors[g] = factorOrOne(activeOverrideFactors[grade], usedNull);
      cachedGradeUncal[g] = usedNull;
    } else {
      bool usedNull = false;
      double pFactor = activePaper.isNull() ? 1.0 : factorOrOne(activePaper["grade_factors"][grade], usedNull);
      double fFactor = activeFiltration.isNull() ? 1.0 : factorOrOne(activeFiltration["grade_factors"][grade], usedNull);
      cachedGradeFactors[g] = pFactor * fFactor;
      cachedGradeUncal[g] = usedNull;
    }
  }

  cachedFactorUncalibrated = cachedGradeUncal[calculatorGradeIndex];
}

bool saveDarkroomSetup() {
  if (!cfgDocLoaded || !configValidate(cfgDoc)) {
    configStatus = "CONFIG INVALID - NOT SAVED";
    return false;
  }

  SD.remove("/darkroom_setup.tmp");
  File out = SD.open("/darkroom_setup.tmp", FILE_WRITE);
  if (!out) { configStatus = "CANNOT WRITE TEMP FILE"; return false; }
  size_t written = serializeJsonPretty(cfgDoc, out);
  out.flush();
  out.close();
  if (!written || !SD.exists("/darkroom_setup.tmp")) {
    SD.remove("/darkroom_setup.tmp");
    configStatus = "WRITE FAILED - ORIGINAL KEPT";
    return false;
  }

  bool verified = false;
  {
    DynamicJsonDocument verify(24576);
    File check = SD.open("/darkroom_setup.tmp", FILE_READ);
    verified = check && !deserializeJson(verify, check) && configValidate(verify);
    if (check) check.close();
  }
  if (!verified) {
    SD.remove("/darkroom_setup.tmp");
    configStatus = "VERIFY FAILED - ORIGINAL KEPT";
    return false;
  }

  SD.remove("/darkroom_setup.bak");
  if (!SD.rename("/darkroom_setup.json", "/darkroom_setup.bak")) {
    SD.remove("/darkroom_setup.tmp");
    configStatus = "BACKUP STEP FAILED";
    return false;
  }
  if (!SD.rename("/darkroom_setup.tmp", "/darkroom_setup.json")) {
    SD.rename("/darkroom_setup.bak", "/darkroom_setup.json");
    configStatus = "REPLACE FAILED - RESTORED BACKUP";
    return false;
  }

  configDirty = false;
  configStatus = "SAVED - RELOAD VERIFIED";
  loadDarkroomSetup();
  return darkroomSetupLoaded;
}

const char *getCalculatorGrade() {
  return CALCULATOR_GRADES[calculatorGradeIndex];
}

double getCalculatorEffectiveBaseline() {
  int idx = calculatorGradeIndex;
  if (idx < 0 || idx >= 12) idx = 5;
  cachedFactorUncalibrated = cachedGradeUncal[idx];
  // Retain full double precision internally; display rounds to 0.1s.
  return (double)baselineSeconds * cachedGradeFactors[idx];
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

  if (cachedGradeUncal[calculatorGradeIndex]) {
    Serial.print("WARNING: Grade ");
    Serial.print(getCalculatorGrade());
    Serial.println(" has a NULL factor; using 1.0x until calibrated.");
  }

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
  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(8, 6);
  tft.print("ENLARGER & PAPER");
  tft.drawFastHLine(6, 26, 308, uiColor(ILI9341_CYAN));

  setDisplayTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(8, 32);
  tft.print("ACTIVE DARKROOM SETUP");

  const char *labels[3] = {"ENLARGER", "PAPER", "FILTRATION"};
  const String *vals[3] = {&activeEnlargerName, &activePaperName, &activeFiltrationName};
  for (int i = 0; i < 3; i++) {
    int y = 48 + i * 38;
    bool sel = (configActiveField == i);
    if (sel) tft.drawRoundRect(6, y - 4, 308, 32, 4, uiColor(ILI9341_YELLOW));
    setDisplayTextColor(sel ? ILI9341_YELLOW : ILI9341_WHITE);
    tft.setCursor(12, y);
    tft.print(sel ? "> " : "  ");
    tft.print(labels[i]);
    tft.setCursor(24, y + 12);
    tft.print(vals[i]->substring(0, 46));
  }

  tft.drawFastHLine(6, 174, 308, uiColor(ILI9341_CYAN));
  setDisplayTextColor(ILI9341_CYAN);
  tft.setCursor(8, 182);
  tft.print("LEFT: SELECT FIELD   RIGHT: CHANGE PROFILE");
  tft.setCursor(8, 196);
  tft.print("PUSH LEFT: CONFIG MANAGER   MODE: BACK");
  if (configDirty) {
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setCursor(8, 210);
    tft.print("* UNSAVED CHANGES - OPEN MANAGER TO SAVE *");
  }
  if (configStatus.length()) {
    setDisplayTextColor(ILI9341_ORANGE);
    tft.setCursor(8, 224);
    tft.print(configStatus.substring(0, 50));
  }
}

void updateConfigManagerDisplay() {
  setDisplayTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(8, 6);
  tft.print("CONFIGURATION MANAGER");
  tft.drawFastHLine(6, 26, 308, uiColor(ILI9341_CYAN));
  tft.setTextSize(1);

  if (configScreen == CONFIG_SCREEN_MENU) {
    const char *items[6] = {
      "ENLARGER PROFILES",
      "PAPER PROFILES",
      "FILTRATION PROFILES",
      "CALIBRATION OVERRIDES",
      "SAVE CHANGES TO SD",
      "DISCARD UNSAVED CHANGES"
    };
    for (int i = 0; i < 6; i++) {
      int y = 36 + i * 23;
      bool sel = (i == configMenuSelection);
      if (sel) tft.drawRoundRect(6, y - 3, 308, 19, 3, uiColor(ILI9341_YELLOW));
      setDisplayTextColor(sel ? ILI9341_YELLOW : ILI9341_WHITE);
      tft.setCursor(12, y + 2);
      tft.print(sel ? "> " : "  ");
      tft.print(items[i]);
      if (i == 4 && configDirty) tft.print("  [UNSAVED]");
    }
    tft.drawFastHLine(6, 180, 308, uiColor(ILI9341_CYAN));
    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(8, 188);
    tft.print("LEFT: SELECT ITEM");
    tft.setCursor(8, 202);
    tft.print("PUSH LEFT: ENTER        MODE: BACK");
  } else if (configScreen == CONFIG_SCREEN_PROFILES) {
    const char *title = configArrayName(configCategory);
    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(8, 30);
    if (configCategory == CONFIG_ENLARGERS) tft.print("ENLARGER PROFILES");
    else if (configCategory == CONFIG_PAPERS) tft.print("PAPER PROFILES");
    else if (configCategory == CONFIG_FILTRATION) tft.print("FILTRATION PROFILES");
    else tft.print("CALIBRATION OVERRIDES");

    if (cfgDocLoaded) {
      JsonArray a = cfgDoc[title].as<JsonArray>();
      int count = a.isNull() ? 0 : (int)a.size();
      if (count == 0) {
        tft.drawRoundRect(6, 44, 308, 36, 3, uiColor(ILI9341_CYAN));
        setDisplayTextColor(ILI9341_WHITE);
        tft.setCursor(14, 52);
        tft.print("No combination overrides saved yet.");
        tft.setCursor(14, 65);
        tft.print("Select CREATE below and PUSH LEFT.");
      } else {
        int first = max(0, configProfileSelection - 3);
        for (int i = first; i < count && i < first + 4; i++) {
          JsonObject o = a[i];
          int y = 44 + (i - first) * 20;
          bool sel = (i == configProfileSelection);
          if (sel) tft.drawRoundRect(6, y - 2, 308, 17, 3, uiColor(ILI9341_YELLOW));
          setDisplayTextColor(sel ? ILI9341_YELLOW : ILI9341_WHITE);
          tft.setCursor(12, y + 2);
          tft.print(sel ? "> " : "  ");
          String nm = o["name"] | "(unnamed)";
          tft.print(nm.substring(0, 34));
          if (configCategory != CONFIG_OVERRIDES && !(o["user_defined"] | false)) {
            tft.print(" [BUILT-IN]");
          }
        }

        if (configProfileSelection < count) {
          JsonObject selObj = a[configProfileSelection];
          tft.drawRoundRect(6, 126, 308, 38, 3, uiColor(ILI9341_CYAN));
          setDisplayTextColor(ILI9341_WHITE);
          if (configCategory == CONFIG_OVERRIDES) {
            String combo = String(selObj["enlarger_id"] | "") + " / " + String(selObj["paper_id"] | "");
            tft.setCursor(12, 132);
            tft.print("COMBO: ");
            tft.print(combo.substring(0, 41));
            JsonObject egf = selObj["effective_grade_factors"].as<JsonObject>();
            String summary = "GRADES: ";
            if (!egf.isNull()) {
              for (JsonPair kv : egf) {
                summary += String(kv.key().c_str()) + ":";
                summary += kv.value().isNull() ? "1.0 " : String(kv.value().as<double>(), 2) + " ";
              }
            }
            tft.setCursor(12, 147);
            tft.print(summary.substring(0, 48));
          } else {
            tft.setCursor(12, 132);
            tft.print("ID: ");
            tft.print(String(selObj["id"] | "").substring(0, 44));
            tft.setCursor(12, 147);
            bool ud = selObj["user_defined"] | false;
            tft.print(ud ? "TYPE: Custom (editable & deletable)" : "TYPE: Built-in (DUPLICATE to edit)");
          }
        }
      }
    }

    const char *actionsNormal[4] = {"USE", "EDIT", "DUPLICATE", "DELETE"};
    const char *actionsOverride[3] = {"EDIT", "CREATE", "DELETE"};
    const char *act = (configCategory == CONFIG_OVERRIDES)
      ? actionsOverride[configActionSelection % 3]
      : actionsNormal[configActionSelection % 4];

    tft.drawRoundRect(6, 170, 308, 22, 3, uiColor(ILI9341_YELLOW));
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setCursor(12, 177);
    tft.print("ACTION: > ");
    tft.print(act);
    tft.print("   [PUSH LEFT TO ");
    tft.print(act);
    tft.print("]");

    setDisplayTextColor(ILI9341_CYAN);
    tft.setCursor(8, 198);
    tft.print("LEFT: SELECT PROFILE   RIGHT: SELECT ACTION");
    tft.setCursor(8, 210);
    tft.print("PUSH LEFT: RUN ACTION  MODE: BACK TO MENU");
  } else if (configScreen == CONFIG_SCREEN_EDIT) {
    if (cfgDocLoaded) {
      JsonArray a = cfgDoc[configArrayName(configCategory)].as<JsonArray>();
      if (!a.isNull() && configProfileSelection < (int)a.size()) {
        JsonObject o = a[configProfileSelection];
        setDisplayTextColor(ILI9341_CYAN);
        tft.setCursor(8, 30);
        tft.print("EDITING: ");
        tft.print(String(o["name"] | "PROFILE").substring(0, 40));

        if (configCategory == CONFIG_OVERRIDES) {
          const char *gKey = CALCULATOR_GRADES[configOverrideGradeIndex];
          JsonObject egf = o["effective_grade_factors"].as<JsonObject>();
          bool hasKey = (!egf.isNull() && egf.containsKey(gKey));

          if (configEditField == 0) tft.drawRoundRect(6, 46, 308, 26, 3, uiColor(ILI9341_YELLOW));
          setDisplayTextColor(configEditField == 0 ? ILI9341_YELLOW : ILI9341_WHITE);
          tft.setCursor(12, 55);
          tft.print(configEditField == 0 ? "> GRADE:  " : "  GRADE:  ");
          tft.print(gKey);
          tft.print(hasKey ? "  (OVERRIDDEN)" : "  (INHERITED / AUTO)");

          if (configEditField == 1) tft.drawRoundRect(6, 78, 308, 26, 3, uiColor(ILI9341_YELLOW));
          setDisplayTextColor(configEditField == 1 ? ILI9341_YELLOW : ILI9341_WHITE);
          tft.setCursor(12, 87);
          tft.print(configEditField == 1 ? "> FACTOR: " : "  FACTOR: ");
          if (!hasKey) tft.print("AUTO (TURN RIGHT TO SET)");
          else if (egf[gKey].isNull()) tft.print("NULL (1.000)");
          else tft.print(egf[gKey].as<double>(), 3);

          tft.drawRoundRect(6, 114, 308, 56, 3, uiColor(ILI9341_CYAN));
          setDisplayTextColor(ILI9341_WHITE);
          tft.setCursor(12, 121);
          tft.print("ACTIVE OVERRIDES IN THIS RECORD:");
          String line1 = "", line2 = "";
          if (!egf.isNull()) {
            int n = 0;
            for (JsonPair kv : egf) {
              String item = String(kv.key().c_str()) + ":" +
                (kv.value().isNull() ? "1.0" : String(kv.value().as<double>(), 2)) + " ";
              if (n < 5) line1 += item;
              else line2 += item;
              n++;
            }
          }
          tft.setCursor(12, 136);
          tft.print(line1.length() ? line1.substring(0, 48) : "(none)");
          if (line2.length()) {
            tft.setCursor(12, 150);
            tft.print(line2.substring(0, 48));
          }

          tft.drawFastHLine(6, 180, 308, uiColor(ILI9341_CYAN));
          setDisplayTextColor(ILI9341_CYAN);
          tft.setCursor(8, 188);
          tft.print("LEFT: SELECT FIELD   RIGHT: CHANGE VALUE");
          tft.setCursor(8, 202);
          tft.print("PUSH LEFT: NEXT FIELD   MODE: BACK TO SAVE");
        } else {
          int maxFields = (configCategory == CONFIG_ENLARGERS) ? 7 : 15;
          if (configEditField >= maxFields) configEditField = maxFields - 1;
          int first = max(0, configEditField - 3);
          for (int i = first; i < maxFields && i < first + 6; i++) {
            int y = 46 + (i - first) * 21;
            bool sel = (i == configEditField);
            if (sel) tft.drawRoundRect(6, y - 3, 308, 18, 3, uiColor(ILI9341_YELLOW));
            setDisplayTextColor(sel ? ILI9341_YELLOW : ILI9341_WHITE);
            tft.setCursor(12, y + 2);
            tft.print(sel ? "> " : "  ");
            if (i == 0) {
              tft.print("NAME: ");
              tft.print(String(o["name"] | "").substring(0, 32));
              if (sel) { tft.print(" ["); tft.print(configNameCharIndex + 1); tft.print("]"); }
            } else if (configCategory == CONFIG_ENLARGERS) {
              const char *keys[] = {"optical_system","head_type","light_source","filtration_system","filter_position","variable_contrast"};
              const char *labels[] = {"OPTICAL","HEAD","LIGHT","FILTRATION","POSITION","VAR CONTRAST"};
              int f = i - 1;
              tft.print(labels[f]); tft.print(": ");
              if (f == 5) tft.print((o[keys[f]] | false) ? "YES" : "NO");
              else tft.print(o[keys[f]] | "");
            } else if (i == 1) {
              tft.print(configCategory == CONFIG_PAPERS ? "BASE: " : "POSITION: ");
              tft.print(configCategory == CONFIG_PAPERS ? (o["base"] | "") : (o["position"] | ""));
            } else if (i == 2) {
              tft.print(configCategory == CONFIG_PAPERS ? "GENERATION: " : "MAKER: ");
              tft.print(configCategory == CONFIG_PAPERS ? (o["generation"] | "") : (o["manufacturer"] | ""));
            } else {
              int g = i - 3;
              tft.print("GRADE "); tft.print(CALCULATOR_GRADES[g]); tft.print(": ");
              JsonVariant v = o["grade_factors"][CALCULATOR_GRADES[g]];
              if (v.isNull()) tft.print("NULL (1.0)");
              else tft.print(v.as<double>(), 3);
            }
          }
          tft.drawFastHLine(6, 180, 308, uiColor(ILI9341_CYAN));
          setDisplayTextColor(ILI9341_CYAN);
          tft.setCursor(8, 188);
          tft.print(configEditField == 0
            ? "LEFT: CHAR POS       RIGHT: CHANGE LETTER"
            : "LEFT: SELECT FIELD   RIGHT: CHANGE VALUE");
          tft.setCursor(8, 202);
          tft.print("PUSH LEFT: NEXT FIELD   MODE: BACK TO SAVE");
        }
      }
    }
  } else if (configScreen == CONFIG_SCREEN_DELETE_CONFIRM) {
    tft.drawRoundRect(6, 56, 308, 86, 4, uiColor(ILI9341_YELLOW));
    setDisplayTextColor(ILI9341_YELLOW);
    tft.setTextSize(2);
    tft.setCursor(18, 68);
    tft.print("DELETE ENTRY?");
    tft.setTextSize(1);
    setDisplayTextColor(ILI9341_WHITE);
    tft.setCursor(18, 100);
    tft.print("PUSH LEFT:  CONFIRM DELETE");
    tft.setCursor(18, 118);
    tft.print("PUSH RIGHT or MODE: CANCEL");
  }

  // Always safely inside 240px height (y=224..232).
  if (configStatus.length()) {
    setDisplayTextColor(ILI9341_ORANGE);
    tft.setCursor(8, 224);
    tft.print(configStatus.substring(0, 50));
  }
}

void handleConfigEncoder(int direction, bool isLeft) {
  if (configScreen == CONFIG_SCREEN_ACTIVE) {
    if (isLeft) {
      configActiveField = (configActiveField + direction + 3) % 3;
    } else if (cfgDocLoaded) {
      const char *arr[3] = {"enlargers", "papers", "filtration_profiles"};
      const char *key[3] = {"enlarger_id", "paper_id", "filtration_id"};
      JsonArray a = cfgDoc[arr[configActiveField]].as<JsonArray>();
      if (!a.isNull() && a.size() > 0) {
        const char *curId = cfgDoc["active_setup"][key[configActiveField]] | "";
        int current = 0;
        for (size_t i = 0; i < a.size(); i++) {
          if (strcmp(a[i]["id"] | "", curId) == 0) { current = (int)i; break; }
        }
        current = (current + direction + (int)a.size()) % (int)a.size();
        cfgDoc["active_setup"][key[configActiveField]] = a[current]["id"].as<const char*>();
        configDirty = true;
        configRefreshSelectionFromDoc(cfgDoc);
      }
    }
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_MENU) {
    if (isLeft) configMenuSelection = (configMenuSelection + direction + 6) % 6;
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_PROFILES) {
    if (!cfgDocLoaded) return;
    JsonArray a = cfgDoc[configArrayName(configCategory)].as<JsonArray>();
    int actCount = (configCategory == CONFIG_OVERRIDES) ? 3 : 4;
    if (isLeft && !a.isNull() && a.size() > 0) {
      configProfileSelection = (configProfileSelection + direction + (int)a.size()) % (int)a.size();
    } else if (!isLeft) {
      configActionSelection = (configActionSelection + direction + actCount) % actCount;
    }
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_EDIT) {
    if (!cfgDocLoaded) return;
    JsonArray a = cfgDoc[configArrayName(configCategory)].as<JsonArray>();
    if (a.isNull() || configProfileSelection >= (int)a.size()) return;
    JsonObject o = a[configProfileSelection];

    if (isLeft) {
      if (configCategory == CONFIG_OVERRIDES) {
        configEditField = (configEditField + direction + 2) % 2;
      } else if (configEditField == 0) {
        const char *nm = o["name"] | "";
        int len = (int)strlen(nm);
        if (len < 1) len = 1;
        configNameCharIndex = (configNameCharIndex + direction + len) % len;
      } else {
        int limit = (configCategory == CONFIG_ENLARGERS) ? 7 : 15;
        configEditField = (configEditField + direction + limit) % limit;
      }
      updateDisplay();
      return;
    }

    // Right encoder: edit current field in RAM (no SD write until SAVE).
    if (configCategory == CONFIG_OVERRIDES) {
      if (configEditField == 0) {
        configOverrideGradeIndex = (configOverrideGradeIndex + direction + 12) % 12;
        updateDisplay();
        return;  // Browsing grades does not mark config dirty.
      } else {
        JsonObject egf = o["effective_grade_factors"].as<JsonObject>();
        if (egf.isNull()) egf = o.createNestedObject("effective_grade_factors");
        if (egf.isNull()) { configStatus = "CONFIG FULL"; updateDisplay(); return; }
        const char *gKey = CALCULATOR_GRADES[configOverrideGradeIndex];
        JsonVariant cur = egf[gKey];
        double v = cur.isNull() ? 1.0 : cur.as<double>();
        v *= (direction > 0) ? 1.1 : 0.909090909;
        if (v < 0.01) v = 0.01;
        if (v > 100.0) v = 100.0;
        egf[gKey] = round(v * 1000.0) / 1000.0;
      }
    } else if (configEditField == 0) {
      String name = o["name"] | "";
      if (name.length() < 1) name = "Custom";
      if (configNameCharIndex >= (int)name.length()) configNameCharIndex = (int)name.length() - 1;
      const char *alphabet = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
      int n = (int)strlen(alphabet), ix = 0;
      for (int k = 0; k < n; k++) if (name[configNameCharIndex] == alphabet[k]) { ix = k; break; }
      ix = (ix + direction + n) % n;
      name.setCharAt(configNameCharIndex, alphabet[ix]);
      String trimmed = name;
      trimmed.trim();
      if (!trimmed.length()) name = "Custom";
      o["name"] = name;
    } else if (configCategory == CONFIG_ENLARGERS) {
      const char *keys[] = {"optical_system","head_type","light_source","filtration_system","filter_position","variable_contrast"};
      int f = (configEditField - 1) % 6;
      if (f == 5) {
        o[keys[f]] = !(o[keys[f]] | false);
      } else {
        const char *vals0[] = {"unknown","condenser","diffuser"};
        const char *vals1[] = {"white_led","colour_led","other"};
        const char *vals2[] = {"white_led","colour_led","other"};
        const char *vals3[] = {"multigrade_filters","led_channel_mixing","fixed_filters","other"};
        const char *vals4[] = {"head","below_lens","configured"};
        const char **vals = (f == 0) ? vals0 : (f == 1) ? vals1 : (f == 2) ? vals2 : (f == 3) ? vals3 : vals4;
        int count = (f == 3) ? 4 : 3;
        const char *curVal = o[keys[f]] | "";
        int ix = 0;
        for (int j = 0; j < count; j++) if (strcmp(curVal, vals[j]) == 0) { ix = j; break; }
        ix = (ix + direction + count) % count;
        o[keys[f]] = vals[ix];
      }
    } else {
      JsonObject gf = o["grade_factors"].as<JsonObject>();
      int factorStart = 3;
      int factorEnd = factorStart + 12;
      if (configEditField >= factorStart && configEditField < factorEnd) {
        if (gf.isNull()) gf = o.createNestedObject("grade_factors");
        if (gf.isNull()) { configStatus = "CONFIG FULL"; updateDisplay(); return; }
        int g = configEditField - factorStart;
        JsonVariant v = gf[CALCULATOR_GRADES[g]];
        double value = v.isNull() ? 1.0 : v.as<double>();
        value *= (direction > 0) ? 1.1 : 0.909090909;
        if (value < 0.01) value = 0.01;
        if (value > 100.0) value = 100.0;
        gf[CALCULATOR_GRADES[g]] = round(value * 1000.0) / 1000.0;
      } else if (configEditField == 1) {
        o[configCategory == CONFIG_PAPERS ? "base" : "position"] =
          (configCategory == CONFIG_PAPERS)
            ? ((strcmp(o["base"] | "rc", "rc") == 0) ? "fb" : "rc")
            : ((strcmp(o["position"] | "configured", "below_lens") == 0) ? "configured" : "below_lens");
      } else if (configEditField == 2) {
        o[configCategory == CONFIG_PAPERS ? "generation" : "manufacturer"] =
          (configCategory == CONFIG_PAPERS)
            ? ((strcmp(o["generation"] | "current", "current") == 0) ? "iv" : "current")
            : ((strcmp(o["manufacturer"] | "user_configured", "user_configured") == 0) ? "custom" : "user_configured");
      }
    }

    configDirty = true;
    configStatus = "EDITED - SAVE FROM MANAGER MENU";
    updateDisplay();
    return;
  }
}

void handleConfigButton(bool isLeft) {
  if (configScreen == CONFIG_SCREEN_ACTIVE) {
    if (isLeft) {
      configScreen = CONFIG_SCREEN_MENU;
      configMenuSelection = 0;
    } else {
      handleCalculatorMode(false);  // Consistent back behaviour
      return;
    }
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_MENU) {
    if (!isLeft) {
      handleCalculatorMode(false);
      return;
    }
    if (configMenuSelection < 4) {
      configCategory = (ConfigCategory)configMenuSelection;
      configProfileSelection = 0;
      configActionSelection = 0;
      // Default to CREATE if entering Calibration Overrides when none exist yet.
      if (configCategory == CONFIG_OVERRIDES && cfgDocLoaded) {
        JsonArray ov = cfgDoc["calibration_overrides"].as<JsonArray>();
        if (ov.isNull() || ov.size() == 0) {
          configActionSelection = 1;  // CREATE
        }
      }
      configScreen = CONFIG_SCREEN_PROFILES;
    } else if (configMenuSelection == 4) {
      saveDarkroomSetup();
    } else {
      configDirty = false;
      loadDarkroomSetup();
      configStatus = "UNSAVED CHANGES DISCARDED";
      configScreen = CONFIG_SCREEN_ACTIVE;
    }
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_PROFILES) {
    if (!isLeft) {
      int n = (configCategory == CONFIG_OVERRIDES) ? 3 : 4;
      configActionSelection = (configActionSelection + 1) % n;
      updateDisplay();
      return;
    }
    if (!cfgDocLoaded) return;
    JsonArray a = cfgDoc[configArrayName(configCategory)].as<JsonArray>();

    if (configCategory == CONFIG_OVERRIDES) {
      int act = configActionSelection % 3;
      if (act == 0) {  // EDIT
        if (!a.isNull() && a.size() > 0) {
          configScreen = CONFIG_SCREEN_EDIT;
          configEditField = 0;
        } else {
          configStatus = "NO OVERRIDE YET - SELECT CREATE";
        }
      } else if (act == 1) {  // CREATE
        if (a.isNull()) a = cfgDoc.createNestedArray("calibration_overrides");
        if (a.isNull()) {
          configStatus = "CONFIG FULL - CANNOT CREATE";
          updateDisplay();
          return;
        }
        int existing = -1;
        for (int i = 0; i < (int)a.size(); i++) {
          JsonObject prior = a[i];
          if (strcmp(prior["enlarger_id"] | "", activeEnlargerId.c_str()) == 0 &&
              strcmp(prior["paper_id"] | "", activePaperId.c_str()) == 0 &&
              strcmp(prior["filtration_id"] | "", activeFiltrationId.c_str()) == 0) {
            existing = i;
            break;
          }
        }
        if (existing >= 0) {
          configProfileSelection = existing;
          configActionSelection = 0;  // Switch to EDIT for convenience
          configStatus = "EXISTS ALREADY - PUSH LEFT TO EDIT";
        } else {
          JsonObject nw = a.createNestedObject();
          JsonObject egf = nw.createNestedObject("effective_grade_factors");
          if (nw.isNull() || egf.isNull()) {
            configStatus = "CONFIG FULL - CANNOT CREATE";
          } else {
            nw["name"] = "Combination override";
            nw["enlarger_id"] = activeEnlargerId;
            nw["paper_id"] = activePaperId;
            nw["filtration_id"] = activeFiltrationId;
            egf["2"] = 1.0;
            nw["user_defined"] = true;
            configDirty = true;
            configProfileSelection = (int)a.size() - 1;
            configOverrideGradeIndex = 5;
            configActionSelection = 0;  // Ready to EDIT immediately
            configStatus = "CREATED - PUSH LEFT TO EDIT";
          }
        }
      } else {  // DELETE
        if (!a.isNull() && a.size() > 0) configScreen = CONFIG_SCREEN_DELETE_CONFIRM;
        else configStatus = "NOTHING TO DELETE";
      }
      updateDisplay();
      return;
    }

    if (a.isNull() || configProfileSelection >= (int)a.size()) return;
    JsonObject o = a[configProfileSelection];
    int act = configActionSelection % 4;
    if (act == 0) {  // USE
      const char *key = (configCategory == CONFIG_ENLARGERS) ? "enlarger_id"
                      : (configCategory == CONFIG_PAPERS) ? "paper_id"
                      : "filtration_id";
      cfgDoc["active_setup"][key] = o["id"].as<const char*>();
      configDirty = true;
      configRefreshSelectionFromDoc(cfgDoc);
      configStatus = "SELECTED - PRESS MODE TO SAVE";
    } else if (act == 1) {  // EDIT
      if (!(o["user_defined"] | false)) configStatus = "BUILT-IN - DUPLICATE TO EDIT";
      else { configScreen = CONFIG_SCREEN_EDIT; configEditField = 0; configNameCharIndex = 0; }
    } else if (act == 2) {  // DUPLICATE
      JsonObject copy = a.createNestedObject();
      if (copy.isNull() || !copy.set(o)) {
        configStatus = "CONFIG FULL - COPY FAILED";
        updateDisplay();
        return;
      }
      String base = String(o["id"] | "custom") + "_copy";
      String id = base;
      int n = 2;
      bool exists = true;
      while (exists) {
        exists = false;
        for (JsonObject q : a) if (strcmp(q["id"] | "", id.c_str()) == 0) { exists = true; break; }
        if (exists) id = base + String(n++);
      }
      copy["id"] = id;
      copy["name"] = String(o["name"] | "Profile") + " Copy";
      copy["user_defined"] = true;
      configDirty = true;
      configProfileSelection = (int)a.size() - 1;
      configActionSelection = 1;  // Ready to EDIT copy
      configStatus = "COPY CREATED - PUSH LEFT TO EDIT";
    } else {  // DELETE
      if (!(o["user_defined"] | false)) configStatus = "BUILT-IN PROFILES PROTECTED";
      else configScreen = CONFIG_SCREEN_DELETE_CONFIRM;
    }
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_EDIT) {
    if (isLeft) {
      int limit = (configCategory == CONFIG_OVERRIDES) ? 2 : (configCategory == CONFIG_ENLARGERS ? 7 : 15);
      configEditField = (configEditField + 1) % limit;
    } else {
      handleCalculatorMode(false);  // Step back to Profiles
      return;
    }
    updateDisplay();
    return;
  }

  if (configScreen == CONFIG_SCREEN_DELETE_CONFIRM) {
    if (isLeft && cfgDocLoaded) {
      JsonArray a = cfgDoc[configArrayName(configCategory)].as<JsonArray>();
      if (!a.isNull() && configProfileSelection < (int)a.size()) {
        const char *id = a[configProfileSelection]["id"] | "";
        const char *active = (configCategory == CONFIG_ENLARGERS) ? activeEnlargerId.c_str()
                           : (configCategory == CONFIG_PAPERS) ? activePaperId.c_str()
                           : activeFiltrationId.c_str();
        if (configCategory != CONFIG_OVERRIDES && strcmp(id, active) == 0) {
          configStatus = "SELECT ANOTHER ACTIVE PROFILE FIRST";
        } else {
          a.remove(configProfileSelection);
          configDirty = true;
          configStatus = "DELETED - PRESS MODE TO SAVE";
          if (configProfileSelection >= (int)a.size()) {
            configProfileSelection = max(0, (int)a.size() - 1);
          }
        }
      }
    }
    configScreen = CONFIG_SCREEN_PROFILES;
    updateDisplay();
    return;
  }
}

// ---------- SETUP ----------

void setup() {
  Serial.begin(115200);

  // LEDs, backlight, and buzzer — start dark to prevent power-on light leaks.
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);
  pinMode(RUN_LED, OUTPUT);
  pinMode(LED_3, OUTPUT);
  pinMode(LED_2, OUTPUT);
  pinMode(LED_1, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  setRunLedOutput(false);
  setCountdownLedMask(0);

  // Physical mode selector (passive DPDT to GND; HIGH/HIGH = Colour/safe dark).
  pinMode(MODE_SWITCH_1, INPUT_PULLUP);
  pinMode(MODE_SWITCH_2, INPUT_PULLUP);

  // Read initial physical selector position before lighting TFT or LEDs.
  stableSwitch1 = digitalRead(MODE_SWITCH_1);
  stableSwitch2 = digitalRead(MODE_SWITCH_2);
  candidateSwitch1 = stableSwitch1;
  candidateSwitch2 = stableSwitch2;
  currentMode = determineMode(stableSwitch1, stableSwitch2);
  lastModeChange = millis();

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

  // Initialise encoder positions
  leftEncoder.lastAB = (digitalRead(LEFT_CLK) << 1) | digitalRead(LEFT_DT);
  rightEncoder.lastAB = (digitalRead(RIGHT_CLK) << 1) | digitalRead(RIGHT_DT);

  // Initialise buttons
  initialiseButton(startButton, START_BUTTON);
  initialiseButton(modeButton, MODE_BUTTON);
  initialiseButton(leftEncoderButton, LEFT_SW);
  initialiseButton(rightEncoderButton, RIGHT_SW);

  // Initialise the shared TFT / microSD SPI bus using the S3 N16R8 pin map.
  pinMode(TFT_CS, OUTPUT);
  pinMode(SD_CS, OUTPUT);
  digitalWrite(TFT_CS, HIGH);
  digitalWrite(SD_CS, HIGH);
  SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI, TFT_CS);

  tft.begin();
  tft.setRotation(1);

  // Mount microSD and load the external editable film recipe database.
  loadFilmRecipes();
  // Clean up any legacy draft files left on SD from earlier versions.
  SD.remove("/darkroom_setup.work");
  SD.remove("/darkroom_setup.work.tmp");
  loadDarkroomSetup();
  if (currentMode == MODE_FILM) buildFilmOptions();

  // Initialise exposure.
  refreshExposure();

  // Render first frame before enabling backlight or status LED (no white flash).
  updateDisplay();
  renderScreen();
  updateBacklight();
  updateRunLed();
  updateCountdownLeds();

  Serial.println();
  Serial.println("DARKROOM COMPANION");
  Serial.println("SOFTWARE VERSION 0.1.12.3");
  Serial.println("--------------------");
  Serial.println(darkroomSetupLoaded ? "DARKROOM SETUP: READY" : "DARKROOM SETUP: UNAVAILABLE");

  printModeStatus();
  printSoftwareMode();
  printTime();
}

// ---------- MAIN LOOP ----------

void readInputs() {
  updateModeSelector();

  // Ignore all user controls while the selector is in an invalid fault state.
  if (currentMode == MODE_INVALID) {
    leftPressActive = false;
    rightPressActive = false;
    chordActive = false;
    return;
  }

  // Wokwi dedicated MODE button (physical panel uses dual-encoder press below).
  updateModeButton();

  // Encoders.
  readEncoder(LEFT_CLK, LEFT_DT, leftEncoder, true);
  readEncoder(RIGHT_CLK, RIGHT_DT, rightEncoder, false);

  // Unified encoder push buttons (single clicks, grade long-press, and dual-press MODE).
  updateEncoderButtons();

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
