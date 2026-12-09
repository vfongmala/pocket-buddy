# pocket-buddy Roadmap

Aligned with the full ecosystem spec in [pocket-buddy-spec.md](../../../docs/pocket-buddy-spec.md).

## Vision

1. **Standalone Base OS (`pocket-buddy`)**: Owns hardware (`BoardHal`), power management, settings, Wi-Fi, dual-slot OTA, and an ELF loader exposing a layered, versioned C `HostApi`. Boots cleanly with zero apps and even with no microSD inserted.
2. **External Installable Apps (`pocket-buddy-apps`)**: Multi-arch native `.elf` bundles (`/apps/<app-id>/`) built against `HostApi`. The **E-Reader** and every other feature (Room Monitor, Smart Home, World Clock, Timer) run as external installable apps from day one.
3. **Ecosystem**: Static public hub (`pocket-buddy-hub`) for OTA & community apps, Native Android companion (`pocket-buddy-android`), and user-hosted **OPDS + KOSync** for books & two-way reading progress.

```text
+---------------------------------------------------------------+
|  External Apps on microSD (/apps/<app-id>/bin/esp32s3.elf)    |
|  - E-Reader, Room Monitor, Smart Home, World Clock, Timer     |
|  - Talk ONLY to layered versioned C HostApi                   |
+---------------------------------------------------------------+
                              |  Stable C struct of function pointers
                              v  (Core v1 + versioned ui/zip/net tables)
+---------------------------------------------------------------+
|  Base Firmware (Internal Flash: ota_0 / ota_1 / nvs / littlefs)|
|  - Launcher, Settings, Connect Mode (HTTP/Web UI), Dual OTA   |
|  - Dynamic ELF Loader (espressif/elf_loader, IRAM .text)      |
|  - BoardHal: Display | Input | SD | Power/Sleep | I2C | Wi-Fi |
+---------------------------------------------------------------+
                              |
                              v
+---------------------------------------------------------------+
|  Hardware (reTerminal Sticky first; extensible to Xteink etc.)|
+---------------------------------------------------------------+
```

> **ESP32-S3 memory note:** PSRAM (8MB) is data-only; `.elf` executable code (`.text`) runs from internal IRAM (~100-150 KB free). Heavy shared subsystems (font rendering, UI widgets, ZIP/inflate, HTTP/HTTPS) therefore live in Base OS behind `HostApi`, keeping `.elf` apps small and fast.

## Phased Build Plan

### Phase 0: Toolchain & Bring-up Skeleton
- [x] `platformio.ini` (`pioarduino` + Arduino framework) + `pins.h` + `holdPowerRails()`
- [x] Build, flash, and verify USB serial heartbeat + PSRAM/flash report on Sticky

### Phase 1A: Hardware Bring-up (`BoardHal` for reTerminal Sticky)
- [x] Define internal `BoardHal` interface + `boards/reterminal_sticky/` implementation
- [x] Display (`GxEPD2` SSD1677): safe SPI bus init (SD CS deselected), full refresh, safe partial refresh (built-in waveforms only, forced full clear every ~10 partials)
- [x] Input: debounced 3 physical buttons (`BTN_OK_PWR`, `BTN_UP`, `BTN_DOWN`) mapped to logical events (`UP`, `DOWN`, `CONFIRM`, `BACK`, `LONG_PRESS`)
- [x] Battery: read `BQ27220` fuel gauge over `Wire1` (SDA=1, SCL=0) for % and voltage
- [x] Storage: mount FAT32/MBR microSD sharing SPI bus with EPD (clean CS arbitration)
- [x] Power: light sleep between interactions, deep sleep on timeout/power button, software power-off via `PWR_HOLD`/`PWR_LOCK`

### Phase 1B: Base OS + Dynamic ELF Loader
- [x] Internal flash partition table (`nvs`, `otadata`, `ota_0`, `ota_1`, `spiffs`/LittleFS)
- [x] Direct `StickySsd1677` driver (Seeed Sticky `0xFF` fast DU / `0xF7` full sequences + `0x24`/`0x26` RAM sync, removing `GxEPD2`)
- [x] Base OS Settings in NVS (screen timeout, font size, sleep wallpaper choice) + built-in bitmap fallback font in flash (boots cleanly with no SD card)
- [x] Minimal Launcher scanning `/apps/<app-id>/manifest.json` on microSD (with clean empty state when 0 apps installed)
- [x] Define `HostApi` Core v1 C header (`include/host_api.h`: metadata/capabilities, display & text, logical input, scoped SD/config I/O, PSRAM allocator, battery/sleep hook, SHT40 sensor)
- [x] Vendor/adapt `espressif/elf_loader` into `lib/elf_loader/` and load `.elf` into PSRAM (streaming from SD)
- [x] App lifecycle: `on_sleep()` hook, sleep wallpaper, auto-resume `last_app_id` after deep sleep, and RTC crash-loop guard back to Launcher

### Phase 1C: First External `.elf` Apps (Proof of SDK)
- [x] Create `pocket-buddy-apps` repo & link as submodule under `apps/pocket-buddy-apps`
- [x] Build & run `com.pocketbuddy.hello` (minimal `.elf` app verifying draw, input, exit)
- [x] Build & run `com.pocketbuddy.room` (SHT40 temp/humidity over `HostApi`, verifying capability checks & sleep resume)

### Phase 2: E-Reader App v1 (Boss Fight)
- [x] Upgrade Base OS text engine behind `HostApi`: `.ttf` rasteriser + PSRAM glyph cache (`/fonts/*.ttf`, arbitrary font sizes, app-selectable via `host->ui->set_font()`)
- [x] Add versioned `HostApi` extension sub-tables: `host->zip` (PSRAM inflate), `host->ui` (TTF text, 1-bit dithered images, header, list, progress bar, footer), and directory iteration (`dir_open`/`dir_next`/`dir_close`)
- [x] Build `com.pocketbuddy.reader` as an external `.elf`/`.pba` app in `pocket-buddy-apps`: parse `.epub` (ZIP + XHTML + inline images) and `.txt` from `/books/` in PSRAM, word wrap, pagination, in-app font & size settings, chapter jump, and persistent position across sleep/power cycles
- [ ] Milestone: two weeks of daily reading on `pocket-buddy`

### Phase 3: Connectivity, Local HTTP/Web UI & Dual-Slot OTA
- [x] Wi-Fi STA + SoftAP (`PocketBuddy-XXXX`) fallback + mDNS (`pocket-buddy.local`) Connect Mode screen
- [x] Local REST API + built-in Browser Web UI (`/api/info`, `/api/apps`, `/api/upload`, `/api/wifi`)
- [x] `.pba` ZIP bundle installer/uninstaller (validates `min_host_api`, `requires`, chip arch; PSRAM-backed `miniz` inflate)
- [x] QR code on Connect Mode screen + `/api/settings` & `/api/ota` endpoints
- [x] Dual-slot OTA with automatic rollback (`esp_ota_mark_app_valid_cancel_rollback()`), supporting both Online Pull (`pocket-buddy-hub` with SHA-256) and local HTTP push
- [x] Create `pocket-buddy-hub` public repo (GitHub Pages `firmware.json`, `apps.json`, and ESP Web Tools Web Serial initial flasher)

### Phase 4: OPDS + KOSync & Android Companion App
- [x] Add `host->net` (on-demand Wi-Fi + HTTP/HTTPS streaming client + KOReader partial-MD5) to `HostApi` v3
- [x] Deploy personal OPDS + KOSync server (BookOrbit Docker Compose stack under `server/`)
- [x] Add OPDS book downloads and two-way KOSync (`pb:v1:spine=N:blk=B:off=C` + `percentage` fallback) to `com.pocketbuddy.reader`
- [ ] Create `pocket-buddy-android` repo (Native Kotlin + Jetpack Compose): Sticky Device/App Manager + Readium Kotlin EPUB reader with two-way KOSync
- [ ] Milestone: finish a chapter on Android, continue mid-sentence on Sticky

### Phase 5: Community Ecosystem & Hardware Expansion
- [ ] Publish community app template repo + GitHub Actions multi-arch `.pba` build workflow + `HostApi` docs
- [ ] Build extra first-party apps: Smart Home Controller (Home Assistant + `settings_schema`), World Clock, Timer / Pomodoro
- [ ] Add GT911 touch, LSM6DS3TR-C IMU, and PWM buzzer to `BoardHal` + `HostApi`
- [ ] Port `BoardHal` to a second ESP32 e-ink device (e.g. Xteink, referencing `FreeInk SDK`)
