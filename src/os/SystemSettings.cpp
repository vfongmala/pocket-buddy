#include "SystemSettings.h"

#include <Arduino.h>
#include <Preferences.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace pocketbuddy {

namespace {

constexpr const char* kPrefsNamespace = "pb_sys";
constexpr uint32_t    kRtcMagic       = 0x50425254u;  // "PBRT"

struct RtcBootState {
  uint32_t magic;
  uint8_t  launch_attempts;
  char     last_app_id[64];
};

RTC_DATA_ATTR RtcBootState g_rtc_state;

void ensureRtcInit() {
  if (g_rtc_state.magic != kRtcMagic) {
    std::memset(&g_rtc_state, 0, sizeof(g_rtc_state));
    g_rtc_state.magic = kRtcMagic;
  }
}

}  // namespace

void SettingsStore::load(SystemSettings& out) {
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, true)) {
    return;
  }
  out.sleep_timeout_sec = prefs.getUShort("timeout_s", out.sleep_timeout_sec);
  out.font_size_preset  = prefs.getUChar("font_sz", out.font_size_preset);
  const uint8_t wp      = prefs.getUChar("wallpaper", static_cast<uint8_t>(out.sleep_wallpaper));
  out.sleep_wallpaper   = (wp <= 4) ? static_cast<SleepWallpaperStyle>(wp) : SleepWallpaperStyle::Minimal;
  prefs.getString("wp_file", out.sleep_wallpaper_file, sizeof(out.sleep_wallpaper_file));
  prefs.getString("wifi_ssid", out.wifi_ssid, sizeof(out.wifi_ssid));
  prefs.getString("wifi_pass", out.wifi_pass, sizeof(out.wifi_pass));
  out.tz_offset_min     = prefs.getShort("tz_min", out.tz_offset_min);
  out.use_24h_clock     = prefs.getBool("clk_24h", out.use_24h_clock);
  const uint8_t lm      = prefs.getUChar("lnch_mode", static_cast<uint8_t>(out.launcher_mode));
  out.launcher_mode     = (lm <= 2) ? static_cast<LauncherViewMode>(lm) : LauncherViewMode::List;
  prefs.end();

  if (out.font_size_preset < 1 || out.font_size_preset > 3) {
    out.font_size_preset = 2;
  }
  if (out.tz_offset_min < -720 || out.tz_offset_min > 840) {
    out.tz_offset_min = 0;
  }
  applyTimezone(out.tz_offset_min);
}

void SettingsStore::save(const SystemSettings& s) {
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, false)) {
    return;
  }
  prefs.putUShort("timeout_s", s.sleep_timeout_sec);
  prefs.putUChar("font_sz", s.font_size_preset);
  prefs.putUChar("wallpaper", static_cast<uint8_t>(s.sleep_wallpaper));
  prefs.putString("wp_file", s.sleep_wallpaper_file);
  prefs.putString("wifi_ssid", s.wifi_ssid);
  prefs.putString("wifi_pass", s.wifi_pass);
  prefs.putShort("tz_min", s.tz_offset_min);
  prefs.putBool("clk_24h", s.use_24h_clock);
  prefs.putUChar("lnch_mode", static_cast<uint8_t>(s.launcher_mode));
  prefs.end();
  applyTimezone(s.tz_offset_min);
}

const char* SettingsStore::fontSizeLabel(uint8_t preset) {
  switch (preset) {
    case 1:  return "Small";
    case 3:  return "Large";
    case 2:
    default: return "Medium";
  }
}

const char* SettingsStore::wallpaperLabel(SleepWallpaperStyle style) {
  switch (style) {
    case SleepWallpaperStyle::Geometric: return "Geometric";
    case SleepWallpaperStyle::Blank:     return "Blank";
    case SleepWallpaperStyle::Custom:    return "Custom";
    case SleepWallpaperStyle::Random:    return "Random";
    case SleepWallpaperStyle::Minimal:
    default:                             return "Minimal";
  }
}

const char* SettingsStore::launcherModeLabel(LauncherViewMode mode) {
  switch (mode) {
    case LauncherViewMode::Card:      return "Card";
    case LauncherViewMode::Thumbnail: return "Thumbnail";
    case LauncherViewMode::List:
    default:                          return "List";
  }
}

uint16_t SettingsStore::nextTimeoutPreset(uint16_t current) {
  switch (current) {
    case 60:  return 180;
    case 180: return 300;
    case 300: return 600;
    case 600: return 0;
    default:  return 60;
  }
}

uint8_t SettingsStore::nextFontSizePreset(uint8_t current) {
  return (current >= 3) ? 1 : static_cast<uint8_t>(current + 1);
}

SleepWallpaperStyle SettingsStore::nextWallpaperStyle(SleepWallpaperStyle current) {
  const uint8_t next = (static_cast<uint8_t>(current) + 1) % 5;
  return static_cast<SleepWallpaperStyle>(next);
}

LauncherViewMode SettingsStore::nextLauncherMode(LauncherViewMode current) {
  const uint8_t next = (static_cast<uint8_t>(current) + 1) % 3;
  return static_cast<LauncherViewMode>(next);
}

int16_t SettingsStore::nextTimezonePreset(int16_t current) {
  // Common UTC offsets in minutes (including half-hour zones like India +5:30 and Adelaide +9:30/+10:30).
  static constexpr int16_t kPresets[] = {
      -720, -660, -600, -540, -480, -420, -360, -300, -240, -180, -120, -60,
      0, 60, 120, 180, 240, 300, 330, 360, 420, 480, 540, 570, 600, 630, 660, 720, 780, 840};
  constexpr size_t kCount = sizeof(kPresets) / sizeof(kPresets[0]);
  for (size_t i = 0; i < kCount; ++i) {
    if (kPresets[i] > current) {
      return kPresets[i];
    }
  }
  return kPresets[0];
}

void SettingsStore::formatTimezoneLabel(int16_t offsetMin, char* buf, size_t len) {
  if (buf == nullptr || len == 0) {
    return;
  }
  const char sign = (offsetMin >= 0) ? '+' : '-';
  const int  absM = std::abs(static_cast<int>(offsetMin));
  std::snprintf(buf, len, "UTC%c%02d:%02d", sign, absM / 60, absM % 60);
}

void SettingsStore::applyTimezone(int16_t offsetMin) {
  // POSIX TZ sign is inverted: UTC+11:00 is "UTC-11:00".
  const char posixSign = (offsetMin >= 0) ? '-' : '+';
  const int  absM      = std::abs(static_cast<int>(offsetMin));
  char tz[24];
  std::snprintf(tz, sizeof(tz), "UTC%c%02d:%02d", posixSign, absM / 60, absM % 60);
  setenv("TZ", tz, 1);
  tzset();
}

bool SettingsStore::isClockValid() {
  constexpr time_t kMinValidUtc = 1704067200;  // 2024-01-01 00:00:00 UTC
  return time(nullptr) >= kMinValidUtc;
}

bool SettingsStore::formatLocalTime(const SystemSettings& s, char* buf, size_t len) {
  if (buf == nullptr || len == 0) {
    return false;
  }
  if (!isClockValid()) {
    std::snprintf(buf, len, "--:--");
    return false;
  }
  const time_t now = time(nullptr);
  struct tm t{};
  localtime_r(&now, &t);
  if (s.use_24h_clock) {
    std::snprintf(buf, len, "%02d:%02d", t.tm_hour, t.tm_min);
  } else {
    const int h12 = (t.tm_hour % 12 == 0) ? 12 : (t.tm_hour % 12);
    std::snprintf(buf, len, "%d:%02d%s", h12, t.tm_min, (t.tm_hour >= 12) ? "p" : "a");
  }
  return true;
}

bool SettingsStore::formatLocalDateTime(const SystemSettings& s, char* buf, size_t len) {
  if (buf == nullptr || len == 0) {
    return false;
  }
  if (!isClockValid()) {
    std::snprintf(buf, len, "Not set");
    return false;
  }
  const time_t now = time(nullptr);
  struct tm t{};
  localtime_r(&now, &t);
  char timeStr[16];
  formatLocalTime(s, timeStr, sizeof(timeStr));
  std::snprintf(buf, len, "%04d-%02d-%02d %s",
                t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, timeStr);
  return true;
}

bool SettingsStore::syncTimeViaNtp(BoardHal& board, const SystemSettings& s, uint32_t timeoutMs) {
  constexpr time_t kMinValidUtc = 1704067200;  // 2024-01-01 00:00:00 UTC
  configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com");

  const uint32_t start = millis();
  time_t now = time(nullptr);
  while (now < kMinValidUtc && (millis() - start) < timeoutMs) {
    delay(100);
    now = time(nullptr);
  }
  applyTimezone(s.tz_offset_min);

  if (now < kMinValidUtc) {
    Serial.println("[rtc] NTP sync timed out");
    return false;
  }

  board.writeRtcUtc(now);
  Serial.printf("[rtc] NTP synced UTC=%ld\n", static_cast<long>(now));
  return true;
}

bool BootGuard::checkCrashLoop() {
  ensureRtcInit();
  if (g_rtc_state.last_app_id[0] != '\0' &&
      g_rtc_state.launch_attempts >= kMaxCrashesBeforeFallback) {
    Serial.printf("[boot] Crash loop detected for '%s' (%u attempts) -> Launcher fallback\n",
                  g_rtc_state.last_app_id,
                  static_cast<unsigned>(g_rtc_state.launch_attempts));
    g_rtc_state.last_app_id[0]  = '\0';
    g_rtc_state.launch_attempts = 0;
    return true;
  }
  return false;
}

const char* BootGuard::lastAppId() {
  ensureRtcInit();
  return g_rtc_state.last_app_id;
}

void BootGuard::markAppLaunching(const char* appId) {
  ensureRtcInit();
  if (appId == nullptr) {
    return;
  }
  if (std::strncmp(g_rtc_state.last_app_id, appId, sizeof(g_rtc_state.last_app_id)) != 0) {
    std::strncpy(g_rtc_state.last_app_id, appId, sizeof(g_rtc_state.last_app_id) - 1);
    g_rtc_state.last_app_id[sizeof(g_rtc_state.last_app_id) - 1] = '\0';
    g_rtc_state.launch_attempts = 1;
  } else {
    ++g_rtc_state.launch_attempts;
  }
}

void BootGuard::markAppHealthy() {
  ensureRtcInit();
  g_rtc_state.launch_attempts = 0;
}

void BootGuard::clearLastApp() {
  ensureRtcInit();
  g_rtc_state.last_app_id[0]  = '\0';
  g_rtc_state.launch_attempts = 0;
}

}  // namespace pocketbuddy
