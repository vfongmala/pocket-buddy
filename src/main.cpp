#include <Arduino.h>
#include <cstdio>

#include "board_hal.h"

namespace {

using namespace pocketbuddy;

constexpr size_t   kMaxSdPreviewEntries = 8;
constexpr uint32_t kActivePollWindowMs  = 2000;

LogicalEvent g_last_event   = LogicalEvent::None;
uint32_t     g_event_count  = 0;
uint32_t     g_last_act_ms  = 0;
SdFileEntry  g_sd_entries[kMaxSdPreviewEntries];
size_t       g_sd_count     = 0;

void drawBringupScreen(BoardHal& board, const char* statusBanner = nullptr) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());

  const BatteryInfo batt = board.readBattery();

  board.clearBuffer();
  gfx.setTextWrap(false);

  // --- Top Header Bar ---
  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print("pocket-buddy  1A");

  char hdrRight[40];
  if (batt.valid) {
    std::snprintf(hdrRight, sizeof(hdrRight), "%s %d%%%s",
                  wakeReasonName(board.wakeReason()),
                  static_cast<int>(batt.percent),
                  batt.charging ? "+" : "");
  } else {
    std::snprintf(hdrRight, sizeof(hdrRight), "%s BAT?%s",
                  wakeReasonName(board.wakeReason()),
                  batt.charging ? "+" : "");
  }
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.getTextBounds(hdrRight, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor(w - static_cast<int16_t>(tw) - 16, 18);
  gfx.print(hdrRight);

  // --- Body ---
  gfx.setTextColor(kColorBlack);
  int16_t y = 74;

  auto drawSection = [&](const char* title) {
    gfx.setTextSize(2);
    gfx.setCursor(16, y);
    gfx.print(title);
    y += 24;
    gfx.drawFastHLine(16, y, w - 32, kColorBlack);
    y += 14;
  };

  auto drawLine = [&](const char* text) {
    gfx.setTextSize(2);
    gfx.setCursor(20, y);
    gfx.print(text);
    y += 26;
  };

  char buf[96];

  // Hardware & Memory
  drawSection("HARDWARE");
  std::snprintf(buf, sizeof(buf), "Board: %s (%s)", board.boardName(), board.chipArch());
  drawLine(buf);
  std::snprintf(buf, sizeof(buf), "Screen: %ux%u  Partials: %u/%u",
                static_cast<unsigned>(board.screenWidth()),
                static_cast<unsigned>(board.screenHeight()),
                static_cast<unsigned>(board.partialRefreshCount()),
                static_cast<unsigned>(board.maxPartialBeforeFull()));
  drawLine(buf);
  std::snprintf(buf, sizeof(buf), "Flash: %u MB  PSRAM: %u KB free",
                static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)),
                static_cast<unsigned>(ESP.getFreePsram() / 1024));
  drawLine(buf);

  if (batt.valid) {
    std::snprintf(buf, sizeof(buf), "Batt: %d%%  %u mV  %d mA%s",
                  static_cast<int>(batt.percent),
                  static_cast<unsigned>(batt.voltage_mv),
                  static_cast<int>(batt.current_ma),
                  batt.charging ? " [CHG]" : "");
  } else {
    std::snprintf(buf, sizeof(buf), "Batt: gauge unavailable%s",
                  batt.charging ? " [CHG]" : "");
  }
  drawLine(buf);

  y += 16;

  // microSD
  drawSection("MICROSD (SHARED SPI)");
  if (board.isSdMounted()) {
    std::snprintf(buf, sizeof(buf), "Status: Mounted (%u shown)",
                  static_cast<unsigned>(g_sd_count));
    drawLine(buf);
    for (size_t i = 0; i < g_sd_count; ++i) {
      if (g_sd_entries[i].is_dir) {
        std::snprintf(buf, sizeof(buf), "  [DIR] %.28s", g_sd_entries[i].name);
      } else {
        std::snprintf(buf, sizeof(buf), "  %.24s (%u KB)",
                      g_sd_entries[i].name,
                      static_cast<unsigned>((g_sd_entries[i].size_bytes + 1023) / 1024));
      }
      drawLine(buf);
    }
  } else {
    drawLine("Status: No card / not mounted");
    drawLine("Insert FAT32+MBR card & press OK");
  }

  y += 16;

  // Input Test
  drawSection("INPUT & POWER TEST");
  std::snprintf(buf, sizeof(buf), "Last Event: %s (#%lu)",
                logicalEventName(g_last_event),
                static_cast<unsigned long>(g_event_count));
  drawLine(buf);
  std::snprintf(buf, sizeof(buf), "Uptime: %lu s",
                static_cast<unsigned long>(millis() / 1000));
  drawLine(buf);

  if (statusBanner != nullptr) {
    y += 16;
    gfx.fillRect(16, y, w - 32, 44, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(28, y + 14);
    gfx.print(statusBanner);
    gfx.setTextColor(kColorBlack);
  }

  // --- Controls Footer ---
  const int16_t footerY = h - 76;
  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, footerY + 12);
  gfx.print("UP/DN: test  OK: refresh");
  gfx.setCursor(16, footerY + 40);
  gfx.print("Hold UP: clear  OK: sleep/off");
}

void logBootDiagnostics(BoardHal& board) {
  const BatteryInfo batt = board.readBattery();
  Serial.println();
  Serial.println("=== pocket-buddy: Phase 1A Bring-up ===");
  Serial.printf("Board:  %s (%s)\n", board.boardName(), board.chipArch());
  Serial.printf("Wake:   %s\n", wakeReasonName(board.wakeReason()));
  Serial.printf("Chip:   %s rev %d\n", ESP.getChipModel(), ESP.getChipRevision());
  Serial.printf("Flash:  %u MB\n", static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)));
  Serial.printf("PSRAM:  %u KB (free: %u KB)\n",
                static_cast<unsigned>(ESP.getPsramSize() / 1024),
                static_cast<unsigned>(ESP.getFreePsram() / 1024));
  Serial.printf("Heap:   %u KB free\n", static_cast<unsigned>(ESP.getFreeHeap() / 1024));
  Serial.printf("Screen: %ux%u\n",
                static_cast<unsigned>(board.screenWidth()),
                static_cast<unsigned>(board.screenHeight()));
  if (batt.valid) {
    Serial.printf("Batt:   %d%% (%u mV, %d mA, chg=%d)\n",
                  static_cast<int>(batt.percent),
                  static_cast<unsigned>(batt.voltage_mv),
                  static_cast<int>(batt.current_ma),
                  batt.charging ? 1 : 0);
  } else {
    Serial.printf("Batt:   BQ27220 not responding (chg=%d)\n", batt.charging ? 1 : 0);
  }
  Serial.printf("SD:     %s (%u entries)\n",
                board.isSdMounted() ? "mounted" : "not mounted",
                static_cast<unsigned>(g_sd_count));
}

}  // namespace

void setup() {
  BoardHal& board = getBoard();
  board.init();

  Serial.begin(115200);
  const uint32_t start = millis();
  while (!Serial && (millis() - start) < 1500) {
    delay(10);
  }

  if (board.mountSd()) {
    g_sd_count = board.listSdRoot(g_sd_entries, kMaxSdPreviewEntries);
  }

  logBootDiagnostics(board);

  drawBringupScreen(board);
  board.refresh(true);  // Full clear on boot

  g_last_act_ms = millis();
}

void loop() {
  BoardHal& board = getBoard();
  const LogicalEvent ev = board.pollEvent();

  if (ev != LogicalEvent::None) {
    g_last_event  = ev;
    ++g_event_count;
    g_last_act_ms = millis();

    Serial.printf("[input] %s (#%lu)\n",
                  logicalEventName(ev),
                  static_cast<unsigned long>(g_event_count));

    if (ev == LogicalEvent::PowerSleep) {
      drawBringupScreen(board, "Sleeping... Press OK to wake");
      board.refresh(true);
      Serial.println("[power] Entering deep sleep");
      Serial.flush();
      board.enterDeepSleep();
      return;
    }

    if (ev == LogicalEvent::PowerOff) {
      drawBringupScreen(board, "Powering off...");
      board.refresh(true);
      Serial.println("[power] Powering off");
      Serial.flush();
      board.powerOff();
      return;
    }

    if (ev == LogicalEvent::Confirm && !board.isSdMounted()) {
      if (board.mountSd()) {
        g_sd_count = board.listSdRoot(g_sd_entries, kMaxSdPreviewEntries);
      }
    }

    const bool forceFull = (ev == LogicalEvent::Back);
    drawBringupScreen(board);
    board.refresh(forceFull);
    return;
  }

  // Stay responsive during active interaction; drop into light sleep when idle.
  if ((millis() - g_last_act_ms) >= kActivePollWindowMs) {
    board.enterLightSleep(500);
  } else {
    delay(10);
  }
}
