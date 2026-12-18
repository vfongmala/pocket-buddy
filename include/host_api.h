#pragma once

// =============================================================================
// Pocket Buddy HostApi (v9 — backwards-compatible with Core v1..v8)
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

#define PB_HOST_API_VERSION 9u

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
  PB_EVENT_ROTATED     = 7,  // Appended in v9: screen orientation/size changed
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

typedef struct PbImuSample {
  float ax;  // Acceleration in g
  float ay;
  float az;
  float gx;  // Angular velocity in deg/s
  float gy;
  float gz;
  bool  valid;
} PbImuSample;

typedef struct PbTextBounds {
  uint16_t width;
  uint16_t height;
} PbTextBounds;

typedef struct PbRect {
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
} PbRect;

// Device-agnostic responsive layout metrics for the current orientation (appended in v9).
typedef struct PbViewport {
  int16_t width;         // Current logical screen width
  int16_t height;        // Current logical screen height
  int16_t content_x;     // Safe content left margin
  int16_t content_y;     // Safe content top (below standard header + pad)
  int16_t content_w;     // Safe content width (width - 2*margin)
  int16_t content_h;     // Safe content height (between header and footer - pad)
  int16_t header_h;      // Standard header bar height
  int16_t footer_h;      // Active footer height (compact single-line in landscape)
  int16_t margin;        // Standard outer margin
  int16_t gap;           // Standard spacing between adjacent items
  int16_t row_h;         // Recommended list row height for active font size
  uint8_t rotation;      // Logical rotation 0..3
  bool    is_landscape;  // true when width > height
  uint8_t display_size;  // Base OS Display Size preset (1=Small, 2=Default, 3=Large)
  uint8_t font_size;     // Base OS UI Font Size preset (1=Small, 2=Medium, 3=Large)
} PbViewport;

typedef struct PbDirEntry {
  char     name[96];
  uint32_t size_bytes;
  bool     is_dir;
} PbDirEntry;

typedef enum PbTouchGesture {
  PB_TOUCH_NONE        = 0,
  PB_TOUCH_TAP         = 1,
  PB_TOUCH_LONG_PRESS  = 2,
  PB_TOUCH_SWIPE_LEFT  = 3,
  PB_TOUCH_SWIPE_RIGHT = 4,
  PB_TOUCH_SWIPE_UP    = 5,
  PB_TOUCH_SWIPE_DOWN  = 6,
} PbTouchGesture;

typedef struct PbTouchEvent {
  PbTouchGesture gesture;
  int16_t        x;
  int16_t        y;
  int16_t        start_x;
  int16_t        start_y;
} PbTouchEvent;

typedef struct PbDateTime {
  uint16_t year;           // e.g. 2026
  uint8_t  month;          // 1..12
  uint8_t  day;            // 1..31
  uint8_t  hour;           // 0..23 (local time)
  uint8_t  minute;         // 0..59
  uint8_t  second;         // 0..59
  uint8_t  weekday;        // 0=Sun..6=Sat
  int16_t  tz_offset_min;  // Minutes from UTC (e.g. +660)
  bool     use_24h;
  bool     valid;
} PbDateTime;

typedef struct PbFileHandle PbFileHandle;
typedef struct PbDirHandle  PbDirHandle;
typedef struct PbZipHandle  PbZipHandle;

// Callback an app may register so Base OS can let it persist state before deep sleep.
typedef void (*PbSleepCallback)(void* user_ctx);

// --- Extension Sub-Table: UI, TTF Typography & Dithered Images (v2) ---
typedef struct PbUiApi {
  // Pixel-height UTF-8 typography (backed by active .ttf font or bitmap fallback).
  void     (*draw_text_px)(int16_t x, int16_t y, const char* utf8, uint16_t px_height, PbColor color);
  uint16_t (*measure_text_px)(const char* utf8, uint16_t px_height);
  uint16_t (*line_height_px)(uint16_t px_height);

  // Image probing & 1-bit Floyd-Steinberg dithered rendering (JPEG/PNG/BMP/GIF).
  bool (*probe_image_mem)(const uint8_t* data, size_t len, uint16_t* out_w, uint16_t* out_h);
  bool (*draw_image_mem)(int16_t x, int16_t y, uint16_t max_w, uint16_t max_h,
                         const uint8_t* data, size_t len,
                         uint16_t* out_drawn_w, uint16_t* out_drawn_h);

  // Reusable e-ink chrome helpers.
  void (*draw_header)(const char* title, const char* right_text);
  void (*draw_footer)(const char* line1, const char* line2);
  void (*draw_row)(int16_t y, int16_t row_h, const char* left, const char* right, bool selected);
  void (*draw_progress_bar)(int16_t x, int16_t y, int16_t w, int16_t h, uint8_t percent);

  // Loads a TrueType font from microSD (e.g. "/fonts/EBGaramond.ttf" or "EBGaramond.ttf").
  // Pass NULL or "" to revert to the built-in bitmap fallback.
  bool (*set_font)(const char* ttf_path);

  // --- Responsive Layout Helpers (appended in v9) ---
  // Populates device- and orientation-aware safe-area metrics.
  void   (*get_viewport)(PbViewport* out);
  // Returns a horizontal slot rect spanning col_span of cols columns inside the content area
  // (e.g. cols=1,span=1 for full width; cols=2,span=1 for half width; cols=3,span=2 for 2/3).
  PbRect (*layout_span)(int16_t y, int16_t h, uint8_t cols, uint8_t col_idx, uint8_t col_span);
  // Returns cell rect idx (row-major) inside a cols x rows grid within [area_y, area_y+area_h).
  PbRect (*layout_grid_cell)(int16_t area_y, int16_t area_h, uint8_t cols, uint8_t rows, uint8_t idx);
  // Returns how many rows of height row_h (plus standard gap) fit between start_y and footer - reserve_bottom.
  size_t (*rows_per_page)(int16_t start_y, int16_t row_h, int16_t reserve_bottom);
  // Draws a thin vertical scrollbar along the right margin when total > visible.
  void   (*draw_scrollbar)(int16_t top_y, int16_t bot_y, size_t total, size_t start, size_t visible);
  // Draws a centered "Loading..." popup in the OS built-in font and triggers a fast refresh.
  void   (*show_loading)(const char* title, const char* subtitle);
} PbUiApi;

// --- Extension Sub-Table: ZIP Archive Reader (v2, PSRAM-backed) ---
typedef struct PbZipApi {
  PbZipHandle* (*open)(const char* sd_path);
  void         (*close)(PbZipHandle* zip);
  size_t       (*entry_count)(PbZipHandle* zip);
  const char*  (*entry_name)(PbZipHandle* zip, size_t idx);
  int          (*find_entry)(PbZipHandle* zip, const char* name);
  // Allocates uncompressed bytes in PSRAM (NUL-terminated); caller frees via host->psram_free().
  bool         (*extract_to_mem)(PbZipHandle* zip, size_t idx, uint8_t** out_buf, size_t* out_len);
  // Returns uncompressed byte size of entry idx (appended in v6).
  uint32_t     (*entry_size)(PbZipHandle* zip, size_t idx);
} PbZipApi;

// --- Extension Sub-Table: On-Demand Wi-Fi, HTTP/HTTPS & Hashing (v3) ---
typedef struct PbHttpHeader {
  const char* key;
  const char* value;
} PbHttpHeader;

typedef struct PbHttpRequest {
  const char*         method;        // "GET", "POST", "PUT" (NULL -> "GET")
  const char*         url;           // http:// or https://
  const char*         basic_user;    // Optional HTTP Basic Auth username
  const char*         basic_pass;    // Optional HTTP Basic Auth password
  const PbHttpHeader* headers;       // Optional extra headers (e.g. x-auth-user/key)
  size_t              header_count;
  const uint8_t*      body;          // Optional request body (POST/PUT)
  size_t              body_len;
  const char*         content_type;  // Optional Content-Type header
  uint32_t            timeout_ms;    // 0 -> default 15000 ms
} PbHttpRequest;

typedef void (*PbDownloadProgressCb)(size_t bytes_done, size_t total_bytes, void* user_ctx);

typedef struct PbNetApi {
  bool (*connect_wifi)(uint32_t timeout_ms);
  void (*disconnect_wifi)(void);
  bool (*is_connected)(void);

  // Performs an HTTP/HTTPS request and stores the NUL-terminated response body in PSRAM.
  // Caller frees *out_body via host->psram_free(). Returns HTTP status code or < 0 on error.
  int  (*http_request)(const PbHttpRequest* req, uint8_t** out_body, size_t* out_len);

  // Streams an HTTP/HTTPS response directly to a microSD file via a temporary .part file.
  // Returns HTTP status code (e.g. 200) or < 0 on error.
  int  (*http_download_to_file)(const PbHttpRequest* req, const char* sd_path,
                                PbDownloadProgressCb cb, void* user_ctx);

  // Computes KOReader's partial-MD5 document digest (32 lowercase hex chars + NUL).
  bool (*partial_md5_file)(const char* sd_path, char out_hex[33]);

  // Computes standard MD5 hex digest (32 lowercase hex chars + NUL) of a memory buffer.
  void (*md5_hex)(const uint8_t* data, size_t len, char out_hex[33]);
} PbNetApi;

typedef struct PbHostApi {
  // --- Metadata & Capabilities (v1) ---
  uint32_t     api_version;       // PB_HOST_API_VERSION
  const char*  board_name;        // e.g. "reterminal_sticky"
  const char*  chip_arch;         // e.g. "esp32s3"
  uint32_t     capabilities;      // Bitmask of PB_CAP_*
  uint16_t     screen_width;
  uint16_t     screen_height;
  PbWakeReason wake_reason;
  const char*  app_id;            // Active app's ID (e.g. "com.pocketbuddy.reader")
  uint8_t      font_size_preset;  // Global Base OS font size preset (1=Small, 2=Med, 3=Large)

  // --- Display & Typography (v1, Base OS enforces panel safety) ---
  void         (*clear)(PbColor color);
  void         (*draw_pixel)(int16_t x, int16_t y, PbColor color);
  void         (*draw_line)(int16_t x0, int16_t y0, int16_t x1, int16_t y1, PbColor color);
  void         (*draw_rect)(int16_t x, int16_t y, int16_t w, int16_t h, PbColor color);
  void         (*fill_rect)(int16_t x, int16_t y, int16_t w, int16_t h, PbColor color);
  void         (*draw_text)(int16_t x, int16_t y, const char* text, uint8_t size, PbColor color);
  PbTextBounds (*measure_text)(const char* text, uint8_t size);
  void         (*refresh)(bool force_full);

  // --- Input & Timing (v1) ---
  PbEvent  (*poll_event)(void);
  PbEvent  (*wait_event)(uint32_t timeout_ms);  // Light-sleeps while idle
  uint32_t (*millis)(void);
  void     (*delay_ms)(uint32_t ms);

  // --- Storage (v1) ---
  PbFileHandle* (*file_open)(const char* path, const char* mode);
  size_t        (*file_read)(PbFileHandle* f, void* dst, size_t len);
  size_t        (*file_write)(PbFileHandle* f, const void* src, size_t len);
  bool          (*file_seek)(PbFileHandle* f, size_t offset);
  size_t        (*file_size)(PbFileHandle* f);
  void          (*file_close)(PbFileHandle* f);
  bool          (*file_exists)(const char* path);
  bool          (*mkdir)(const char* path);

  // --- Memory (v1, PSRAM-backed) ---
  void* (*psram_alloc)(size_t bytes);
  void  (*psram_free)(void* ptr);

  // --- Power, Sensors & Logging (v1) ---
  PbBattery      (*read_battery)(void);
  PbTempHumidity (*read_temp_humidity)(void);
  void           (*set_sleep_callback)(PbSleepCallback cb, void* user_ctx);
  void           (*request_sleep)(void);
  void           (*log)(const char* tag, const char* msg);

  // --- Versioned Extension Sub-Tables (v1 slots; ui & zip populated in v2) ---
  const PbUiApi*  ui;
  const PbZipApi* zip;
  const PbNetApi* net;

  // --- Directory Iteration (appended in v2) ---
  PbDirHandle* (*dir_open)(const char* path);
  bool         (*dir_next)(PbDirHandle* dir, PbDirEntry* out);
  void         (*dir_close)(PbDirHandle* dir);

  // --- Touch & Clock (appended in v4) ---
  bool    (*poll_touch)(PbTouchEvent* out);
  int64_t (*get_unix_time)(void);
  bool    (*get_local_time)(PbDateTime* out);

  // --- File Deletion (appended in v5) ---
  bool    (*file_remove)(const char* path);

  // --- Raw DEFLATE decompression (appended in v7) ---
  // Inflates a raw deflate stream (no zlib/gzip header) into dst. Tolerates streams that end
  // on a flush boundary without a final block (e.g. dictzip chunks). Returns bytes written,
  // or 0 on error.
  size_t  (*inflate_raw)(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap);

  // --- 6-Axis IMU & PWM Buzzer (appended in v8) ---
  // IMU boots in standby to save battery; call imu_set_enabled(true) before reading
  // and imu_set_enabled(false) when done (Base OS also powers it down on app exit/sleep).
  bool (*imu_set_enabled)(bool enabled);
  bool (*imu_read)(PbImuSample* out);
  // Plays a non-blocking PWM tone. duration_ms=0 plays until buzzer_stop(). volume_pct: 0..100.
  void (*buzzer_tone)(uint32_t freq_hz, uint32_t duration_ms, uint8_t volume_pct);
  void (*buzzer_stop)(void);

  // --- Screen Rotation (appended in v9) ---
  // Logical rotation relative to upright portrait:
  //   0 = Portrait (0 deg), 1 = Landscape (90 deg CW),
  //   2 = Portrait (180 deg), 3 = Landscape (270 deg CW).
  // Calling set_rotation() updates screen_width/screen_height and remaps touch coordinates.
  uint8_t (*get_rotation)(void);
  void    (*set_rotation)(uint8_t rot);
} PbHostApi;

// Symbol exported by Base OS to external .elf apps via esp_elf_register_symbol().
const PbHostApi* pb_get_host_api(void);

#ifdef __cplusplus
}
#endif
