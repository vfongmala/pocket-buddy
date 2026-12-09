#include "AppRuntime.h"

#include <Arduino.h>
#include <SD.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>

#include "SleepScreen.h"
#include "esp_elf.h"

struct PbFileHandle {
  File file;
};

namespace {

using namespace pocketbuddy;

BoardHal*             g_board       = nullptr;
const SystemSettings* g_settings    = nullptr;
PbHostApi             g_host_api    = {};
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

    const uint32_t elapsed = millis() - start;
    if (timeout_ms > 0 && elapsed >= timeout_ms) {
      return PB_EVENT_NONE;
    }

    // Stay responsive for 1.5s after activity, then light-sleep between polls.
    if ((millis() - g_app_idle_ms) >= 1500) {
      uint32_t sleepSlice = 500;
      if (timeout_ms > 0 && (timeout_ms - elapsed) < sleepSlice) {
        sleepSlice = timeout_ms - elapsed;
      }
      g_board->enterLightSleep(sleepSlice);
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
    ESP_ELFSYM_END,
};

}  // namespace

extern "C" const PbHostApi* pb_get_host_api(void) {
  return &g_host_api;
}

namespace pocketbuddy {

void AppRuntime::init(BoardHal& board, const SystemSettings& settings) {
  g_board    = &board;
  g_settings = &settings;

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
