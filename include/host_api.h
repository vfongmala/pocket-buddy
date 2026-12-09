#pragma once

// =============================================================================
// Pocket Buddy HostApi (Core v1)
//
// Stable, plain-C ABI boundary between the Base OS (flash) and dynamically
// loaded external .elf apps on microSD (/apps/<app-id>/bin/<arch>.elf).
//
// Rules for ABI stability:
//  - Only append fields to the end of structs; never reorder or remove.
//  - Bump PB_HOST_API_VERSION whenever new fields or sub-tables are added.
//  - Apps must check host->api_version >= required before using newer fields.
// =============================================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PB_HOST_API_VERSION 1u

// Hardware capability flags (matches BoardCapabilities).
#define PB_CAP_SD            (1u << 0)
#define PB_CAP_TOUCH         (1u << 1)
#define PB_CAP_TEMP_HUMIDITY (1u << 2)
#define PB_CAP_IMU           (1u << 3)
#define PB_CAP_BUZZER        (1u << 4)
#define PB_CAP_MIC           (1u << 5)
#define PB_CAP_WIFI          (1u << 6)

// Logical input events (hardware-agnostic).
typedef enum PbEvent {
  PB_EVENT_NONE        = 0,
  PB_EVENT_UP          = 1,
  PB_EVENT_DOWN        = 2,
  PB_EVENT_CONFIRM     = 3,
  PB_EVENT_BACK        = 4,
  PB_EVENT_POWER_SLEEP = 5,
  PB_EVENT_POWER_OFF   = 6,
} PbEvent;

typedef enum PbWakeReason {
  PB_WAKE_LAUNCH = 0,  // Freshly launched from Launcher
  PB_WAKE_RESUME = 1,  // Auto-resumed after deep sleep
} PbWakeReason;

typedef enum PbColor {
  PB_COLOR_BLACK = 0,
  PB_COLOR_WHITE = 1,
} PbColor;

typedef struct PbBattery {
  int8_t   percent;     // 0..100, or -1 if unavailable
  uint16_t voltage_mv;
  int16_t  current_ma;
  bool     charging;
  bool     valid;
} PbBattery;

typedef struct PbTempHumidity {
  float temperature_c;
  float humidity_rh;
  bool  valid;
} PbTempHumidity;

typedef struct PbTextBounds {
  uint16_t width;
  uint16_t height;
} PbTextBounds;

typedef struct PbFileHandle PbFileHandle;

// Callback an app may register so Base OS can let it persist state before deep sleep.
typedef void (*PbSleepCallback)(void* user_ctx);

// Versioned extension sub-tables (NULL in Core v1; populated in Phases 2-4).
typedef struct PbUiApi  PbUiApi;
typedef struct PbZipApi PbZipApi;
typedef struct PbNetApi PbNetApi;

typedef struct PbHostApi {
  // --- Metadata & Capabilities ---
  uint32_t     api_version;       // PB_HOST_API_VERSION
  const char*  board_name;        // e.g. "reterminal_sticky"
  const char*  chip_arch;         // e.g. "esp32s3"
  uint32_t     capabilities;      // Bitmask of PB_CAP_*
  uint16_t     screen_width;
  uint16_t     screen_height;
  PbWakeReason wake_reason;
  const char*  app_id;            // Active app's ID (e.g. "com.pocketbuddy.room")
  uint8_t      font_size_preset;  // Global Base OS font size preset (1=Small, 2=Med, 3=Large)

  // --- Display & Typography (Base OS enforces panel safety) ---
  void         (*clear)(PbColor color);
  void         (*draw_pixel)(int16_t x, int16_t y, PbColor color);
  void         (*draw_line)(int16_t x0, int16_t y0, int16_t x1, int16_t y1, PbColor color);
  void         (*draw_rect)(int16_t x, int16_t y, int16_t w, int16_t h, PbColor color);
  void         (*fill_rect)(int16_t x, int16_t y, int16_t w, int16_t h, PbColor color);
  void         (*draw_text)(int16_t x, int16_t y, const char* text, uint8_t size, PbColor color);
  PbTextBounds (*measure_text)(const char* text, uint8_t size);
  void         (*refresh)(bool force_full);

  // --- Input & Timing ---
  PbEvent  (*poll_event)(void);
  PbEvent  (*wait_event)(uint32_t timeout_ms);  // Light-sleeps while idle
  uint32_t (*millis)(void);
  void     (*delay_ms)(uint32_t ms);

  // --- Storage (paths relative to SD root, e.g. "/data/<app-id>/state.json") ---
  PbFileHandle* (*file_open)(const char* path, const char* mode);
  size_t        (*file_read)(PbFileHandle* f, void* dst, size_t len);
  size_t        (*file_write)(PbFileHandle* f, const void* src, size_t len);
  bool          (*file_seek)(PbFileHandle* f, size_t offset);
  size_t        (*file_size)(PbFileHandle* f);
  void          (*file_close)(PbFileHandle* f);
  bool          (*file_exists)(const char* path);
  bool          (*mkdir)(const char* path);

  // --- Memory (PSRAM-backed allocations for large buffers/books) ---
  void* (*psram_alloc)(size_t bytes);
  void  (*psram_free)(void* ptr);

  // --- Power, Sensors & Logging ---
  PbBattery      (*read_battery)(void);
  PbTempHumidity (*read_temp_humidity)(void);
  void           (*set_sleep_callback)(PbSleepCallback cb, void* user_ctx);
  void           (*request_sleep)(void);
  void           (*log)(const char* tag, const char* msg);

  // --- Versioned Extension Sub-Tables (NULL until implemented) ---
  const PbUiApi*  ui;
  const PbZipApi* zip;
  const PbNetApi* net;
} PbHostApi;

// Symbol exported by Base OS to external .elf apps via esp_elf_register_symbol().
// External apps call pb_get_host_api() inside main() to obtain the HostApi table.
const PbHostApi* pb_get_host_api(void);

#ifdef __cplusplus
}
#endif
