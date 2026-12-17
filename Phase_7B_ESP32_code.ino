
/*
  DARKROOM COMPANION
  Milestone 7B: Timer + TFT display integration

  TFT: ILI9341 Wokwi simulation
  Physical display will use ST7796U.

  LEFT encoder:  +/- 10 seconds
  RIGHT encoder: +/- 1 second

  START button: GPIO 13
  Running LED: GPIO 16
  Countdown LEDs: GPIO 17, 19, 14
  Buzzer: GPIO 22

  MODE SELECTOR:
  Switch 1: GPIO 21
  Switch 2: GPIO 34

  GPIO 34 and GPIO 35 require external
  10k pull-up resistors to 3.3V.

  RIGHT encoder button: GPIO 35
  (Reserved for future button functions.)

  TFT:
  CS:   GPIO 5
  DC:   GPIO 4
  SCK:  GPIO 18
  MOSI: GPIO 23
  MISO: Not connected

  COLOUR MODE:
  All LEDs OFF.
  TFT screen black.
  Physical hardware will disable backlight.
*/

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>

// ---------- TFT PIN ASSIGNMENTS ----------

#define TFT_CS  5
#define TFT_DC  4

Adafruit_ILI9341 tft(TFT_CS, TFT_DC);

// ---------- OTHER PIN ASSIGNMENTS ----------

#define LEFT_CLK  32
#define LEFT_DT   33
#define LEFT_SW   25

#define RIGHT_CLK 26
#define RIGHT_DT  27
#define RIGHT_SW  35

#define START_BUTTON 13

#define RUN_LED 16
#define LED_3   17
#define LED_2   19
#define LED_1   14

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

// ---------- TIMER VARIABLES ----------

long setSeconds = 10;

unsigned long remainingMs = 10000;
unsigned long elapsedMs = 0;
unsigned long lastTick = 0;

bool timerRunning = false;
int lastDisplayedTenth = -1;

// ---------- RUNNING LED ----------

unsigned long lastRunLedToggle = 0;
bool runLedState = true;

// ---------- MODE SELECTOR ----------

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

void updateRunLed();
void updateCountdownLeds();
void updateDisplay();
void printTime();
void printModeStatus();
void updateModeSelector();

// ---------- MODE FUNCTIONS ----------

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
  Serial.println("MODE SELECTED");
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

void updateDisplay() {

  // Colour and invalid modes: screen black.
  // Physical hardware will also disable backlight.

  if (currentMode == MODE_COLOUR ||
      currentMode == MODE_INVALID) {

    tft.fillScreen(ILI9341_BLACK);
    return;
  }

  tft.fillScreen(ILI9341_BLACK);

  // Mode heading
  tft.setTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(12, 12);

  if (currentMode == MODE_BW) {
    tft.print("B&W PAPER");
  } else {
    tft.print("FILM");
  }

  tft.drawFastHLine(10, 42, 300, ILI9341_RED);

  // Timer value
  updateDisplayTime();

  // Status
  tft.setTextColor(ILI9341_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(12, 165);

  if (timerRunning) {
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

  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(12, 205);
  tft.print("LEFT +/-10  RIGHT +/-1");
}


// Update only the timer value, without redrawing the whole screen.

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

// ---------- BUZZER FUNCTIONS ----------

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

// ---------- BUTTON FUNCTIONS ----------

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

void adjustTime(int change, const char *name) {

  if (timerRunning) return;

  setSeconds += change;

  if (setSeconds < 1) setSeconds = 1;
  if (setSeconds > 5999) setSeconds = 5999;

  remainingMs = (unsigned long)setSeconds * 1000UL;
  elapsedMs = 0;

  Serial.print(name);
  Serial.print(" encoder changed time: ");
  
  updateDisplayTime();
  
  printTime();
}

void readEncoder(
  int clkPin,
  int dtPin,
  EncoderState &encoder,
  int secondsPerStep,
  const char *name
) {

  int currentAB =
    (digitalRead(clkPin) << 1) |
    digitalRead(dtPin);

  int index = (encoder.lastAB << 2) | currentAB;

  encoder.position += encoderTable[index];
  encoder.lastAB = currentAB;

  if (encoder.position >= 4) {

    adjustTime(secondsPerStep, name);
    encoder.position = 0;
  }

  if (encoder.position <= -4) {

    adjustTime(-secondsPerStep, name);
    encoder.position = 0;
  }
}

// ---------- TIMER CONTROL ----------

void toggleTimer() {

  if (!timerRunning) {

    if (remainingMs == 0) {

      remainingMs = (unsigned long)setSeconds * 1000UL;
      elapsedMs = 0;
    }

    timerRunning = true;
    lastTick = millis();

    lastRunLedToggle = millis();
    runLedState = true;

    queueBeeps(1, 1800, 100);

    Serial.println("TIMER STARTED");

  } else {

    timerRunning = false;

    stopBuzzer();

    Serial.println("TIMER PAUSED");
  }

  lastDisplayedTenth = -1;

  updateCountdownLeds();
  updateRunLed();
  
  // Blank display if in colour paper mode
  if (currentMode != MODE_COLOUR &&
      currentMode != MODE_INVALID) {
   
  // Update the status area only.
  tft.fillRect(0, 155, 320, 85, ILI9341_BLACK);

  tft.setTextColor(ILI9341_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(12, 165);

if (timerRunning) {
  tft.print("RUNNING");
} else {
  tft.print("PAUSED");
}
}
}

// ---------- TIMER ALERTS ----------

void checkAlerts(
  unsigned long previousElapsed,
  unsigned long currentElapsed
) {

  unsigned long totalMs =
    (unsigned long)setSeconds * 1000UL;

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

    elapsedMs = (unsigned long)setSeconds * 1000UL;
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

  // GPIO35 has an external 10k pull-up.
  pinMode(RIGHT_SW, INPUT);

  // Buttons

  pinMode(START_BUTTON, INPUT_PULLUP);

  // LEDs

  pinMode(RUN_LED, OUTPUT);
  pinMode(LED_3, OUTPUT);
  pinMode(LED_2, OUTPUT);
  pinMode(LED_1, OUTPUT);

  pinMode(BUZZER_PIN, OUTPUT);

  // Mode selector
  // GPIO34 has an external 10k pull-up.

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

  initialiseButton(startButton, START_BUTTON);

  // Initialise TFT SPI
  // MISO deliberately unused.

  SPI.begin(18, 19, 23, TFT_CS);

  tft.begin();

  pinMode(LED_2, OUTPUT);
  digitalWrite(LED_2, LOW);

  tft.setRotation(1);

  // Read initial selector position

  stableSwitch1 = digitalRead(MODE_SWITCH_1);
  stableSwitch2 = digitalRead(MODE_SWITCH_2);

  candidateSwitch1 = stableSwitch1;
  candidateSwitch2 = stableSwitch2;

  currentMode =
    determineMode(stableSwitch1, stableSwitch2);

  lastModeChange = millis();

  Serial.println();
  Serial.println("DARKROOM COMPANION");
  Serial.println("MILESTONE 7B READY");
  Serial.println("--------------------");

  printModeStatus();
  printTime();

  updateDisplay();
}

// ---------- MAIN LOOP ----------

void loop() {

  updateModeSelector();

  readEncoder(
    LEFT_CLK, LEFT_DT,
    leftEncoder, 10, "LEFT"
  );

  readEncoder(
    RIGHT_CLK, RIGHT_DT,
    rightEncoder, 1, "RIGHT"
  );

  if (buttonPressed(START_BUTTON, startButton)) {
    toggleTimer();
  }

  updateTimer();
  updateBuzzer();
  updateRunLed();

  
}
