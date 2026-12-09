#include "AppRuntime.h"

#include <Arduino.h>
#include <SD.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_sleep.h>

#include "ImageRenderer.h"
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
PbSleepCallback       g_sleep_cb    = nullptr;
void*                 g_sleep_ctx   = nullptr;
uint32_t              g_app_idle_ms = 0;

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
  drawSleepWallpaper(*g_board, g_settings->sleep_wallpaper, "Press OK to resume");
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
  drawSleepWallpaper(*g_board, SleepWallpaperStyle::Minimal, "Powering off...");
  g_board->refresh(true);
  Serial.println("[runtime] Powering off");
  Serial.flush();
  g_board->powerOff();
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

PbEvent api_poll_event(void) {
  if (g_board == nullptr) {
    return PB_EVENT_NONE;
  }
  const LogicalEvent ev = g_board->pollEvent();
  if (ev != LogicalEvent::None) {
    g_app_idle_ms = millis();
    if (ev == LogicalEvent::PowerSleep) {
      triggerAppSleep();
    } else if (ev == LogicalEvent::PowerOff) {
      triggerAppPowerOff();
    }
  }
  return toPbEvent(ev);
}

PbEvent api_wait_event(uint32_t timeout_ms) {
  if (g_board == nullptr) {
    return PB_EVENT_NONE;
  }
  // Reaching the event loop proves the app initialised without crashing.
  BootGuard::markAppHealthy();

  const uint32_t start = millis();
  uint32_t activeUntil = start + 1500u;
  while (true) {
    const PbEvent ev = api_poll_event();
    if (ev != PB_EVENT_NONE) {
      return ev;
    }

    // Enforce Base OS idle screen timeout while waiting.
    if (g_settings != nullptr && g_settings->sleep_timeout_sec > 0) {
      const uint32_t timeoutLimit = static_cast<uint32_t>(g_settings->sleep_timeout_sec) * 1000u;
      if ((millis() - g_app_idle_ms) >= timeoutLimit) {
        triggerAppSleep();
      }
    }

    const uint32_t now = millis();
    const uint32_t elapsed = now - start;
    if (timeout_ms > 0 && elapsed >= timeout_ms) {
      return PB_EVENT_NONE;
    }

    // Stay in fast 10ms active polling right after entering wait_event or waking on GPIO.
    if (static_cast<int32_t>(now - activeUntil) >= 0) {
      uint32_t sleepSlice = 500;
      if (timeout_ms > 0 && (timeout_ms - elapsed) < sleepSlice) {
        sleepSlice = timeout_ms - elapsed;
      }
      g_board->enterLightSleep(sleepSlice);
      if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO) {
        g_app_idle_ms = millis();
        activeUntil   = g_app_idle_ms + 1500u;
      }
    } else {
      delay(10);
    }
  }
}

uint32_t api_millis(void) {
  return millis();
}

void api_delay_ms(uint32_t ms) {
  delay(ms);
}

PbFileHandle* api_file_open(const char* path, const char* mode) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr || mode == nullptr) {
    return nullptr;
  }
  g_board->prepareSdSpi();
  const char* sdMode = FILE_READ;
  if (mode[0] == 'w')      sdMode = FILE_WRITE;
  else if (mode[0] == 'a') sdMode = FILE_APPEND;

  File f = SD.open(path, sdMode);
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
  g_board->prepareSdSpi();
  return SD.exists(path);
}

bool api_mkdir(const char* path) {
  if (g_board == nullptr || !g_board->isSdMounted() || path == nullptr) {
    return false;
  }
  g_board->prepareSdSpi();
  return SD.mkdir(path);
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
  g_board->prepareSdSpi();
  File d = SD.open(path);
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
  const int16_t y = (line2 != nullptr && line2[0] != '\0') ? (h - 68) : (h - 42);
  gfx.drawFastHLine(16, y, w - 32, kColorBlack);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setTextColor(kColorBlack);
  if (line1 != nullptr) {
    gfx.setCursor(16, y + 12);
    gfx.print(line1);
  }
  if (line2 != nullptr && line2[0] != '\0') {
    gfx.setCursor(16, y + 38);
    gfx.print(line2);
  }
}

void api_ui_draw_row(int16_t y, int16_t row_h, const char* left, const char* right, bool selected) {
  if (g_board == nullptr) return;
  Adafruit_GFX& gfx = g_board->gfx();
  const int16_t w = static_cast<int16_t>(g_board->screenWidth());
  const int16_t textY = y + (row_h - 16) / 2;

  gfx.setTextColor(kColorBlack);
  gfx.drawRect(16, y, w - 32, row_h, kColorBlack);
  if (selected) {
    gfx.drawRect(18, y + 2, w - 36, row_h - 4, kColorBlack);
    gfx.fillRect(16, y, 8, row_h, kColorBlack);
  }

  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(32, textY);
  if (selected) gfx.print("> ");
  if (left != nullptr) gfx.print(left);

  if (right != nullptr && right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(w - static_cast<int16_t>(tw) - 24, textY);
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

  g_zip_api = PbZipApi{};
  g_zip_api.open           = api_zip_open;
  g_zip_api.close          = api_zip_close;
  g_zip_api.entry_count    = api_zip_entry_count;
  g_zip_api.entry_name     = api_zip_entry_name;
  g_zip_api.find_entry     = api_zip_find_entry;
  g_zip_api.extract_to_mem = api_zip_extract_to_mem;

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
  g_host_api.net = nullptr;

  g_host_api.dir_open  = api_dir_open;
  g_host_api.dir_next  = api_dir_next;
  g_host_api.dir_close = api_dir_close;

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
  g_host_api.app_id      = app.id;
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
  g_sleep_cb        = nullptr;
  g_sleep_ctx       = nullptr;
  g_host_api.app_id = nullptr;

  // Normal return from app means the user exited back to the Launcher.
  BootGuard::clearLastApp();
  Serial.printf("[runtime] App %s exited (rc=%d)\n", app.id, res.exit_code);
  return res;
}

}  // namespace pocketbuddy
