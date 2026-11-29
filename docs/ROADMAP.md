# pocket-buddy Roadmap

## Vision

1. **Base firmware (Pocket OS)**: owns the hardware (display, input, storage, battery/sleep, launcher) and exposes a small, stable C API (`HostApi`).
2. **Installable apps**: users drop compiled apps onto the microSD (e.g. `/apps/*.elf`) and launch them from the base firmware without reflashing.
3. **First built-in app (Boss fight)**: a daily-driver EPUB reader.

## Architecture: Base Firmware + Installable Apps

Think of it like Android's OS + APK boundary, scaled down to an ESP32-S3:

```text
+---------------------------------------------------------------+
|  Installable Apps on microSD (/apps/*.elf)                    |
|  - Only talk to HostApi (draw, input, storage, sleep, exit)   |
+---------------------------------------------------------------+
                              |  Stable C struct of function pointers
                              v  (similar to CrossNext's sticky_app_api.h)
+---------------------------------------------------------------+
|  Base Firmware (Flash)                                        |
|  - Launcher & App Loader (ELF loader into PSRAM/IRAM)         |
|  - Built-in EPUB Reader                                       |
|  - Hardware Abstraction: Display | Input | SD | Power | I2C   |
+---------------------------------------------------------------+
                              |
                              v
+---------------------------------------------------------------+
|  reTerminal Sticky Hardware (ESP32-S3R8 + SSD1677 + Periph.)  |
+---------------------------------------------------------------+
```

### Why design the HostApi early, but build the ELF loader later?

- Building a dynamic ELF loader on ESP32-S3 is a real systems project (relocations, instruction cache flush, IRAM vs PSRAM execution).
- If we separate **Hardware Services** from **App Screens** right from Phase 1 (behind a clean `HostApi` interface), every built-in screen we write (Reader, Battery Monitor, Settings) is already shaped like an app.
- Once the base firmware and reader work reliably (Phase 5), adding the ELF loader (Phase 6) plugs straight into that same `HostApi` without rewriting the OS.

## Phased Build Plan

### Phase 0: Bring-up (Current)
- [x] `platformio.ini` + `pins.h` + `holdPowerRails()`
- [ ] Build, flash, and verify USB serial heartbeat + PSRAM/flash report

### Phase 1: Display (SPI + SSD1677)
- [ ] Deselect SD CS / power EPD rail safely
- [ ] Full refresh with `GxEPD2`
- [ ] Safe partial refresh (built-in waveforms only, forced full clear every ~10 partials)
- [ ] Wrap drawing primitives behind a clean `DisplayService`

### Phase 2: Input & Battery (GPIO + I2C)
- [ ] Read 3 physical buttons (`BTN_OK_PWR`, `BTN_UP`, `BTN_DOWN`) with debouncing
- [ ] Read `BQ27220` fuel gauge over `Wire1` (SDA=1, SCL=0) for battery % and voltage

### Phase 3: Storage (SPI microSD)
- [ ] Mount FAT32/MBR microSD sharing SPI bus with EPD (clean CS arbitration)
- [ ] List files, read a `.txt` book, paginate, and turn pages with buttons

### Phase 4: Power Management (Deep Sleep)
- [ ] Deep sleep between page turns, wake on button press
- [ ] Persist reading state across power cycles
- [ ] Software power-off by releasing `PWR_HOLD` / `PWR_LOCK`

### Phase 5: Boss Fight (EPUB Reader)
- [ ] Parse real EPUB (zip + XHTML) using 8MB PSRAM
- [ ] Word wrap, pagination, readable 800x480 typography
- [ ] Two weeks of daily reading on `pocket-buddy`

### Phase 6: Base OS + Installable Apps
- [ ] Finalise versioned C `HostApi` struct (inspired by `CrossNext-for-Sticky`'s `sticky_app_api.h`)
- [ ] Simple launcher scanning `/apps/` on microSD
- [ ] Dynamic ELF loader (referencing `CrossNext-for-Sticky/lib/elf_loader`) + sample "Hello App" `.elf`

### Phase 7: Bonus Peripherals (only after Phase 5)
- [ ] SHT40 temp/humidity sensor (I2C `Wire1`)
- [ ] GT911 touchscreen tap/swipe zones (I2C `Wire`)
- [ ] LSM6DS3TR-C 6-axis IMU tilt-to-turn (I2C `Wire1` + interrupts)
- [ ] Buzzer feedback (LEDC PWM, GPIO 48)
- [ ] Wi-Fi / KOSync progress sync
