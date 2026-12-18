#include "SystemSettings.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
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

void profileNamespace(uint8_t id, char out[8]) {
  std::snprintf(out, 8, "pb_u%u", static_cast<unsigned>(id % kMaxProfiles));
}

void saveRosterLocked(const ProfileRoster& r) {
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, false)) {
    return;
  }
  prefs.putUChar("prof_act", r.active_id);
  for (size_t i = 0; i < kMaxProfiles; ++i) {
    char kUsed[12], kName[12];
    std::snprintf(kUsed, sizeof(kUsed), "prof_u%u", static_cast<unsigned>(i));
    std::snprintf(kName, sizeof(kName), "prof_n%u", static_cast<unsigned>(i));
    prefs.putBool(kUsed, r.slots[i].used);
    prefs.putString(kName, r.slots[i].name);
  }
  prefs.end();
}

void loadProfilePrefs(uint8_t profileId, SystemSettings& out) {
  // Defaults for a fresh profile
  out.sleep_timeout_sec       = 300;
  out.font_size_preset        = 2;
  out.display_size_preset     = 2;
  out.sleep_wallpaper         = SleepWallpaperStyle::Minimal;
  out.sleep_wallpaper_file[0] = '\0';
  out.launcher_mode           = LauncherViewMode::List;
  out.rotation_mode           = RotationMode::Portrait;

  char ns[8];
  profileNamespace(profileId, ns);

  Preferences up;
  bool hasProfileNs = false;
  if (up.begin(ns, true)) {
    hasProfileNs = up.isKey("inited");
    if (hasProfileNs) {
      out.sleep_timeout_sec = up.getUShort("timeout_s", out.sleep_timeout_sec);
      out.font_size_preset    = up.getUChar("font_sz", out.font_size_preset);
      out.display_size_preset = up.getUChar("disp_sz", out.display_size_preset);
      const uint8_t wp      = up.getUChar("wallpaper", static_cast<uint8_t>(out.sleep_wallpaper));
      out.sleep_wallpaper   = (wp <= 4) ? static_cast<SleepWallpaperStyle>(wp) : SleepWallpaperStyle::Minimal;
      up.getString("wp_file", out.sleep_wallpaper_file, sizeof(out.sleep_wallpaper_file));
      const uint8_t lm      = up.getUChar("lnch_mode", static_cast<uint8_t>(out.launcher_mode));
      out.launcher_mode     = (lm <= 2) ? static_cast<LauncherViewMode>(lm) : LauncherViewMode::List;
      const uint8_t rm      = up.getUChar("rot_mode", static_cast<uint8_t>(out.rotation_mode));
      out.rotation_mode     = (rm <= 4) ? static_cast<RotationMode>(rm) : RotationMode::Portrait;
    }
    up.end();
  }

  // Seamless one-time migration for Slot 0 from legacy pb_sys keys.
  if (!hasProfileNs && profileId == 0) {
    Preferences sys;
    if (sys.begin(kPrefsNamespace, true)) {
      out.sleep_timeout_sec = sys.getUShort("timeout_s", out.sleep_timeout_sec);
      out.font_size_preset  = sys.getUChar("font_sz", out.font_size_preset);
      const uint8_t wp      = sys.getUChar("wallpaper", static_cast<uint8_t>(out.sleep_wallpaper));
      out.sleep_wallpaper   = (wp <= 4) ? static_cast<SleepWallpaperStyle>(wp) : SleepWallpaperStyle::Minimal;
      sys.getString("wp_file", out.sleep_wallpaper_file, sizeof(out.sleep_wallpaper_file));
      const uint8_t lm      = sys.getUChar("lnch_mode", static_cast<uint8_t>(out.launcher_mode));
      out.launcher_mode     = (lm <= 2) ? static_cast<LauncherViewMode>(lm) : LauncherViewMode::List;
      sys.end();
    }
  }

  if (out.font_size_preset < 1 || out.font_size_preset > 3) {
    out.font_size_preset = 2;
  }
  if (out.display_size_preset < 1 || out.display_size_preset > 3) {
    out.display_size_preset = 2;
  }
}

void saveProfilePrefs(const SystemSettings& s) {
  char ns[8];
  profileNamespace(s.active_profile_id, ns);
  Preferences up;
  if (!up.begin(ns, false)) {
    return;
  }
  up.putBool("inited", true);
  up.putUShort("timeout_s", s.sleep_timeout_sec);
  up.putUChar("font_sz", s.font_size_preset);
  up.putUChar("disp_sz", s.display_size_preset);
  up.putUChar("wallpaper", static_cast<uint8_t>(s.sleep_wallpaper));
  up.putString("wp_file", s.sleep_wallpaper_file);
  up.putUChar("lnch_mode", static_cast<uint8_t>(s.launcher_mode));
  up.putUChar("rot_mode", static_cast<uint8_t>(s.rotation_mode));
  up.end();
}

}  // namespace

void SettingsStore::load(SystemSettings& out) {
  ProfileRoster roster;
  ProfileStore::loadRoster(roster);
  out.active_profile_id = roster.active_id;

  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, true)) {
    prefs.getString("wifi_ssid", out.wifi_ssid, sizeof(out.wifi_ssid));
    prefs.getString("wifi_pass", out.wifi_pass, sizeof(out.wifi_pass));
    const uint8_t wcnt = prefs.getUChar("wf_cnt", 0);
    out.saved_wifi_count = 0;
    for (uint8_t i = 0; i < wcnt && i < kMaxSavedWifi; ++i) {
      char ks[12], kp[12];
      std::snprintf(ks, sizeof(ks), "wf_s%u", static_cast<unsigned>(i));
      std::snprintf(kp, sizeof(kp), "wf_p%u", static_cast<unsigned>(i));
      char sbuf[33] = {}, pbuf[65] = {};
      prefs.getString(ks, sbuf, sizeof(sbuf));
      prefs.getString(kp, pbuf, sizeof(pbuf));
      if (sbuf[0] != '\0') {
        std::strncpy(out.saved_wifi[out.saved_wifi_count].ssid, sbuf, sizeof(sbuf) - 1);
        std::strncpy(out.saved_wifi[out.saved_wifi_count].pass, pbuf, sizeof(pbuf) - 1);
        ++out.saved_wifi_count;
      }
    }
    // Migrate legacy single Wi-Fi slot if wf_cnt wasn't populated yet.
    if (out.saved_wifi_count == 0 && out.wifi_ssid[0] != '\0') {
      std::strncpy(out.saved_wifi[0].ssid, out.wifi_ssid, sizeof(out.saved_wifi[0].ssid) - 1);
      std::strncpy(out.saved_wifi[0].pass, out.wifi_pass, sizeof(out.saved_wifi[0].pass) - 1);
      out.saved_wifi_count = 1;
    } else if (out.saved_wifi_count > 0) {
      std::strncpy(out.wifi_ssid, out.saved_wifi[0].ssid, sizeof(out.wifi_ssid) - 1);
      std::strncpy(out.wifi_pass, out.saved_wifi[0].pass, sizeof(out.wifi_pass) - 1);
    }
    out.keep_wifi_on  = prefs.getBool("wf_keep", out.keep_wifi_on);
    out.ble_enabled   = prefs.getBool("ble_on", out.ble_enabled);
    out.tz_offset_min = prefs.getShort("tz_min", out.tz_offset_min);
    out.use_24h_clock = prefs.getBool("clk_24h", out.use_24h_clock);
    prefs.end();
  }

  if (out.tz_offset_min < -720 || out.tz_offset_min > 840) {
    out.tz_offset_min = 0;
  }
  applyTimezone(out.tz_offset_min);
  loadProfilePrefs(out.active_profile_id, out);
}

void SettingsStore::save(const SystemSettings& s) {
  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, false)) {
    prefs.putString("wifi_ssid", s.wifi_ssid);
    prefs.putString("wifi_pass", s.wifi_pass);
    prefs.putUChar("wf_cnt", s.saved_wifi_count);
    for (uint8_t i = 0; i < kMaxSavedWifi; ++i) {
      char ks[12], kp[12];
      std::snprintf(ks, sizeof(ks), "wf_s%u", static_cast<unsigned>(i));
      std::snprintf(kp, sizeof(kp), "wf_p%u", static_cast<unsigned>(i));
      if (i < s.saved_wifi_count) {
        prefs.putString(ks, s.saved_wifi[i].ssid);
        prefs.putString(kp, s.saved_wifi[i].pass);
      } else {
        prefs.putString(ks, "");
        prefs.putString(kp, "");
      }
    }
    prefs.putBool("wf_keep", s.keep_wifi_on);
    prefs.putBool("ble_on", s.ble_enabled);
    prefs.putShort("tz_min", s.tz_offset_min);
    prefs.putBool("clk_24h", s.use_24h_clock);
    prefs.putUChar("prof_act", s.active_profile_id);
    prefs.end();
  }
  saveProfilePrefs(s);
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

const char* SettingsStore::displaySizeLabel(uint8_t preset) {
  switch (preset) {
    case 1:  return "Small";
    case 3:  return "Large";
    case 2:
    default: return "Default";
  }
}

const char* SettingsStore::rotationModeLabel(RotationMode mode) {
  switch (mode) {
    case RotationMode::Landscape:    return "Landscape";
    case RotationMode::Portrait180:  return "Portrait 180";
    case RotationMode::Landscape270: return "Landscape 270";
    case RotationMode::Auto:         return "Auto";
    case RotationMode::Portrait:
    default:                         return "Portrait";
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

void SettingsStore::upsertSavedWifi(SystemSettings& s, const char* ssid, const char* pass) {
  if (ssid == nullptr || ssid[0] == '\0') return;
  const char* p = (pass != nullptr) ? pass : "";

  int existingIdx = -1;
  for (uint8_t i = 0; i < s.saved_wifi_count; ++i) {
    if (std::strcmp(s.saved_wifi[i].ssid, ssid) == 0) {
      existingIdx = static_cast<int>(i);
      break;
    }
  }

  SavedWifi entry{};
  std::strncpy(entry.ssid, ssid, sizeof(entry.ssid) - 1);
  std::strncpy(entry.pass, p, sizeof(entry.pass) - 1);

  if (existingIdx >= 0) {
    for (int i = existingIdx; i > 0; --i) {
      s.saved_wifi[i] = s.saved_wifi[i - 1];
    }
    s.saved_wifi[0] = entry;
  } else {
    const uint8_t newCount = (s.saved_wifi_count < kMaxSavedWifi)
                                 ? static_cast<uint8_t>(s.saved_wifi_count + 1)
                                 : static_cast<uint8_t>(kMaxSavedWifi);
    for (int i = static_cast<int>(newCount) - 1; i > 0; --i) {
      s.saved_wifi[i] = s.saved_wifi[i - 1];
    }
    s.saved_wifi[0] = entry;
    s.saved_wifi_count = newCount;
  }

  std::strncpy(s.wifi_ssid, s.saved_wifi[0].ssid, sizeof(s.wifi_ssid) - 1);
  s.wifi_ssid[sizeof(s.wifi_ssid) - 1] = '\0';
  std::strncpy(s.wifi_pass, s.saved_wifi[0].pass, sizeof(s.wifi_pass) - 1);
  s.wifi_pass[sizeof(s.wifi_pass) - 1] = '\0';
}

bool SettingsStore::removeSavedWifi(SystemSettings& s, const char* ssid) {
  if (ssid == nullptr || ssid[0] == '\0') return false;
  int found = -1;
  for (uint8_t i = 0; i < s.saved_wifi_count; ++i) {
    if (std::strcmp(s.saved_wifi[i].ssid, ssid) == 0) {
      found = static_cast<int>(i);
      break;
    }
  }
  if (found < 0) return false;

  for (int i = found; i + 1 < static_cast<int>(s.saved_wifi_count); ++i) {
    s.saved_wifi[i] = s.saved_wifi[i + 1];
  }
  --s.saved_wifi_count;
  s.saved_wifi[s.saved_wifi_count] = SavedWifi{};

  if (s.saved_wifi_count > 0) {
    std::strncpy(s.wifi_ssid, s.saved_wifi[0].ssid, sizeof(s.wifi_ssid) - 1);
    s.wifi_ssid[sizeof(s.wifi_ssid) - 1] = '\0';
    std::strncpy(s.wifi_pass, s.saved_wifi[0].pass, sizeof(s.wifi_pass) - 1);
    s.wifi_pass[sizeof(s.wifi_pass) - 1] = '\0';
  } else {
    s.wifi_ssid[0] = '\0';
    s.wifi_pass[0] = '\0';
  }
  return true;
}

const char* SettingsStore::findSavedWifiPass(const SystemSettings& s, const char* ssid) {
  if (ssid == nullptr || ssid[0] == '\0') return nullptr;
  for (uint8_t i = 0; i < s.saved_wifi_count; ++i) {
    if (std::strcmp(s.saved_wifi[i].ssid, ssid) == 0) {
      return s.saved_wifi[i].pass;
    }
  }
  return nullptr;
}

bool SettingsStore::connectBestSavedWifi(const SystemSettings& s, uint32_t timeoutMs,
                                         char* outConnectedSsid, size_t outSsidLen) {
  if (s.saved_wifi_count == 0) {
    return false;
  }

  int bestIdx = 0;
  if (s.saved_wifi_count > 1) {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true);
    delay(60);
    const int n = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/false);
    int32_t bestRssi = -999;
    for (int i = 0; i < n; ++i) {
      const String foundSsid = WiFi.SSID(i);
      const int32_t rssi = WiFi.RSSI(i);
      for (uint8_t j = 0; j < s.saved_wifi_count; ++j) {
        if (foundSsid == s.saved_wifi[j].ssid && rssi > bestRssi) {
          bestRssi = rssi;
          bestIdx  = static_cast<int>(j);
        }
      }
    }
    WiFi.scanDelete();
  }

  const SavedWifi& target = s.saved_wifi[bestIdx];
  Serial.printf("[wifi] Connecting to '%s'...\n", target.ssid);
  WiFi.mode(WIFI_STA);
  WiFi.begin(target.ssid, target.pass);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs) {
    delay(100);
  }
  if (WiFi.status() == WL_CONNECTED) {
    if (outConnectedSsid != nullptr && outSsidLen > 0) {
      std::strncpy(outConnectedSsid, target.ssid, outSsidLen - 1);
      outConnectedSsid[outSsidLen - 1] = '\0';
    }
    return true;
  }
  WiFi.disconnect(true);
  return false;
}

void ProfileStore::loadRoster(ProfileRoster& out) {
  out = ProfileRoster{};
  for (size_t i = 0; i < kMaxProfiles; ++i) {
    out.slots[i].id = static_cast<uint8_t>(i);
  }

  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, true)) {
    out.active_id = prefs.getUChar("prof_act", 0);
    for (size_t i = 0; i < kMaxProfiles; ++i) {
      char kUsed[12], kName[12];
      std::snprintf(kUsed, sizeof(kUsed), "prof_u%u", static_cast<unsigned>(i));
      std::snprintf(kName, sizeof(kName), "prof_n%u", static_cast<unsigned>(i));
      out.slots[i].used = prefs.getBool(kUsed, i == 0);
      prefs.getString(kName, out.slots[i].name, sizeof(out.slots[i].name));
    }
    prefs.end();
  }

  // Slot 0 is always present.
  out.slots[0].used = true;
  if (out.slots[0].name[0] == '\0') {
    std::snprintf(out.slots[0].name, sizeof(out.slots[0].name), "Default");
  }
  for (size_t i = 1; i < kMaxProfiles; ++i) {
    if (out.slots[i].used && out.slots[i].name[0] == '\0') {
      std::snprintf(out.slots[i].name, sizeof(out.slots[i].name), "User %u",
                    static_cast<unsigned>(i + 1));
    }
  }
  if (out.active_id >= kMaxProfiles || !out.slots[out.active_id].used) {
    out.active_id = 0;
  }
}

void ProfileStore::activeProfileName(uint8_t profileId, char* out, size_t outLen) {
  if (out == nullptr || outLen == 0) return;
  ProfileRoster r;
  loadRoster(r);
  const uint8_t idx = (profileId < kMaxProfiles && r.slots[profileId].used) ? profileId : 0;
  std::snprintf(out, outLen, "%s", r.slots[idx].name);
}

bool ProfileStore::switchProfile(uint8_t slotId, SystemSettings& settings) {
  ProfileRoster r;
  loadRoster(r);
  if (slotId >= kMaxProfiles || !r.slots[slotId].used) {
    return false;
  }
  r.active_id = slotId;
  saveRosterLocked(r);
  settings.active_profile_id = slotId;
  loadProfilePrefs(slotId, settings);
  Serial.printf("[profile] Switched to slot %u ('%s')\n",
                static_cast<unsigned>(slotId), r.slots[slotId].name);
  return true;
}

bool ProfileStore::createProfile(const char* name, uint8_t& outSlotId) {
  ProfileRoster r;
  loadRoster(r);
  for (size_t i = 1; i < kMaxProfiles; ++i) {
    if (!r.slots[i].used) {
      r.slots[i].used = true;
      if (name != nullptr && name[0] != '\0') {
        std::strncpy(r.slots[i].name, name, sizeof(r.slots[i].name) - 1);
        r.slots[i].name[sizeof(r.slots[i].name) - 1] = '\0';
      } else {
        std::snprintf(r.slots[i].name, sizeof(r.slots[i].name), "User %u",
                      static_cast<unsigned>(i + 1));
      }
      saveRosterLocked(r);

      // Seed fresh default preferences in pb_u<i>.
      SystemSettings fresh{};
      fresh.active_profile_id = static_cast<uint8_t>(i);
      saveProfilePrefs(fresh);

      outSlotId = static_cast<uint8_t>(i);
      Serial.printf("[profile] Created slot %u ('%s')\n",
                    static_cast<unsigned>(i), r.slots[i].name);
      return true;
    }
  }
  return false;
}

bool ProfileStore::renameProfile(uint8_t slotId, const char* name) {
  if (slotId >= kMaxProfiles || name == nullptr || name[0] == '\0') {
    return false;
  }
  ProfileRoster r;
  loadRoster(r);
  if (!r.slots[slotId].used) {
    return false;
  }
  std::strncpy(r.slots[slotId].name, name, sizeof(r.slots[slotId].name) - 1);
  r.slots[slotId].name[sizeof(r.slots[slotId].name) - 1] = '\0';
  saveRosterLocked(r);
  Serial.printf("[profile] Renamed slot %u -> '%s'\n",
                static_cast<unsigned>(slotId), r.slots[slotId].name);
  return true;
}

bool ProfileStore::deleteProfile(uint8_t slotId, SystemSettings& settings) {
  if (slotId == 0 || slotId >= kMaxProfiles) {
    return false;  // Slot 0 cannot be deleted
  }
  ProfileRoster r;
  loadRoster(r);
  if (!r.slots[slotId].used) {
    return false;
  }
  r.slots[slotId].used    = false;
  r.slots[slotId].name[0] = '\0';
  if (r.active_id == slotId) {
    r.active_id = 0;
  }
  saveRosterLocked(r);

  // Clear deleted profile's NVS namespace.
  char ns[8];
  profileNamespace(slotId, ns);
  Preferences up;
  if (up.begin(ns, false)) {
    up.clear();
    up.end();
  }

  if (settings.active_profile_id == slotId) {
    settings.active_profile_id = 0;
    loadProfilePrefs(0, settings);
  }
  Serial.printf("[profile] Deleted slot %u\n", static_cast<unsigned>(slotId));
  return true;
}

void ProfileStore::mapAppDataPath(uint8_t profileId, const char* path, char* out, size_t outLen) {
  if (out == nullptr || outLen == 0) return;
  if (path == nullptr) {
    out[0] = '\0';
    return;
  }
  if (profileId > 0 &&
      (std::strcmp(path, "/data") == 0 || std::strncmp(path, "/data/", 6) == 0)) {
    std::snprintf(out, outLen, "/profiles/u%u%s", static_cast<unsigned>(profileId), path);
  } else {
    std::snprintf(out, outLen, "%s", path);
  }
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
