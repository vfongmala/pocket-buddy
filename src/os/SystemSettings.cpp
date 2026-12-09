#include "SystemSettings.h"

#include <Arduino.h>
#include <Preferences.h>
#include <cstring>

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
  out.sleep_wallpaper   = (wp <= 2) ? static_cast<SleepWallpaperStyle>(wp) : SleepWallpaperStyle::Minimal;
  prefs.getString("wifi_ssid", out.wifi_ssid, sizeof(out.wifi_ssid));
  prefs.getString("wifi_pass", out.wifi_pass, sizeof(out.wifi_pass));
  prefs.end();

  if (out.font_size_preset < 1 || out.font_size_preset > 3) {
    out.font_size_preset = 2;
  }
}

void SettingsStore::save(const SystemSettings& s) {
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, false)) {
    return;
  }
  prefs.putUShort("timeout_s", s.sleep_timeout_sec);
  prefs.putUChar("font_sz", s.font_size_preset);
  prefs.putUChar("wallpaper", static_cast<uint8_t>(s.sleep_wallpaper));
  prefs.putString("wifi_ssid", s.wifi_ssid);
  prefs.putString("wifi_pass", s.wifi_pass);
  prefs.end();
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
    case SleepWallpaperStyle::Minimal:
    default:                             return "Minimal";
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
  const uint8_t next = (static_cast<uint8_t>(current) + 1) % 3;
  return static_cast<SleepWallpaperStyle>(next);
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
