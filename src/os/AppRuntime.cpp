#include "AppRuntime.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <MD5Builder.h>
#include <SD.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <MinizConfig.h>

#include "ImageRenderer.h"
#include "PowerMenu.h"
#include "SleepScreen.h"
#include "ZipArchive.h"
#include "esp_elf.h"

struct PbFileHandle {
  File file;
};

struct PbDirHandle {
  File dir;
};

struct PbZipHandle {
  pocketbuddy::ZipArchive zip;
};

namespace {

using namespace pocketbuddy;

BoardHal*             g_board       = nullptr;
const SystemSettings* g_settings    = nullptr;
TtfFontEngine*        g_font_engine = nullptr;
PbHostApi             g_host_api    = {};
PbUiApi               g_ui_api      = {};
PbZipApi              g_zip_api     = {};
PbNetApi              g_net_api     = {};
PbSleepCallback       g_sleep_cb    = nullptr;
void*                 g_sleep_ctx   = nullptr;
uint32_t              g_app_idle_ms = 0;
bool                  g_app_locked_rotation = false;

uint16_t toGfxColor(PbColor c) {
  return (c == PB_COLOR_BLACK) ? kColorBlack : kColorWhite;
}

PbEvent toPbEvent(LogicalEvent ev) {
  switch (ev) {
    case LogicalEvent::Up:         return PB_EVENT_UP;
    case LogicalEvent::Down:       return PB_EVENT_DOWN;
    case LogicalEvent::Confirm:    return PB_EVENT_CONFIRM;
    case LogicalEvent::Back:       return PB_EVENT_BACK;
    case LogicalEvent::PowerSleep: return PB_EVENT_POWER_SLEEP;
    case LogicalEvent::PowerOff:   return PB_EVENT_POWER_OFF;
    case LogicalEvent::None:
    default:                       return PB_EVENT_NONE;
  }
}

void triggerAppSleep() {
  if (g_board == nullptr || g_settings == nullptr) {
    return;
  }
  BootGuard::markAppHealthy();
  if (g_sleep_cb != nullptr) {
    g_sleep_cb(g_sleep_ctx);
  }
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
  drawSleepWallpaper(*g_board, g_settings->sleep_wallpaper,
                     nullptr, g_settings->sleep_wallpaper_file);
  g_board->refresh(true);
  Serial.println("[runtime] Entering deep sleep (auto-resume enabled)");
  Serial.flush();
  g_board->enterDeepSleep();
}

void triggerAppPowerOff() {
  if (g_board == nullptr) {
    return;
  }
  BootGuard::clearLastApp();
  if (g_sleep_cb != nullptr) {
    g_sleep_cb(g_sleep_ctx);
  }
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
  drawSleepWallpaper(*g_board, SleepWallpaperStyle::Minimal, "Powered Off - Hold OK to boot");
  g_board->refresh(true);
  Serial.println("[runtime] Powering off");
  Serial.flush();
  g_board->powerOff();
}

void triggerAppRestart() {
  if (g_board == nullptr) {
    return;
  }
  BootGuard::clearLastApp();
  if (g_sleep_cb != nullptr) {
    g_sleep_cb(g_sleep_ctx);
  }
  drawSleepWallpaper(*g_board, SleepWallpaperStyle::Minimal, "Restarting...");
  g_board->refresh(true);
  Serial.println("[runtime] Restarting");
  Serial.flush();
  delay(200);
  ESP.restart();
}

// --- HostApi C trampoline implementations ---

void api_clear(PbColor color) {
  if (g_board != nullptr) {
    g_board->gfx().fillScreen(toGfxColor(color));
  }
}

void api_draw_pixel(int16_t x, int16_t y, PbColor color) {
  if (g_board != nullptr) {
    g_board->gfx().drawPixel(x, y, toGfxColor(color));
  }
}

void api_draw_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1, PbColor color) {
  if (g_board != nullptr) {
    g_board->gfx().drawLine(x0, y0, x1, y1, toGfxColor(color));
  }
}

void api_draw_rect(int16_t x, int16_t y, int16_t w, int16_t h, PbColor color) {
  if (g_board != nullptr) {
    g_board->gfx().drawRect(x, y, w, h, toGfxColor(color));
  }
}

void api_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, PbColor color) {
  if (g_board != nullptr) {
    g_board->gfx().fillRect(x, y, w, h, toGfxColor(color));
  }
}

void api_draw_text(int16_t x, int16_t y, const char* text, uint8_t size, PbColor color) {
  if (g_board == nullptr || text == nullptr) {
    return;
  }
  Adafruit_GFX& gfx = g_board->gfx();
  gfx.setTextWrap(false);
  gfx.setTextSize(size == 0 ? 1 : size);
  gfx.setTextColor(toGfxColor(color));
  gfx.setCursor(x, y);
  gfx.print(text);
}

PbTextBounds api_measure_text(const char* text, uint8_t size) {
  PbTextBounds b{0, 0};
  if (g_board == nullptr || text == nullptr) {
    return b;
  }
  Adafruit_GFX& gfx = g_board->gfx();
  gfx.setTextSize(size == 0 ? 1 : size);
  int16_t x1 = 0, y1 = 0;
  gfx.getTextBounds(text, 0, 0, &x1, &y1, &b.width, &b.height);
  return b;
}

void api_refresh(bool force_full) {
  if (g_board != nullptr) {
    g_board->refresh(force_full);
  }
}

void checkSerialTransferExit() {
  static char s_buf[32];
  static size_t s_len = 0;
  while (Serial.available() > 0) {
    const int ch = Serial.read();
    if (ch < 0) break;
    if (ch == '\r' || ch == '\n') {
      s_buf[s_len] = '\0';
      if (std::strncmp(s_buf, "PB_XFER", 7) == 0) {
        s_len = 0;
        Serial.println("[runtime] PB_XFER received in app -> returning to Launcher");
        Serial.flush();
        if (g_sleep_cb != nullptr) {
          g_sleep_cb(g_sleep_ctx);
        }
        BootGuard::clearLastApp();
        if (g_board != nullptr) {
          g_board->buzzerStop();
          g_board->setImuEnabled(false);
        }
        if (WiFi.getMode() != WIFI_OFF) {
          WiFi.disconnect(true);
          WiFi.mode(WIFI_OFF);
        }
        delay(20);
        ESP.restart();
      }
      s_len = 0;
    } else if (s_len + 1 < sizeof(s_buf)) {
      s_buf[s_len++] = static_cast<char>(ch);
    }
  }
}

PbEvent api_poll_event(void) {
  if (g_board == nullptr) {
    return PB_EVENT_NONE;
  }
  checkSerialTransferExit();
  if (!g_app_locked_rotation && g_settings != nullptr &&
      g_settings->rotation_mode == RotationMode::Auto) {
    if (g_board->updateAutoRotation(true)) {
      g_host_api.screen_width  = g_board->screenWidth();
      g_host_api.screen_height = g_board->screenHeight();
      g_board->setPowerSaving(false);
      g_app_idle_ms = millis();
      return PB_EVENT_ROTATED;
    }
  }
  const LogicalEvent ev = g_board->pollEvent();
  if (ev != LogicalEvent::None) {
    g_app_idle_ms = millis();
    if (ev == LogicalEvent::PowerSleep && g_settings != nullptr) {
      const PowerMenuResult res = showPowerMenu(*g_board, *g_settings, true);
      g_app_idle_ms = millis();
      if (res.action == PowerAction::GoToLauncher) {
        if (g_sleep_cb != nullptr) {
          g_sleep_cb(g_sleep_ctx);
        }
        BootGuard::clearLastApp();
        if (g_board != nullptr) {
          g_board->buzzerStop();
          g_board->setImuEnabled(false);
        }
        drawSleepWallpaper(*g_board, SleepWallpaperStyle::Minimal, "Returning to Launcher...");
        g_board->refresh(true);
        delay(150);
        ESP.restart();
      } else if (res.action == PowerAction::Sleep) {
        triggerAppSleep();
      } else if (res.action == PowerAction::PowerOff) {
        triggerAppPowerOff();
      } else if (res.action == PowerAction::Restart) {
        triggerAppRestart();
      } else if (res.action == PowerAction::SwitchProfile) {
        if (g_sleep_cb != nullptr) {
          g_sleep_cb(g_sleep_ctx);
        }
        SystemSettings tmp = *g_settings;
        ProfileStore::switchProfile(res.profile_id, tmp);
        BootGuard::clearLastApp();
        if (g_board != nullptr) {
          g_board->buzzerStop();
          g_board->setImuEnabled(false);
        }
        drawSleepWallpaper(*g_board, SleepWallpaperStyle::Minimal, "Switching profile...");
        g_board->refresh(true);
        delay(200);
        ESP.restart();
      }
      return PB_EVENT_NONE;
    } else if (ev == LogicalEvent::PowerOff) {
      triggerAppPowerOff();
    }
  }
  return toPbEvent(ev);
}

bool api_poll_touch(PbTouchEvent* out) {
  if (out == nullptr || g_board == nullptr) {
    return false;
  }
  TouchEvent ev{};
  if (!g_board->pollTouch(ev)) {
    out->gesture = PB_TOUCH_NONE;
    return false;
  }
  g_app_idle_ms = millis();
  out->gesture  = static_cast<PbTouchGesture>(ev.gesture);
  out->x        = ev.x;
  out->y        = ev.y;
  out->start_x  = ev.start_x;
  out->start_y  = ev.start_y;
  return true;
}

int64_t api_get_unix_time(void) {
  if (!SettingsStore::isClockValid()) {
    return 0;
  }
  return static_cast<int64_t>(time(nullptr));
}

bool api_get_local_time(PbDateTime* out) {
  if (out == nullptr) {
    return false;
  }
  std::memset(out, 0, sizeof(*out));
  if (g_settings != nullptr) {
    out->tz_offset_min = g_settings->tz_offset_min;
    out->use_24h       = g_settings->use_24h_clock;
  }
  if (!SettingsStore::isClockValid()) {
    out->valid = false;
    return false;
  }
  const time_t now = time(nullptr);
  struct tm t{};
  localtime_r(&now, &t);
  out->year    = static_cast<uint16_t>(t.tm_year + 1900);
  out->month   = static_cast<uint8_t>(t.tm_mon + 1);
  out->day     = static_cast<uint8_t>(t.tm_mday);
  out->hour    = static_cast<uint8_t>(t.tm_hour);
  out->minute  = static_cast<uint8_t>(t.tm_min);
  out->second  = static_cast<uint8_t>(t.tm_sec);
  out->weekday = static_cast<uint8_t>(t.tm_wday);
  out->valid   = true;
  return true;
}

PbEvent api_wait_event(uint32_t timeout_ms) {
  if (g_board == nullptr) {
    return PB_EVENT_NONE;
  }
  // Reaching the event loop proves the app initialised without crashing.
  BootGuard::markAppHealthy();

  const uint32_t start = millis();
  while (true) {
    const PbEvent ev = api_poll_event();
    if (ev != PB_EVENT_NONE) {
      g_board->setPowerSaving(false);
      return ev;
    }

    // Wake immediately when GT911 TOUCH_INT fires so mini-apps service touch in <1ms.
    if (g_board->hasPendingTouchActivity()) {
      g_board->setPowerSaving(false);
      g_app_idle_ms = millis();
      return PB_EVENT_NONE;
    }

    // Enforce Base OS idle screen timeout while waiting.
    if (g_settings != nullptr && g_settings->sleep_timeout_sec > 0) {
      const uint32_t timeoutLimit = static_cast<uint32_t>(g_settings->sleep_timeout_sec) * 1000u;
      if ((millis() - g_app_idle_ms) >= timeoutLimit) {
        g_board->setPowerSaving(false);
        triggerAppSleep();
      }
    }

    const uint32_t now = millis();
    const uint32_t elapsed = now - start;
    if (timeout_ms > 0 && elapsed >= timeout_ms) {
      return PB_EVENT_NONE;
    }

    const bool touchDown = g_board->isTouchPressed();
    if (touchDown) {
      g_app_idle_ms = now;
    }

    // Drop CPU to low-power frequency when idle (Wi-Fi off, no finger down) while
    // keeping TOUCH_INT and button ISRs live for sub-millisecond wakeup.
    const bool idle = !touchDown && ((now - g_app_idle_ms) >= 300u);
    g_board->setPowerSaving(idle && WiFi.getMode() == WIFI_OFF);

    uint32_t waitSlice = Serial ? 50u : 250u;
    if (!g_app_locked_rotation && g_settings != nullptr &&
        g_settings->rotation_mode == RotationMode::Auto && waitSlice > 200u) {
      waitSlice = 200u;
    }
    if (touchDown && waitSlice > 10u) {
      waitSlice = 10u;
    }
    if (timeout_ms > 0 && (timeout_ms - elapsed) < waitSlice) {
      waitSlice = timeout_ms - elapsed;
    }
    g_board->waitForActivity(waitSlice);

    // If a touch edge arrived or a finger is held down (for long-press timing),
    // return immediately so the mini-app's loop calls poll_touch().
    if (g_board->hasPendingTouchActivity() || touchDown) {
      g_board->setPowerSaving(false);
      g_app_idle_ms = millis();
      return PB_EVENT_NONE;
    }
  }
}

uint32_t api_millis(void) {
  return millis();
}

void api_delay_ms(uint32_t ms) {
  delay(ms);
}

void ensureParentDirsRuntime(const char* fullPath) {
  if (fullPath == nullptr || fullPath[0] != '/') return;
  char tmp[160];
  std::strncpy(tmp, fullPath, sizeof(tmp) - 1);
  tmp[sizeof(tmp) - 1] = '\0';
  for (char* p = tmp + 1; *p != '\0'; ++p) {
    if (*p == '/') {
      *p = '\0';
      if (!SD.exists(tmp)) {
        SD.mkdir(tmp);
      }
      *p = '/';
    }
  }
}

PbFileHandle* api_file_open(const char* path, const char* mode) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr || mode == nullptr) {
    return nullptr;
  }
  char mapped[160];
  ProfileStore::mapAppDataPath(g_settings ? g_settings->active_profile_id : 0,
                               path, mapped, sizeof(mapped));
  g_board->prepareSdSpi();
  const char* sdMode = FILE_READ;
  if (mode[0] == 'w') {
    sdMode = FILE_WRITE;
    ensureParentDirsRuntime(mapped);
  } else if (mode[0] == 'a') {
    sdMode = FILE_APPEND;
    ensureParentDirsRuntime(mapped);
  }

  File f = SD.open(mapped, sdMode);
  if (!f) {
    return nullptr;
  }
  auto* handle = new PbFileHandle{std::move(f)};
  return handle;
}

size_t api_file_read(PbFileHandle* f, void* dst, size_t len) {
  if (g_board == nullptr || f == nullptr || dst == nullptr || len == 0) {
    return 0;
  }
  g_board->prepareSdSpi();
  return f->file.read(static_cast<uint8_t*>(dst), len);
}

size_t api_file_write(PbFileHandle* f, const void* src, size_t len) {
  if (g_board == nullptr || f == nullptr || src == nullptr || len == 0) {
    return 0;
  }
  g_board->prepareSdSpi();
  return f->file.write(static_cast<const uint8_t*>(src), len);
}

bool api_file_seek(PbFileHandle* f, size_t offset) {
  if (g_board == nullptr || f == nullptr) {
    return false;
  }
  g_board->prepareSdSpi();
  return f->file.seek(offset);
}

size_t api_file_size(PbFileHandle* f) {
  if (f == nullptr) {
    return 0;
  }
  return static_cast<size_t>(f->file.size());
}

void api_file_close(PbFileHandle* f) {
  if (f != nullptr) {
    f->file.close();
    delete f;
  }
}

bool api_file_exists(const char* path) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr) {
    return false;
  }
  char mapped[160];
  ProfileStore::mapAppDataPath(g_settings ? g_settings->active_profile_id : 0,
                               path, mapped, sizeof(mapped));
  g_board->prepareSdSpi();
  return SD.exists(mapped);
}

bool api_mkdir(const char* path) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr) {
    return false;
  }
  char mapped[160];
  ProfileStore::mapAppDataPath(g_settings ? g_settings->active_profile_id : 0,
                               path, mapped, sizeof(mapped));
  g_board->prepareSdSpi();
  ensureParentDirsRuntime(mapped);
  return SD.exists(mapped) ? true : SD.mkdir(mapped);
}

size_t api_inflate_raw(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap) {
  if (src == nullptr || dst == nullptr || src_len == 0 || dst_cap == 0) {
    return 0;
  }
  auto* decomp = static_cast<tinfl_decompressor*>(
      heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (decomp == nullptr) {
    return 0;
  }
  tinfl_init(decomp);
  size_t inBytes  = src_len;
  size_t outBytes = dst_cap;
  const tinfl_status st = tinfl_decompress(
      decomp, src, &inBytes, dst, dst, &outBytes,
      TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | TINFL_FLAG_HAS_MORE_INPUT);
  heap_caps_free(decomp);
  if (st == TINFL_STATUS_DONE || st == TINFL_STATUS_NEEDS_MORE_INPUT ||
      st == TINFL_STATUS_HAS_MORE_OUTPUT) {
    return outBytes;
  }
  return 0;
}

bool api_imu_set_enabled(bool enabled) {
  return (g_board != nullptr) ? g_board->setImuEnabled(enabled) : false;
}

bool api_imu_read(PbImuSample* out) {
  if (out == nullptr || g_board == nullptr) {
    if (out != nullptr) {
      std::memset(out, 0, sizeof(*out));
    }
    return false;
  }
  ImuSample sample{};
  if (!g_board->readImu(sample)) {
    std::memset(out, 0, sizeof(*out));
    return false;
  }
  out->ax    = sample.ax;
  out->ay    = sample.ay;
  out->az    = sample.az;
  out->gx    = sample.gx;
  out->gy    = sample.gy;
  out->gz    = sample.gz;
  out->valid = sample.valid;
  return true;
}

void api_buzzer_tone(uint32_t freq_hz, uint32_t duration_ms, uint8_t volume_pct) {
  if (g_board != nullptr) {
    g_board->buzzerTone(freq_hz, duration_ms, volume_pct);
  }
}

void api_buzzer_stop(void) {
  if (g_board != nullptr) {
    g_board->buzzerStop();
  }
}

uint8_t api_get_rotation(void) {
  return (g_board != nullptr) ? g_board->rotation() : 0;
}

void api_set_rotation(uint8_t rot) {
  if (g_board == nullptr) {
    return;
  }
  g_app_locked_rotation = true;
  g_board->setRotation(rot);
  g_host_api.screen_width  = g_board->screenWidth();
  g_host_api.screen_height = g_board->screenHeight();
}

bool api_file_remove(const char* path) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr || path[0] != '/') {
    return false;
  }
  if (std::strstr(path, "..") != nullptr) {
    return false;
  }
  char mapped[160];
  ProfileStore::mapAppDataPath(g_settings ? g_settings->active_profile_id : 0,
                               path, mapped, sizeof(mapped));
  g_board->prepareSdSpi();
  if (!SD.exists(mapped)) {
    return false;
  }
  return SD.remove(mapped);
}

void* api_psram_alloc(size_t bytes) {
  void* ptr = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ptr == nullptr) {
    ptr = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
  }
  return ptr;
}

void api_psram_free(void* ptr) {
  if (ptr != nullptr) {
    heap_caps_free(ptr);
  }
}

PbBattery api_read_battery(void) {
  PbBattery out{-1, 0, 0, false, false};
  if (g_board == nullptr) {
    return out;
  }
  const BatteryInfo b = g_board->readBattery();
  out.percent    = b.percent;
  out.voltage_mv = b.voltage_mv;
  out.current_ma = b.current_ma;
  out.charging   = b.charging;
  out.valid      = b.valid;
  return out;
}

PbTempHumidity api_read_temp_humidity(void) {
  PbTempHumidity out{0.0f, 0.0f, false};
  if (g_board == nullptr) {
    return out;
  }
  const TempHumidityInfo th = g_board->readTempHumidity();
  out.temperature_c = th.temperature_c;
  out.humidity_rh   = th.humidity_rh;
  out.valid         = th.valid;
  return out;
}

void api_set_sleep_callback(PbSleepCallback cb, void* user_ctx) {
  g_sleep_cb  = cb;
  g_sleep_ctx = user_ctx;
}

void api_request_sleep(void) {
  triggerAppSleep();
}

void api_log(const char* tag, const char* msg) {
  Serial.printf("[%s] %s\n", tag ? tag : "app", msg ? msg : "");
}

// --- HostApi v2: Directory iteration ---

PbDirHandle* api_dir_open(const char* path) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr) {
    return nullptr;
  }
  char mapped[160];
  ProfileStore::mapAppDataPath(g_settings ? g_settings->active_profile_id : 0,
                               path, mapped, sizeof(mapped));
  g_board->prepareSdSpi();
  File d = SD.open(mapped);
  if (!d || !d.isDirectory()) {
    if (d) d.close();
    return nullptr;
  }
  return new PbDirHandle{std::move(d)};
}

bool api_dir_next(PbDirHandle* dir, PbDirEntry* out) {
  if (g_board == nullptr || dir == nullptr || out == nullptr) {
    return false;
  }
  g_board->prepareSdSpi();
  while (true) {
    File entry = dir->dir.openNextFile();
    if (!entry) return false;
    const char* rawName = entry.name();
    const char* slash   = (rawName != nullptr) ? std::strrchr(rawName, '/') : nullptr;
    const char* base    = (slash != nullptr) ? (slash + 1) : rawName;
    const bool isDir    = entry.isDirectory();
    const uint32_t sz   = static_cast<uint32_t>(entry.size());
    entry.close();

    if (base == nullptr || base[0] == '\0' || base[0] == '.') {
      continue;
    }
    std::memset(out, 0, sizeof(*out));
    std::strncpy(out->name, base, sizeof(out->name) - 1);
    out->size_bytes = sz;
    out->is_dir     = isDir;
    return true;
  }
}

void api_dir_close(PbDirHandle* dir) {
  if (dir != nullptr) {
    dir->dir.close();
    delete dir;
  }
}

// --- HostApi v2: PbZipApi ---

PbZipHandle* api_zip_open(const char* sd_path) {
  if (g_board == nullptr || sd_path == nullptr) return nullptr;
  auto* h = new PbZipHandle();
  if (!h->zip.open(*g_board, sd_path)) {
    delete h;
    return nullptr;
  }
  return h;
}

void api_zip_close(PbZipHandle* zip) {
  if (zip != nullptr) {
    zip->zip.close();
    delete zip;
  }
}

size_t api_zip_entry_count(PbZipHandle* zip) {
  return (zip != nullptr) ? zip->zip.entryCount() : 0;
}

const char* api_zip_entry_name(PbZipHandle* zip, size_t idx) {
  if (zip == nullptr || idx >= zip->zip.entryCount()) return nullptr;
  return zip->zip.entry(idx).name;
}

int api_zip_find_entry(PbZipHandle* zip, const char* name) {
  if (zip == nullptr || name == nullptr) return -1;
  return zip->zip.findEntry(name);
}

bool api_zip_extract_to_mem(PbZipHandle* zip, size_t idx, uint8_t** out_buf, size_t* out_len) {
  if (zip == nullptr) return false;
  return zip->zip.extractToMemory(idx, out_buf, out_len);
}

uint32_t api_zip_entry_size(PbZipHandle* zip, size_t idx) {
  if (zip == nullptr || idx >= zip->zip.entryCount()) return 0;
  return zip->zip.entry(idx).uncompressed_size;
}

// --- HostApi v2: PbUiApi (TTF typography, dithered images & chrome) ---

void api_ui_draw_text_px(int16_t x, int16_t y, const char* utf8, uint16_t px_height, PbColor color) {
  if (g_board == nullptr || g_font_engine == nullptr) return;
  g_font_engine->drawText(g_board->gfx(), x, y, utf8, px_height, toGfxColor(color));
}

uint16_t api_ui_measure_text_px(const char* utf8, uint16_t px_height) {
  if (g_font_engine == nullptr) return 0;
  return g_font_engine->measureText(utf8, px_height);
}

uint16_t api_ui_line_height_px(uint16_t px_height) {
  if (g_font_engine == nullptr) return px_height + 4;
  return g_font_engine->lineHeight(px_height);
}

void api_ui_get_viewport(PbViewport* out) {
  if (out == nullptr) return;
  std::memset(out, 0, sizeof(*out));
  if (g_board == nullptr) return;
  const int16_t w = static_cast<int16_t>(g_board->screenWidth());
  const int16_t h = static_cast<int16_t>(g_board->screenHeight());
  const bool land = (w > h);
  const uint8_t dsz = (g_settings != nullptr && g_settings->display_size_preset >= 1 &&
                       g_settings->display_size_preset <= 3)
                          ? g_settings->display_size_preset
                          : 2u;
  const uint8_t fsz = (g_settings != nullptr && g_settings->font_size_preset >= 1 &&
                       g_settings->font_size_preset <= 3)
                          ? g_settings->font_size_preset
                          : 2u;
  int16_t margin = (w >= 640 && h >= 640) ? 24 : 16;
  if (dsz == 1u) margin = (margin > 12) ? static_cast<int16_t>(margin - 4) : margin;
  else if (dsz == 3u) margin = static_cast<int16_t>(margin + 4);
  const int16_t gap = (dsz == 1u) ? 6 : ((dsz == 3u) ? 14 : 10);
  const int16_t header_h = (dsz == 3u) ? 54 : 48;
  const int16_t footer_h = land ? ((dsz == 3u) ? 44 : 40) : 68;
  const int16_t content_y = static_cast<int16_t>(header_h + 10);
  int16_t content_h = static_cast<int16_t>(h - content_y - footer_h - 10);
  if (content_h < 0) content_h = 0;
  // Base row height scales with Display Size, and grows if Font Size needs more height.
  int16_t row_h = (dsz == 1u) ? 38 : ((dsz == 3u) ? 56 : 46);
  const int16_t min_for_font = (fsz == 3u) ? 48 : ((fsz == 2u) ? 38 : 30);
  if (row_h < min_for_font) row_h = min_for_font;
  out->width        = w;
  out->height       = h;
  out->content_x    = margin;
  out->content_y    = content_y;
  out->content_w    = static_cast<int16_t>(w - margin * 2);
  out->content_h    = content_h;
  out->header_h     = header_h;
  out->footer_h     = footer_h;
  out->margin       = margin;
  out->gap          = gap;
  out->row_h        = row_h;
  out->rotation     = g_board->rotation();
  out->is_landscape = land;
  out->display_size = dsz;
  out->font_size    = fsz;
}

PbRect api_ui_layout_span(int16_t y, int16_t h, uint8_t cols, uint8_t col_idx, uint8_t col_span) {
  PbViewport vp{};
  api_ui_get_viewport(&vp);
  if (cols == 0) cols = 1;
  if (col_span == 0) col_span = 1;
  if (col_idx >= cols) col_idx = static_cast<uint8_t>(cols - 1);
  if (static_cast<uint16_t>(col_idx) + col_span > cols) {
    col_span = static_cast<uint8_t>(cols - col_idx);
  }
  const int16_t total_gap = static_cast<int16_t>((cols - 1) * vp.gap);
  const int16_t unit_w = static_cast<int16_t>((vp.content_w - total_gap) / cols);
  PbRect r{};
  r.x = static_cast<int16_t>(vp.content_x + col_idx * (unit_w + vp.gap));
  r.y = y;
  r.w = static_cast<int16_t>(unit_w * col_span + (col_span - 1) * vp.gap);
  r.h = h;
  return r;
}

PbRect api_ui_layout_grid_cell(int16_t area_y, int16_t area_h, uint8_t cols, uint8_t rows, uint8_t idx) {
  PbViewport vp{};
  api_ui_get_viewport(&vp);
  if (cols == 0) cols = 1;
  if (rows == 0) rows = 1;
  const uint8_t col = static_cast<uint8_t>(idx % cols);
  const uint8_t row = static_cast<uint8_t>(idx / cols);
  const int16_t total_gx = static_cast<int16_t>((cols - 1) * vp.gap);
  const int16_t total_gy = static_cast<int16_t>((rows - 1) * vp.gap);
  const int16_t cw = static_cast<int16_t>((vp.content_w - total_gx) / cols);
  const int16_t ch = static_cast<int16_t>((area_h - total_gy) / rows);
  PbRect r{};
  r.x = static_cast<int16_t>(vp.content_x + col * (cw + vp.gap));
  r.y = static_cast<int16_t>(area_y + row * (ch + vp.gap));
  r.w = cw;
  r.h = ch;
  return r;
}

size_t api_ui_rows_per_page(int16_t start_y, int16_t row_h, int16_t reserve_bottom) {
  PbViewport vp{};
  api_ui_get_viewport(&vp);
  if (row_h <= 0) row_h = vp.row_h;
  const int16_t bot = static_cast<int16_t>(vp.content_y + vp.content_h - reserve_bottom);
  const int16_t avail = static_cast<int16_t>(bot - start_y + vp.gap);
  const int16_t step = static_cast<int16_t>(row_h + vp.gap);
  if (avail <= step || step <= 0) return 1u;
  return static_cast<size_t>(avail / step);
}

void api_ui_draw_scrollbar(int16_t top_y, int16_t bot_y, size_t total, size_t start, size_t visible) {
  if (g_board == nullptr || total <= visible || visible == 0 || bot_y <= top_y + 12) return;
  Adafruit_GFX& gfx = g_board->gfx();
  const int16_t track_x = static_cast<int16_t>(g_board->screenWidth()) - 8;
  const int16_t track_h = static_cast<int16_t>(bot_y - top_y);
  gfx.drawRect(track_x, top_y, 4, track_h, kColorBlack);
  int16_t thumb_h = static_cast<int16_t>((static_cast<int32_t>(track_h) * static_cast<int32_t>(visible)) /
                                         static_cast<int32_t>(total));
  if (thumb_h < 18) thumb_h = 18;
  if (thumb_h > track_h) thumb_h = track_h;
  const size_t max_start = total - visible;
  const int16_t thumb_y = static_cast<int16_t>(
      top_y + (static_cast<int32_t>(track_h - thumb_h) * static_cast<int32_t>(start)) /
                  static_cast<int32_t>(max_start > 0 ? max_start : 1));
  gfx.fillRect(track_x, thumb_y, 4, thumb_h, kColorBlack);
}

void api_ui_show_loading(const char* title, const char* subtitle) {
  if (g_board == nullptr) return;
  Adafruit_GFX& gfx = g_board->gfx();
  const int16_t w = static_cast<int16_t>(g_board->screenWidth());
  const int16_t h = static_cast<int16_t>(g_board->screenHeight());
  const int16_t boxW = (w >= 400) ? 320 : static_cast<int16_t>(w - 64);
  const bool hasSub = (subtitle != nullptr && subtitle[0] != '\0');
  const int16_t boxH = hasSub ? 98 : 74;
  const int16_t bx = static_cast<int16_t>((w - boxW) / 2);
  const int16_t by = static_cast<int16_t>((h - boxH) / 2);

  gfx.fillRect(bx + 4, by + 4, boxW, boxH, kColorBlack);
  gfx.fillRect(bx, by, boxW, boxH, kColorWhite);
  gfx.drawRect(bx, by, boxW, boxH, kColorBlack);
  gfx.drawRect(bx + 2, by + 2, boxW - 4, boxH - 4, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextWrap(false);

  auto drawCenteredClip = [&](const char* txt, uint8_t sz, int16_t ty) {
    if (txt == nullptr || txt[0] == '\0') return;
    char buf[48];
    std::strncpy(buf, txt, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    gfx.setTextSize(sz);
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    const int16_t maxW = static_cast<int16_t>(boxW - 24);
    gfx.getTextBounds(buf, 0, 0, &x1, &y1, &tw, &th);
    while (static_cast<int16_t>(tw) > maxW && std::strlen(buf) > 4) {
      const size_t n = std::strlen(buf);
      buf[n - 1] = '\0';
      buf[n - 2] = '.';
      buf[n - 3] = '.';
      gfx.getTextBounds(buf, 0, 0, &x1, &y1, &tw, &th);
    }
    gfx.setCursor(bx + (boxW - static_cast<int16_t>(tw)) / 2, ty);
    gfx.print(buf);
  };

  drawCenteredClip(title ? title : "Loading...", 3, static_cast<int16_t>(by + (hasSub ? 20 : 25)));
  if (hasSub) {
    drawCenteredClip(subtitle, 2, static_cast<int16_t>(by + 58));
  }
  g_board->refresh(false);
}

bool api_ui_set_font(const char* ttf_path) {
  if (g_board == nullptr || g_font_engine == nullptr) return false;
  if (ttf_path == nullptr || ttf_path[0] == '\0') {
    g_font_engine->unload();
    return true;
  }
  return g_font_engine->loadFromSd(*g_board, ttf_path);
}

bool api_ui_probe_image_mem(const uint8_t* data, size_t len, uint16_t* out_w, uint16_t* out_h) {
  return ImageRenderer::probe(data, len, out_w, out_h);
}

bool api_ui_draw_image_mem(int16_t x, int16_t y, uint16_t max_w, uint16_t max_h,
                           const uint8_t* data, size_t len,
                           uint16_t* out_drawn_w, uint16_t* out_drawn_h) {
  if (g_board == nullptr) return false;
  return ImageRenderer::draw(g_board->gfx(), x, y, max_w, max_h, data, len, out_drawn_w, out_drawn_h);
}

void api_ui_draw_header(const char* title, const char* right_text) {
  if (g_board == nullptr) return;
  Adafruit_GFX& gfx = g_board->gfx();
  const int16_t w = static_cast<int16_t>(g_board->screenWidth());
  gfx.fillRect(0, 0, w, 48, kColorBlack);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setTextColor(kColorWhite);
  if (title != nullptr) {
    gfx.setCursor(16, 16);
    gfx.print(title);
  }
  if (right_text != nullptr && right_text[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right_text, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(w - static_cast<int16_t>(tw) - 16, 16);
    gfx.print(right_text);
  }
  gfx.setTextColor(kColorBlack);
}

void api_ui_draw_footer(const char* line1, const char* line2) {
  if (g_board == nullptr) return;
  Adafruit_GFX& gfx = g_board->gfx();
  const int16_t w = static_cast<int16_t>(g_board->screenWidth());
  const int16_t h = static_cast<int16_t>(g_board->screenHeight());
  const bool land = (w > h);
  const bool has2 = (line2 != nullptr && line2[0] != '\0');
  const int16_t fh = (has2 && !land) ? 68 : 40;
  const int16_t y = h - fh;
  gfx.fillRect(0, y - 2, w, fh + 2, kColorWhite);
  gfx.drawFastHLine(16, y, w - 32, kColorBlack);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setTextColor(kColorBlack);
  if (land && has2) {
    char combined[120];
    std::snprintf(combined, sizeof(combined), "%s  |  %s", line1 ? line1 : "", line2);
    gfx.setCursor(16, y + 12);
    gfx.print(combined);
  } else {
    if (line1 != nullptr) {
      gfx.setCursor(16, y + 12);
      gfx.print(line1);
    }
    if (has2) {
      gfx.setCursor(16, y + 38);
      gfx.print(line2);
    }
  }
}

void api_ui_draw_row(int16_t y, int16_t row_h, const char* left, const char* right, bool selected) {
  if (g_board == nullptr) return;
  Adafruit_GFX& gfx = g_board->gfx();
  const int16_t w = static_cast<int16_t>(g_board->screenWidth());

  gfx.setTextColor(kColorBlack);
  gfx.drawRect(16, y, w - 32, row_h, kColorBlack);
  if (selected) {
    gfx.drawRect(18, y + 2, w - 36, row_h - 4, kColorBlack);
    gfx.fillRect(16, y, 8, row_h, kColorBlack);
  }

  uint8_t sz = (g_settings != nullptr && g_settings->font_size_preset >= 1 &&
                g_settings->font_size_preset <= 3)
                   ? g_settings->font_size_preset
                   : 2u;
  while (sz > 1u && static_cast<int16_t>(sz * 8 + 10) > row_h) {
    --sz;
  }
  const int16_t charW = static_cast<int16_t>(sz * 6);
  const int16_t lineH = static_cast<int16_t>(sz * 8);
  const int16_t lineGap = (sz == 1u) ? 2 : 4;

  gfx.setTextWrap(false);
  gfx.setTextSize(sz);

  int16_t rightW = 0;
  if (right != nullptr && right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    rightW = static_cast<int16_t>(tw);
  }

  const int16_t rightLimit = (rightW > 0) ? (w - rightW - 34) : (w - 24);
  const int16_t availW = rightLimit - 32;
  const size_t maxChars = (availW > charW * 4) ? static_cast<size_t>(availW / charW) : 4;

  // Fit as many wrapped lines as row_h allows (1 line for compact rows, 2+ for taller rows).
  size_t maxLines = 1;
  if (row_h >= (lineH * 2 + lineGap + 8)) {
    maxLines = static_cast<size_t>((row_h - 8 + lineGap) / (lineH + lineGap));
    if (maxLines > 3) maxLines = 3;
  }

  char lines[3][64] = {};
  size_t lineCount = 0;
  const char* p = (left != nullptr) ? left : "";
  while (*p != '\0' && lineCount < maxLines) {
    while (*p == ' ' && lineCount > 0) ++p;
    if (*p == '\0') break;
    const size_t rem = std::strlen(p);
    size_t take = rem;
    if (take > maxChars) {
      take = maxChars;
      size_t brk = take;
      while (brk > 0 && p[brk] != ' ' && p[brk - 1] != '-' && p[brk - 1] != '_' &&
             p[brk - 1] != '/') {
        --brk;
      }
      if (brk > 0) take = brk;
    }
    if (take >= sizeof(lines[0])) take = sizeof(lines[0]) - 1;
    std::memcpy(lines[lineCount], p, take);
    lines[lineCount][take] = '\0';
    while (take > 0 && lines[lineCount][take - 1] == ' ') {
      lines[lineCount][--take] = '\0';
    }
    p += take;
    while (*p == ' ') ++p;
    ++lineCount;
  }
  if (lineCount == 0) {
    lines[0][0] = '\0';
    lineCount = 1;
  } else if (*p != '\0') {
    size_t len = std::strlen(lines[lineCount - 1]);
    if (maxChars >= 2) {
      if (len > maxChars - 2) len = maxChars - 2;
      lines[lineCount - 1][len]     = '.';
      lines[lineCount - 1][len + 1] = '.';
      lines[lineCount - 1][len + 2] = '\0';
    }
  }

  const int16_t blockH = static_cast<int16_t>(lineCount * lineH + (lineCount - 1) * lineGap);
  int16_t ly = y + (row_h - blockH) / 2;
  for (size_t li = 0; li < lineCount; ++li) {
    gfx.setCursor(32, ly);
    gfx.print(lines[li]);
    ly += lineH + lineGap;
  }

  if (rightW > 0) {
    gfx.setCursor(w - rightW - 24, y + (row_h - lineH) / 2);
    gfx.print(right);
  }
}

void api_ui_draw_progress_bar(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t percent) {
  if (g_board == nullptr || w <= 2 || h <= 2) return;
  Adafruit_GFX& gfx = g_board->gfx();
  if (percent > 100) percent = 100;
  gfx.drawRect(x, y, w, h, kColorBlack);
  const int16_t fillW = static_cast<int16_t>((static_cast<int32_t>(w - 2) * percent) / 100);
  if (fillW > 0) {
    gfx.fillRect(x + 1, y + 1, fillW, h - 2, kColorBlack);
  }
}

// --- HostApi v3: PbNetApi (on-demand Wi-Fi, HTTP/HTTPS & KOReader MD5) ---

bool api_net_connect_wifi(uint32_t timeout_ms) {
  if (g_settings == nullptr || g_settings->saved_wifi_count == 0) {
    Serial.println("[net] No saved Wi-Fi credentials");
    return false;
  }
  if (WiFi.status() == WL_CONNECTED) {
    return true;
  }
  const uint32_t limit = (timeout_ms > 0) ? timeout_ms : 12000u;
  const bool ok = SettingsStore::connectBestSavedWifi(*g_settings, limit);
  if (ok) {
    Serial.printf("[net] Connected: %s\n", WiFi.localIP().toString().c_str());
    if (g_board != nullptr && !SettingsStore::isClockValid()) {
      SettingsStore::syncTimeViaNtp(*g_board, *g_settings, 3000);
    }
  } else {
    Serial.println("[net] Wi-Fi connect timed out");
    WiFi.mode(WIFI_OFF);
  }
  return ok;
}

void api_net_disconnect_wifi(void) {
  if (g_settings != nullptr && g_settings->keep_wifi_on && WiFi.status() == WL_CONNECTED) {
    return;
  }
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    Serial.println("[net] Wi-Fi OFF");
  }
}

bool api_net_is_connected(void) {
  return WiFi.status() == WL_CONNECTED;
}

static bool beginHttp(HTTPClient& http, WiFiClient& plain, WiFiClientSecure& secure,
                      const PbHttpRequest* req) {
  if (req == nullptr || req->url == nullptr || req->url[0] == '\0') return false;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(req->timeout_ms > 0 ? static_cast<uint16_t>(req->timeout_ms) : 15000u);

  const bool isHttps = (std::strncmp(req->url, "https://", 8) == 0);
  bool ok = false;
  if (isHttps) {
    secure.setInsecure();
    ok = http.begin(secure, req->url);
  } else {
    ok = http.begin(plain, req->url);
  }
  if (!ok) return false;

  if (req->basic_user != nullptr && req->basic_user[0] != '\0') {
    http.setAuthorization(req->basic_user, req->basic_pass ? req->basic_pass : "");
  }
  if (req->content_type != nullptr && req->content_type[0] != '\0') {
    http.addHeader("Content-Type", req->content_type);
  }
  if (req->headers != nullptr) {
    for (size_t i = 0; i < req->header_count; ++i) {
      if (req->headers[i].key != nullptr && req->headers[i].value != nullptr) {
        http.addHeader(req->headers[i].key, req->headers[i].value);
      }
    }
  }
  return true;
}

int api_net_http_request(const PbHttpRequest* req, uint8_t** out_body, size_t* out_len) {
  if (out_body != nullptr) *out_body = nullptr;
  if (out_len != nullptr)  *out_len  = 0;
  if (req == nullptr || WiFi.status() != WL_CONNECTED) return -1;

  WiFiClient       plain;
  WiFiClientSecure secure;
  HTTPClient       http;
  if (!beginHttp(http, plain, secure, req)) return -2;

  const char* method = (req->method != nullptr && req->method[0] != '\0') ? req->method : "GET";
  int code = -3;
  if (std::strcmp(method, "GET") == 0) {
    code = http.GET();
  } else if (std::strcmp(method, "POST") == 0) {
    code = http.POST(const_cast<uint8_t*>(req->body), req->body ? req->body_len : 0);
  } else if (std::strcmp(method, "PUT") == 0) {
    code = http.PUT(const_cast<uint8_t*>(req->body), req->body ? req->body_len : 0);
  } else {
    code = http.sendRequest(method, const_cast<uint8_t*>(req->body), req->body ? req->body_len : 0);
  }

  if (code > 0 && out_body != nullptr) {
    constexpr size_t kMaxRespBytes = 512u * 1024u;
    const int contentLen = http.getSize();
    size_t cap = (contentLen > 0 && static_cast<size_t>(contentLen) < kMaxRespBytes)
        ? (static_cast<size_t>(contentLen) + 1u)
        : 16384u;
    uint8_t* buf = static_cast<uint8_t*>(api_psram_alloc(cap));
    if (buf != nullptr) {
      size_t gotTotal = 0;
      WiFiClient* stream = http.getStreamPtr();
      int remaining = contentLen;
      uint32_t lastMs = millis();
      while ((http.connected() || (stream && stream->available() > 0)) &&
             (remaining > 0 || remaining == -1)) {
        const size_t avail = stream ? static_cast<size_t>(stream->available()) : 0;
        if (avail > 0) {
          if (gotTotal + avail + 1u > cap) {
            size_t newCap = cap * 2u;
            while (newCap < gotTotal + avail + 1u) newCap *= 2u;
            if (newCap > kMaxRespBytes) newCap = kMaxRespBytes;
            if (newCap <= gotTotal + 1u) break;
            uint8_t* nb = static_cast<uint8_t*>(api_psram_alloc(newCap));
            if (nb == nullptr) break;
            std::memcpy(nb, buf, gotTotal);
            api_psram_free(buf);
            buf = nb;
            cap = newCap;
          }
          size_t toRead = avail;
          if (gotTotal + toRead + 1u > cap) toRead = cap - gotTotal - 1u;
          const int n = stream->readBytes(buf + gotTotal, toRead);
          if (n > 0) {
            gotTotal += static_cast<size_t>(n);
            lastMs = millis();
            if (remaining > 0) remaining -= n;
          }
        } else {
          if (!http.connected() || (millis() - lastMs) > 5000u) break;
          delay(5);
        }
      }
      buf[gotTotal] = '\0';
      *out_body = buf;
      if (out_len != nullptr) *out_len = gotTotal;
    }
  }

  http.end();
  return code;
}

int api_net_http_download_to_file(const PbHttpRequest* req, const char* sd_path,
                                  PbDownloadProgressCb cb, void* user_ctx) {
  if (g_board == nullptr || !g_board->isSdMounted() || req == nullptr || sd_path == nullptr) {
    return -1;
  }
  if (WiFi.status() != WL_CONNECTED) return -1;

  WiFiClient       plain;
  WiFiClientSecure secure;
  HTTPClient       http;
  if (!beginHttp(http, plain, secure, req)) return -2;

  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    http.end();
    return code;
  }

  // Ensure parent directories exist and write to a .part temp file first.
  String dstPath(sd_path);
  String tmpPath = dstPath + ".part";
  g_board->prepareSdSpi();
  int slash = dstPath.indexOf('/', 1);
  while (slash > 0) {
    String dir = dstPath.substring(0, slash);
    if (!SD.exists(dir)) SD.mkdir(dir);
    slash = dstPath.indexOf('/', slash + 1);
  }
  if (SD.exists(tmpPath)) SD.remove(tmpPath);
  File out = SD.open(tmpPath, FILE_WRITE);
  if (!out) {
    http.end();
    return -4;
  }

  constexpr size_t kChunk = 4096u;
  uint8_t* buf = static_cast<uint8_t*>(api_psram_alloc(kChunk));
  if (buf == nullptr) {
    out.close();
    http.end();
    return -5;
  }

  const int contentLen = http.getSize();
  const size_t totalBytes = (contentLen > 0) ? static_cast<size_t>(contentLen) : 0;
  size_t doneBytes = 0;
  int remaining = contentLen;
  WiFiClient* stream = http.getStreamPtr();
  uint32_t lastMs = millis();
  uint32_t lastCbMs = 0;
  bool writeOk = true;

  while ((http.connected() || (stream && stream->available() > 0)) &&
         (remaining > 0 || remaining == -1)) {
    const size_t avail = stream ? static_cast<size_t>(stream->available()) : 0;
    if (avail > 0) {
      const size_t toRead = (avail > kChunk) ? kChunk : avail;
      const int got = stream->readBytes(buf, toRead);
      if (got > 0) {
        lastMs = millis();
        g_board->prepareSdSpi();
        if (out.write(buf, static_cast<size_t>(got)) != static_cast<size_t>(got)) {
          writeOk = false;
          break;
        }
        doneBytes += static_cast<size_t>(got);
        if (remaining > 0) remaining -= got;
        if (cb != nullptr && (millis() - lastCbMs) >= 400u) {
          lastCbMs = millis();
          cb(doneBytes, totalBytes, user_ctx);
        }
      }
    } else {
      if (!http.connected() || (millis() - lastMs) > 15000u) break;
      delay(5);
    }
  }

  out.close();
  api_psram_free(buf);
  http.end();

  g_board->prepareSdSpi();
  if (!writeOk || doneBytes == 0 || (contentLen > 0 && doneBytes != static_cast<size_t>(contentLen))) {
    SD.remove(tmpPath);
    return -6;
  }
  if (SD.exists(dstPath)) SD.remove(dstPath);
  if (!SD.rename(tmpPath, dstPath)) {
    SD.remove(tmpPath);
    return -7;
  }
  if (cb != nullptr) cb(doneBytes, totalBytes > 0 ? totalBytes : doneBytes, user_ctx);
  return code;
}

bool api_net_partial_md5_file(const char* sd_path, char out_hex[33]) {
  if (out_hex == nullptr) return false;
  out_hex[0] = '\0';
  if (g_board == nullptr || !g_board->isSdMounted() || sd_path == nullptr) return false;

  g_board->prepareSdSpi();
  File f = SD.open(sd_path, FILE_READ);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    return false;
  }

  uint8_t* chunk = static_cast<uint8_t*>(api_psram_alloc(1024u));
  if (chunk == nullptr) {
    f.close();
    return false;
  }

  MD5Builder md5;
  md5.begin();
  const size_t fsize = static_cast<size_t>(f.size());
  // Exact KOReader partialMD5 offsets: 0, 1024, 4096, 16384, ..., 1024 << 20
  for (int i = -1; i <= 10; ++i) {
    const uint32_t offset = (i < 0) ? 0u : (1024u << (2 * i));
    if (offset >= fsize) break;
    g_board->prepareSdSpi();
    if (!f.seek(offset)) break;
    const size_t got = f.read(chunk, 1024u);
    if (got == 0) break;
    md5.add(chunk, static_cast<uint16_t>(got));
  }
  f.close();
  api_psram_free(chunk);

  md5.calculate();
  const String hex = md5.toString();
  std::strncpy(out_hex, hex.c_str(), 32);
  out_hex[32] = '\0';
  return std::strlen(out_hex) == 32;
}

void api_net_md5_hex(const uint8_t* data, size_t len, char out_hex[33]) {
  if (out_hex == nullptr) return;
  MD5Builder md5;
  md5.begin();
  if (data != nullptr && len > 0) {
    md5.add(const_cast<uint8_t*>(data), static_cast<uint16_t>(len));
  }
  md5.calculate();
  const String hex = md5.toString();
  std::strncpy(out_hex, hex.c_str(), 32);
  out_hex[32] = '\0';
}

// --- Streaming ELF byte source backed by Arduino SD File ---

struct SdElfSourceCtx {
  BoardHal* board;
  File      file;
  size_t    total_size;
};

size_t sdElfSize(void* ctx) {
  auto* s = static_cast<SdElfSourceCtx*>(ctx);
  return s ? s->total_size : 0;
}

int sdElfRead(void* ctx, size_t off, void* buf, size_t len) {
  auto* s = static_cast<SdElfSourceCtx*>(ctx);
  if (s == nullptr || buf == nullptr) {
    return -1;
  }
  s->board->prepareSdSpi();
  if (!s->file.seek(off)) {
    return -1;
  }
  const size_t got = s->file.read(static_cast<uint8_t*>(buf), len);
  return (got == len) ? 0 : -1;
}

void sdElfClose(void* ctx) {
  auto* s = static_cast<SdElfSourceCtx*>(ctx);
  if (s != nullptr) {
    s->file.close();
  }
}

// Symbol table exposed to all dynamically loaded .elf apps.
static const struct esp_elfsym kPocketBuddySymbols[] = {
    ESP_ELFSYM_EXPORT(pb_get_host_api),
    ESP_ELFSYM_EXPORT(snprintf),
    ESP_ELFSYM_EXPORT(vsnprintf),
    ESP_ELFSYM_EXPORT(strcpy),
    ESP_ELFSYM_EXPORT(strncpy),
    ESP_ELFSYM_EXPORT(strncmp),
    ESP_ELFSYM_EXPORT(strstr),
    ESP_ELFSYM_EXPORT(memmove),
    ESP_ELFSYM_EXPORT(memcmp),
    ESP_ELFSYM_END,
};

}  // namespace

extern "C" const PbHostApi* pb_get_host_api(void) {
  return &g_host_api;
}

namespace pocketbuddy {

void AppRuntime::init(BoardHal& board, const SystemSettings& settings, TtfFontEngine& fontEngine) {
  g_board       = &board;
  g_settings    = &settings;
  g_font_engine = &fontEngine;


  g_ui_api = PbUiApi{};
  g_ui_api.draw_text_px      = api_ui_draw_text_px;
  g_ui_api.measure_text_px   = api_ui_measure_text_px;
  g_ui_api.line_height_px    = api_ui_line_height_px;
  g_ui_api.probe_image_mem   = api_ui_probe_image_mem;
  g_ui_api.draw_image_mem    = api_ui_draw_image_mem;
  g_ui_api.draw_header       = api_ui_draw_header;
  g_ui_api.draw_footer       = api_ui_draw_footer;
  g_ui_api.draw_row          = api_ui_draw_row;
  g_ui_api.draw_progress_bar = api_ui_draw_progress_bar;
  g_ui_api.set_font          = api_ui_set_font;
  g_ui_api.get_viewport      = api_ui_get_viewport;
  g_ui_api.layout_span       = api_ui_layout_span;
  g_ui_api.layout_grid_cell  = api_ui_layout_grid_cell;
  g_ui_api.rows_per_page     = api_ui_rows_per_page;
  g_ui_api.draw_scrollbar    = api_ui_draw_scrollbar;
  g_ui_api.show_loading      = api_ui_show_loading;

  g_zip_api = PbZipApi{};
  g_zip_api.open           = api_zip_open;
  g_zip_api.close          = api_zip_close;
  g_zip_api.entry_count    = api_zip_entry_count;
  g_zip_api.entry_name     = api_zip_entry_name;
  g_zip_api.find_entry     = api_zip_find_entry;
  g_zip_api.extract_to_mem = api_zip_extract_to_mem;
  g_zip_api.entry_size     = api_zip_entry_size;

  g_net_api = PbNetApi{};
  g_net_api.connect_wifi          = api_net_connect_wifi;
  g_net_api.disconnect_wifi       = api_net_disconnect_wifi;
  g_net_api.is_connected          = api_net_is_connected;
  g_net_api.http_request          = api_net_http_request;
  g_net_api.http_download_to_file = api_net_http_download_to_file;
  g_net_api.partial_md5_file      = api_net_partial_md5_file;
  g_net_api.md5_hex               = api_net_md5_hex;

  g_host_api = PbHostApi{};
  g_host_api.api_version      = PB_HOST_API_VERSION;
  g_host_api.board_name       = board.boardName();
  g_host_api.chip_arch        = board.chipArch();
  g_host_api.capabilities     = board.capabilities();
  g_host_api.screen_width     = board.screenWidth();
  g_host_api.screen_height    = board.screenHeight();
  g_host_api.font_size_preset = settings.font_size_preset;

  g_host_api.clear              = api_clear;
  g_host_api.draw_pixel         = api_draw_pixel;
  g_host_api.draw_line          = api_draw_line;
  g_host_api.draw_rect          = api_draw_rect;
  g_host_api.fill_rect          = api_fill_rect;
  g_host_api.draw_text          = api_draw_text;
  g_host_api.measure_text       = api_measure_text;
  g_host_api.refresh            = api_refresh;
  g_host_api.poll_event         = api_poll_event;
  g_host_api.wait_event         = api_wait_event;
  g_host_api.millis             = api_millis;
  g_host_api.delay_ms           = api_delay_ms;
  g_host_api.file_open          = api_file_open;
  g_host_api.file_read          = api_file_read;
  g_host_api.file_write         = api_file_write;
  g_host_api.file_seek          = api_file_seek;
  g_host_api.file_size          = api_file_size;
  g_host_api.file_close         = api_file_close;
  g_host_api.file_exists        = api_file_exists;
  g_host_api.mkdir              = api_mkdir;
  g_host_api.psram_alloc        = api_psram_alloc;
  g_host_api.psram_free         = api_psram_free;
  g_host_api.read_battery       = api_read_battery;
  g_host_api.read_temp_humidity = api_read_temp_humidity;
  g_host_api.set_sleep_callback = api_set_sleep_callback;
  g_host_api.request_sleep      = api_request_sleep;
  g_host_api.log                = api_log;

  g_host_api.ui  = &g_ui_api;
  g_host_api.zip = &g_zip_api;
  g_host_api.net = &g_net_api;

  g_host_api.dir_open       = api_dir_open;
  g_host_api.dir_next       = api_dir_next;
  g_host_api.dir_close      = api_dir_close;
  g_host_api.poll_touch     = api_poll_touch;
  g_host_api.get_unix_time  = api_get_unix_time;
  g_host_api.get_local_time = api_get_local_time;
  g_host_api.file_remove     = api_file_remove;
  g_host_api.inflate_raw     = api_inflate_raw;
  g_host_api.imu_set_enabled = api_imu_set_enabled;
  g_host_api.imu_read        = api_imu_read;
  g_host_api.buzzer_tone     = api_buzzer_tone;
  g_host_api.buzzer_stop     = api_buzzer_stop;
  g_host_api.get_rotation    = api_get_rotation;
  g_host_api.set_rotation    = api_set_rotation;

  const int rc = esp_elf_register_symbol(kPocketBuddySymbols);
  Serial.printf("[runtime] Registered HostApi v%u symbol table (rc=%d)\n",
                static_cast<unsigned>(PB_HOST_API_VERSION), rc);
}

void AppRuntime::syncSettings(const SystemSettings& settings) {
  g_settings                  = &settings;
  g_host_api.font_size_preset = settings.font_size_preset;
}

AppRunResult AppRuntime::runApp(const AppEntry& app, PbWakeReason wakeReason) {
  AppRunResult res{};
  if (g_board == nullptr || !g_board->isSdMounted()) {
    std::strncpy(res.error_msg, "microSD not mounted", sizeof(res.error_msg) - 1);
    return res;
  }
  if (!app.compatible) {
    std::strncpy(res.error_msg, app.incompat_msg[0] ? app.incompat_msg : "Incompatible app",
                 sizeof(res.error_msg) - 1);
    return res;
  }

  g_board->prepareSdSpi();
  File elfFile = SD.open(app.elf_path, FILE_READ);
  if (!elfFile) {
    std::strncpy(res.error_msg, "Failed to open ELF", sizeof(res.error_msg) - 1);
    return res;
  }

  const size_t elfSize = static_cast<size_t>(elfFile.size());
  SdElfSourceCtx srcCtx{g_board, std::move(elfFile), elfSize};
  elf_source_t src{};
  src.size  = sdElfSize;
  src.read  = sdElfRead;
  src.close = sdElfClose;
  src.ctx   = &srcCtx;

  esp_elf_t elf{};
  if (esp_elf_init(&elf) != 0) {
    srcCtx.file.close();
    std::strncpy(res.error_msg, "esp_elf_init failed", sizeof(res.error_msg) - 1);
    return res;
  }

  Serial.printf("[runtime] Relocating %s (%u bytes)...\n",
                app.elf_path, static_cast<unsigned>(srcCtx.total_size));

  const int relocRc = esp_elf_relocate_source(&elf, &src);
  if (relocRc != 0) {
    esp_elf_deinit(&elf);
    std::snprintf(res.error_msg, sizeof(res.error_msg), "ELF relocate err %d", relocRc);
    return res;
  }

  // Prepare per-launch HostApi fields & RTC crash-loop guard.
  g_app_locked_rotation    = false;
  g_host_api.screen_width  = g_board->screenWidth();
  g_host_api.screen_height = g_board->screenHeight();
  g_host_api.app_id        = app.id;
  g_host_api.wake_reason = wakeReason;
  g_sleep_cb             = nullptr;
  g_sleep_ctx            = nullptr;
  g_app_idle_ms          = millis();

  BootGuard::markAppLaunching(app.id);

  char arg0[64];
  std::strncpy(arg0, app.id, sizeof(arg0) - 1);
  arg0[sizeof(arg0) - 1] = '\0';
  char* argv[] = {arg0};

  Serial.printf("[runtime] Launching %s (wake=%d)\n", app.id, static_cast<int>(wakeReason));
  res.launched  = true;
  res.exit_code = esp_elf_request(&elf, 0, 1, argv);

  esp_elf_deinit(&elf);
  g_board->buzzerStop();
  if (g_settings != nullptr && g_settings->rotation_mode == RotationMode::Auto) {
    g_board->setImuEnabled(true);
  } else {
    g_board->setImuEnabled(false);
    if (g_settings != nullptr) {
      g_board->setRotation(static_cast<uint8_t>(g_settings->rotation_mode));
    }
  }
  g_app_locked_rotation = false;
  api_net_disconnect_wifi();
  g_sleep_cb        = nullptr;
  g_sleep_ctx       = nullptr;
  g_host_api.app_id = nullptr;

  // Normal return from app means the user exited back to the Launcher.
  BootGuard::clearLastApp();
  Serial.printf("[runtime] App %s exited (rc=%d)\n", app.id, res.exit_code);
  return res;
}

}  // namespace pocketbuddy
