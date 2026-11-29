#include <Arduino.h>
#include "pins.h"

void setup() {
  // Keep battery power latched and charger enabled before anything else.
  holdPowerRails();

  Serial.begin(115200);
  // Give native USB CDC a brief window to enumerate on the host.
  const uint32_t start = millis();
  while (!Serial && (millis() - start) < 2000) {
    delay(10);
  }

  Serial.println();
  Serial.println("=== pocket-buddy: Phase 0 bring-up ===");
  Serial.printf("Chip:  %s rev %d\n", ESP.getChipModel(), ESP.getChipRevision());
  Serial.printf("Flash: %u MB\n", ESP.getFlashChipSize() / (1024 * 1024));
  Serial.printf("PSRAM: %u KB (free: %u KB)\n",
                ESP.getPsramSize() / 1024,
                ESP.getFreePsram() / 1024);
  Serial.printf("Heap:  %u KB free\n", ESP.getFreeHeap() / 1024);
}

void loop() {
  static uint32_t tick = 0;
  Serial.printf("[pocket-buddy] heartbeat #%lu (uptime: %lu s)\n",
                static_cast<unsigned long>(++tick),
                static_cast<unsigned long>(millis() / 1000));
  delay(2000);
}
