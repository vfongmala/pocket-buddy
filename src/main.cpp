#include <Arduino.h>
#include <cstdio>
#include <cstring>
#include <esp_sleep.h>

#include "board_hal.h"
#include "host_api.h"
#include "os/AppRegistry.h"
#include "os/AppRuntime.h"
#include "os/ConnectMode.h"
#include "os/OtaUpdater.h"
#include "os/SleepScreen.h"
#include "os/SystemSettings.h"
#include "os/TtfFontEngine.h"
#include "version.h"

namespace {

using namespace pocketbuddy;

enum class OsScreen : uint8_t {
  Launcher = 0,
  Settings,
  DeviceInfo,
};

constexpr uint32_t kActivePollWindowMs = 2000;

SystemSettings g_settings;
AppRegistry    g_registry;
TtfFontEngine  g_font_engine;
OsScreen       g_screen        = OsScreen::Launcher;
size_t         g_selected_idx  = 0;
uint32_t       g_last_act_ms   = 0;
char           g_notice[72]    = {};

void setNotice(const char* msg) {
  if (msg == nullptr) {
    g_notice[0] = '\0';
    return;
  }
  std::strncpy(g_notice, msg, sizeof(g_notice) - 1);
  g_notice[sizeof(g_notice) - 1] = '\0';
}

uint8_t uiTextSize() {
  return (g_settings.font_size_preset >= 1 && g_settings.font_size_preset <= 3)
             ? g_settings.font_size_preset
             : 2;
}

int16_t uiRowHeight() {
  switch (uiTextSize()) {
    case 1:  return 34;
    case 3:  return 54;
    case 2:
    default: return 44;
  }
}

int16_t uiRowStep() {
  return uiRowHeight() + 10;
}

int16_t uiLineStep() {
  switch (uiTextSize()) {
    case 1:  return 20;
    case 3:  return 36;
    case 2:
    default: return 28;
  }
}

void drawHeader(BoardHal& board, const char* title) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const BatteryInfo batt = board.readBattery();

  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print(title);

  char right[40];
  if (batt.valid) {
    std::snprintf(right, sizeof(right), "%s %d%%%s",
                  board.isSdMounted() ? "SD" : "--",
                  static_cast<int>(batt.percent),
                  batt.charging ? "+" : "");
  } else {
    std::snprintf(right, sizeof(right), "%s BAT?", board.isSdMounted() ? "SD" : "--");
  }
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor(w - static_cast<int16_t>(tw) - 16, 18);
  gfx.print(right);
  gfx.setTextColor(kColorBlack);
}

void drawFooter(BoardHal& board, const char* line1, const char* line2) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());
  const int16_t footerY = h - 72;

  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, footerY + 12);
  gfx.print(line1);
  if (line2 != nullptr) {
    gfx.setCursor(16, footerY + 38);
    gfx.print(line2);
  }
}

void drawRow(BoardHal& board, int16_t y, const char* left, const char* right, bool selected) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const uint8_t sz = uiTextSize();
  const int16_t rowH = uiRowHeight();
  const int16_t textY = y + (rowH - static_cast<int16_t>(sz * 8)) / 2;

  gfx.setTextColor(kColorBlack);
  if (selected) {
    // Double border + left accent bar avoids solid-fill ghosting on partial refresh.
    gfx.drawRect(16, y, w - 32, rowH, kColorBlack);
    gfx.drawRect(18, y + 2, w - 36, rowH - 4, kColorBlack);
    gfx.fillRect(16, y, 8, rowH, kColorBlack);
  } else {
    gfx.drawRect(16, y, w - 32, rowH, kColorBlack);
  }

  gfx.setTextSize(sz);
  gfx.setCursor(32, textY);
  if (selected) {
    gfx.print("> ");
  }
  gfx.print(left);

  if (right != nullptr && right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(w - static_cast<int16_t>(tw) - 28, textY);
    gfx.print(right);
  }
}

// --- Launcher Screen ---

size_t launcherItemCount() {
  // All discovered SD apps + 3 built-in Base OS items ("Connect (Wi-Fi)", "Settings", "Device Info").
  return g_registry.count() + 3;
}

void drawLauncher(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  board.clearBuffer();
  drawHeader(board, "pocket-buddy");

  int16_t y = 68;

  if (g_notice[0] != '\0') {
    gfx.fillRect(16, y, w - 32, 36, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(26, y + 10);
    gfx.print(g_notice);
    gfx.setTextColor(kColorBlack);
    y += 48;
  }

  const uint8_t sz = uiTextSize();
  const int16_t rowStep = uiRowStep();
  const int16_t lineStep = uiLineStep();

  // External apps section
  gfx.setTextSize(sz);
  gfx.setCursor(16, y);
  gfx.print("APPS");
  y += lineStep;

  if (g_registry.count() == 0) {
    const int16_t boxH = lineStep * 2 + 24;
    gfx.drawRect(16, y, w - 32, boxH, kColorBlack);
    gfx.setCursor(28, y + 12);
    gfx.print(board.isSdMounted() ? "No apps installed yet." : "No microSD card.");
    gfx.setCursor(28, y + 12 + lineStep);
    gfx.print("Drop .elf in /apps/");
    y += boxH + 16;
  } else {
    for (size_t i = 0; i < g_registry.count(); ++i) {
      const AppEntry& app = g_registry.at(i);
      const char* badge = app.compatible ? app.version : app.incompat_msg;
      drawRow(board, y, app.name, badge, g_selected_idx == i);
      y += rowStep;
    }
    y += 8;
  }

  // Built-in Base OS section
  gfx.setTextSize(sz);
  gfx.setCursor(16, y);
  gfx.print("SYSTEM");
  y += lineStep;

  const size_t connectIdx  = g_registry.count();
  const size_t settingsIdx = g_registry.count() + 1;
  const size_t infoIdx     = g_registry.count() + 2;

  drawRow(board, y, "Connect (Wi-Fi)", ">", g_selected_idx == connectIdx);
  y += rowStep;
  drawRow(board, y, "Settings", ">", g_selected_idx == settingsIdx);
  y += rowStep;
  drawRow(board, y, "Device Info", ">", g_selected_idx == infoIdx);

  drawFooter(board, "UP/DN: select   OK: open", "Hold UP: clear  OK: sleep");
}

// --- Settings Screen ---

constexpr size_t kSettingsItemCount = 5;

void drawSettings(BoardHal& board) {
  board.clearBuffer();
  drawHeader(board, "Settings");

  int16_t y = 84;
  const int16_t step = uiRowStep();
  char val[32];

  drawRow(board, y, "Font Size", SettingsStore::fontSizeLabel(g_settings.font_size_preset),
          g_selected_idx == 0);
  y += step;

  if (g_settings.sleep_timeout_sec == 0) {
    std::strncpy(val, "Never", sizeof(val));
  } else {
    std::snprintf(val, sizeof(val), "%u min",
                  static_cast<unsigned>(g_settings.sleep_timeout_sec / 60));
  }
  drawRow(board, y, "Timeout", val, g_selected_idx == 1);
  y += step;

  drawRow(board, y, "Sleep", SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper),
          g_selected_idx == 2);
  y += step;

  drawRow(board, y, "Rescan SD", board.isSdMounted() ? "OK" : "Mount",
          g_selected_idx == 3);
  y += step;

  drawRow(board, y, "Back", "<", g_selected_idx == 4);

  drawFooter(board, "UP/DN: move   OK: change", "Hold UP: back");
}

// --- Device Info Screen ---

void drawDeviceInfo(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const BatteryInfo batt = board.readBattery();
  const TempHumidityInfo env = board.readTempHumidity();

  board.clearBuffer();
  drawHeader(board, "Device Info");

  int16_t y = 76;
  const uint8_t sz = uiTextSize();
  const int16_t step = uiLineStep();
  char buf[80];
  auto line = [&](const char* txt) {
    gfx.setTextSize(sz);
    gfx.setCursor(20, y);
    gfx.print(txt);
    y += step;
  };

  std::snprintf(buf, sizeof(buf), "FW:      %s (%s)",
                PB_FIRMWARE_VERSION, OtaUpdater::runningSlotLabel());
  line(buf);
  std::snprintf(buf, sizeof(buf), "Board:   %s", board.boardName());
  line(buf);
  std::snprintf(buf, sizeof(buf), "Arch:    %s  HostApi: v%u",
                board.chipArch(), static_cast<unsigned>(PB_HOST_API_VERSION));
  line(buf);
  std::snprintf(buf, sizeof(buf), "Screen:  %ux%u",
                static_cast<unsigned>(board.screenWidth()),
                static_cast<unsigned>(board.screenHeight()));
  line(buf);
  std::snprintf(buf, sizeof(buf), "Flash:   %u MB",
                static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)));
  line(buf);
  std::snprintf(buf, sizeof(buf), "PSRAM:   %u KB free",
                static_cast<unsigned>(ESP.getFreePsram() / 1024));
  line(buf);
  std::snprintf(buf, sizeof(buf), "Heap:    %u KB free",
                static_cast<unsigned>(ESP.getFreeHeap() / 1024));
  line(buf);

  if (batt.valid) {
    std::snprintf(buf, sizeof(buf), "Battery: %d%%  %u mV  %d mA",
                  static_cast<int>(batt.percent),
                  static_cast<unsigned>(batt.voltage_mv),
                  static_cast<int>(batt.current_ma));
  } else {
    std::snprintf(buf, sizeof(buf), "Battery: unavailable");
  }
  line(buf);

  if (env.valid) {
    std::snprintf(buf, sizeof(buf), "Room:    %.1f C  %.0f%% RH",
                  static_cast<double>(env.temperature_c),
                  static_cast<double>(env.humidity_rh));
  } else {
    std::snprintf(buf, sizeof(buf), "Room:    SHT40 unavailable");
  }
  line(buf);

  std::snprintf(buf, sizeof(buf), "microSD: %s (%u apps)",
                board.isSdMounted() ? "Mounted" : "No card",
                static_cast<unsigned>(g_registry.count()));
  line(buf);

  drawFooter(board, "OK / Hold UP: back", "Hold OK: sleep / power off");
}

void renderCurrentScreen(BoardHal& board, bool forceFull = false) {
  switch (g_screen) {
    case OsScreen::Settings:   drawSettings(board);   break;
    case OsScreen::DeviceInfo: drawDeviceInfo(board); break;
    case OsScreen::Launcher:
    default:                   drawLauncher(board);   break;
  }
  board.refresh(forceFull);
}

void enterBaseOsSleep(BoardHal& board) {
  BootGuard::clearLastApp();
  drawSleepWallpaper(board, g_settings.sleep_wallpaper);
  board.refresh(true);
  Serial.println("[os] Entering deep sleep");
  Serial.flush();
  board.enterDeepSleep();
}

void enterBaseOsPowerOff(BoardHal& board) {
  BootGuard::clearLastApp();
  drawSleepWallpaper(board, SleepWallpaperStyle::Minimal, "Powering off...");
  board.refresh(true);
  Serial.println("[os] Powering off");
  Serial.flush();
  board.powerOff();
}

void launchAppAndReturn(BoardHal& board, const AppEntry& app, PbWakeReason wakeReason) {
  const AppRunResult res = AppRuntime::runApp(app, wakeReason);
  if (!res.launched && res.error_msg[0] != '\0') {
    setNotice(res.error_msg);
  } else {
    setNotice(nullptr);
  }
  // Refresh Launcher cleanly when returning from an app.
  g_screen = OsScreen::Launcher;
  g_last_act_ms = millis();
  renderCurrentScreen(board, true);
}

void handleEvent(BoardHal& board, LogicalEvent ev) {
  if (ev == LogicalEvent::PowerSleep) {
    enterBaseOsSleep(board);
    return;
  }
  if (ev == LogicalEvent::PowerOff) {
    enterBaseOsPowerOff(board);
    return;
  }

  // Clear one-shot notice banners on the next user interaction.
  setNotice(nullptr);

  if (g_screen == OsScreen::Launcher) {
    const size_t total = launcherItemCount();
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      renderCurrentScreen(board, true);  // Force full clear on Launcher
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx < g_registry.count()) {
        launchAppAndReturn(board, g_registry.at(g_selected_idx), PB_WAKE_LAUNCH);
      } else if (g_selected_idx == g_registry.count()) {
        ConnectMode::run(board, g_settings, g_registry);
        g_screen = OsScreen::Launcher;
        g_selected_idx = 0;
        g_last_act_ms = millis();
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == g_registry.count() + 1) {
        g_screen = OsScreen::Settings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else {
        g_screen = OsScreen::DeviceInfo;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::Settings) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kSettingsItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kSettingsItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Launcher;
      g_selected_idx = g_registry.count() + 1;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          g_settings.font_size_preset = SettingsStore::nextFontSizePreset(g_settings.font_size_preset);
          SettingsStore::save(g_settings);
          AppRuntime::syncSettings(g_settings);
          forceFull = true;
          break;
        case 1:
          g_settings.sleep_timeout_sec = SettingsStore::nextTimeoutPreset(g_settings.sleep_timeout_sec);
          SettingsStore::save(g_settings);
          break;
        case 2:
          g_settings.sleep_wallpaper = SettingsStore::nextWallpaperStyle(g_settings.sleep_wallpaper);
          SettingsStore::save(g_settings);
          break;
        case 3:
          if (!board.isSdMounted()) {
            board.mountSd();
          }
          g_registry.scan(board);
          break;
        case 4:
          g_screen = OsScreen::Launcher;
          g_selected_idx = g_registry.count() + 1;
          forceFull = true;
          break;
      }
      renderCurrentScreen(board, forceFull);
    }
    return;
  }

  if (g_screen == OsScreen::DeviceInfo) {
    if (ev == LogicalEvent::Confirm || ev == LogicalEvent::Back) {
      g_screen = OsScreen::Launcher;
      g_selected_idx = g_registry.count() + 2;
      renderCurrentScreen(board, true);
    }
  }
}

}  // namespace

void setup() {
  BoardHal& board = getBoard();
  board.init();

  Serial.begin(115200);
  const uint32_t start = millis();
  while (!Serial && (millis() - start) < 1200) {
    delay(10);
  }

  Serial.println();
  Serial.printf("=== pocket-buddy Base OS v%s (%s) ===\n",
                PB_FIRMWARE_VERSION, OtaUpdater::runningSlotLabel());

  // Hardware & display are up; commit any pending OTA image so bootloader won't roll back.
  OtaUpdater::markBootValidIfPending();

  SettingsStore::load(g_settings);
  const bool hadCrashLoop = BootGuard::checkCrashLoop();

  if (board.mountSd()) {
    g_registry.scan(board);
  }
  Serial.printf("[os] SD=%s, apps=%u, timeout=%us, ui_font=%s, wallpaper=%s\n",
                board.isSdMounted() ? "mounted" : "none",
                static_cast<unsigned>(g_registry.count()),
                static_cast<unsigned>(g_settings.sleep_timeout_sec),
                SettingsStore::fontSizeLabel(g_settings.font_size_preset),
                SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper));

  AppRuntime::init(board, g_settings, g_font_engine);

  // Auto-resume the last active app after deep sleep (protected by BootGuard).
  if (!hadCrashLoop && board.wakeReason() == WakeReason::ButtonWake) {
    const AppEntry* resumeApp = g_registry.findById(BootGuard::lastAppId());
    if (resumeApp != nullptr && resumeApp->compatible) {
      Serial.printf("[os] Auto-resuming '%s'\n", resumeApp->id);
      launchAppAndReturn(board, *resumeApp, PB_WAKE_RESUME);
      return;
    }
  }

  if (hadCrashLoop) {
    setNotice("App crashed -> returned to Launcher");
  }

  g_screen       = OsScreen::Launcher;
  g_selected_idx = 0;
  renderCurrentScreen(board, true);
  g_last_act_ms  = millis();
}

void loop() {
  BoardHal& board = getBoard();
  const LogicalEvent ev = board.pollEvent();

  if (ev != LogicalEvent::None) {
    handleEvent(board, ev);
    // Start active polling window AFTER screen refresh completes.
    g_last_act_ms = millis();
    return;
  }

  // Enforce configured screen sleep timeout.
  if (g_settings.sleep_timeout_sec > 0) {
    const uint32_t limitMs = static_cast<uint32_t>(g_settings.sleep_timeout_sec) * 1000u;
    if ((millis() - g_last_act_ms) >= limitMs) {
      enterBaseOsSleep(board);
      return;
    }
  }

  if ((millis() - g_last_act_ms) >= kActivePollWindowMs) {
    board.enterLightSleep(500);
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO) {
      // Stay in fast active polling so debounce captures the full press + release.
      g_last_act_ms = millis();
    }
  } else {
    delay(10);
  }
}
