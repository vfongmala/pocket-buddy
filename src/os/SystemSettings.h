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

enum class RotationMode : uint8_t {
  Portrait     = 0,  // 0 deg (default)
  Landscape    = 1,  // 90 deg CW
  Portrait180  = 2,  // 180 deg
  Landscape270 = 3,  // 270 deg CW
  Auto         = 4,  // IMU-driven
};

constexpr size_t kMaxProfiles  = 4;
constexpr size_t kMaxSavedWifi = 5;

struct SavedWifi {
  char ssid[33] = {};
  char pass[65] = {};
};

struct UserProfile {
  uint8_t id       = 0;     // Stable slot ID 0..3 (slot 0 is Default, cannot be deleted)
  bool    used     = false;
  char    name[21] = {};
};

struct ProfileRoster {
  UserProfile slots[kMaxProfiles];
  uint8_t     active_id = 0;

  size_t activeCount() const {
    size_t n = 0;
    for (size_t i = 0; i < kMaxProfiles; ++i) {
      if (slots[i].used) ++n;
    }
    return n;
  }
};

struct SystemSettings {
  // Per-profile preferences (stored in pb_u<active_profile_id>)
  uint16_t            sleep_timeout_sec        = 300;  // 0 = Never; presets: 60, 180, 300, 600, 0
  uint8_t             font_size_preset         = 2;    // 1 = Small, 2 = Medium, 3 = Large
  uint8_t             display_size_preset      = 2;    // 1 = Small, 2 = Default, 3 = Large
  SleepWallpaperStyle sleep_wallpaper          = SleepWallpaperStyle::Minimal;
  char                sleep_wallpaper_file[64] = {};
  LauncherViewMode    launcher_mode            = LauncherViewMode::List;
  RotationMode        rotation_mode            = RotationMode::Portrait;

  // Shared device-level settings (stored in pb_sys)
  char                wifi_ssid[33]            = {};
  char                wifi_pass[65]            = {};
  SavedWifi           saved_wifi[kMaxSavedWifi];
  uint8_t             saved_wifi_count         = 0;
  bool                keep_wifi_on             = false;
  bool                ble_enabled              = true;
  int16_t             tz_offset_min            = 0;    // Minutes from UTC (e.g. +660 = UTC+11:00)
  bool                use_24h_clock            = true;
  uint8_t             active_profile_id        = 0;    // Active profile slot (0..3)
};

class SettingsStore {
 public:
  static void load(SystemSettings& out);
  static void save(const SystemSettings& s);

  static const char* fontSizeLabel(uint8_t preset);
  static const char* displaySizeLabel(uint8_t preset);
  static const char* wallpaperLabel(SleepWallpaperStyle style);
  static const char* launcherModeLabel(LauncherViewMode mode);
  static const char* rotationModeLabel(RotationMode mode);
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

  // Multi-Wi-Fi helpers (up to kMaxSavedWifi saved networks).
  static void        upsertSavedWifi(SystemSettings& s, const char* ssid, const char* pass);
  static bool        removeSavedWifi(SystemSettings& s, const char* ssid);
  static const char* findSavedWifiPass(const SystemSettings& s, const char* ssid);
  // Connects to the strongest visible saved Wi-Fi network (or directly if only 1 saved).
  static bool        connectBestSavedWifi(const SystemSettings& s, uint32_t timeoutMs = 10000,
                                          char* outConnectedSsid = nullptr, size_t outSsidLen = 0);
};

class ProfileStore {
 public:
  static void loadRoster(ProfileRoster& out);
  static void activeProfileName(uint8_t profileId, char* out, size_t outLen);
  static bool switchProfile(uint8_t slotId, SystemSettings& settings);
  static bool createProfile(const char* name, uint8_t& outSlotId);
  static bool renameProfile(uint8_t slotId, const char* name);
  static bool deleteProfile(uint8_t slotId, SystemSettings& settings);

  // Maps /data/... to /profiles/u<id>/data/... for profileId > 0.
  // Profile 0 stays on /data/... for full backwards compatibility.
  static void mapAppDataPath(uint8_t profileId, const char* path, char* out, size_t outLen);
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
