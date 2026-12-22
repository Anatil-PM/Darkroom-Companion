#pragma once
#include <Arduino.h>

// Film recipe data structures. Kept in a header because the Arduino .ino
// preprocessor emits function prototypes before sketch-local type definitions.
struct AgitationEvent {
  unsigned long atSeconds;
  String prompt;
  bool confirmation;
};

struct WashStep {
  String instruction;
};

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
