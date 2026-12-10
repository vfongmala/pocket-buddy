#pragma once

#include <cstddef>
#include <cstdint>

#include "board_hal.h"

namespace pocketbuddy {

enum class SleepWallpaperStyle : uint8_t {
  Minimal = 0,
  Geometric = 1,
  Blank = 2,
  Custom = 3,
  Random = 4,
};

enum class LauncherViewMode : uint8_t {
  List = 0,
  Card = 1,
  Thumbnail = 2,
};

struct SystemSettings {
  uint16_t            sleep_timeout_sec = 300;  // 0 = Never; presets: 60, 180, 300, 600, 0
  uint8_t             font_size_preset  = 2;    // 1 = Small, 2 = Medium, 3 = Large
  SleepWallpaperStyle sleep_wallpaper   = SleepWallpaperStyle::Minimal;
  char                sleep_wallpaper_file[64] = {};
  char                wifi_ssid[33]     = {};
  char                wifi_pass[65]     = {};
  int16_t             tz_offset_min     = 0;     // Minutes from UTC (e.g. +660 = UTC+11:00)
  bool                use_24h_clock     = true;
  LauncherViewMode    launcher_mode     = LauncherViewMode::List;
};

class SettingsStore {
 public:
  static void load(SystemSettings& out);
  static void save(const SystemSettings& s);

  static const char* fontSizeLabel(uint8_t preset);
  static const char* wallpaperLabel(SleepWallpaperStyle style);
  static const char* launcherModeLabel(LauncherViewMode mode);
  static uint16_t    nextTimeoutPreset(uint16_t current);
  static uint8_t     nextFontSizePreset(uint8_t current);
  static SleepWallpaperStyle nextWallpaperStyle(SleepWallpaperStyle current);
  static LauncherViewMode    nextLauncherMode(LauncherViewMode current);
  static int16_t     nextTimezonePreset(int16_t current);
  static void        formatTimezoneLabel(int16_t offsetMin, char* buf, size_t len);
  static void        applyTimezone(int16_t offsetMin);
  static bool        isClockValid();
  static bool        formatLocalTime(const SystemSettings& s, char* buf, size_t len);
  static bool        formatLocalDateTime(const SystemSettings& s, char* buf, size_t len);
  static bool        syncTimeViaNtp(BoardHal& board, const SystemSettings& s, uint32_t timeoutMs = 8000);
};

// RTC-backed auto-resume and crash-loop guard (survives deep sleep, cleared on cold power loss).
class BootGuard {
 public:
  static constexpr uint8_t kMaxCrashesBeforeFallback = 2;

  // Call once on boot. Returns true if a previous app crashed repeatedly and was cleared.
  static bool checkCrashLoop();

  static const char* lastAppId();
  static void        markAppLaunching(const char* appId);
  static void        markAppHealthy();
  static void        clearLastApp();
};

}  // namespace pocketbuddy
