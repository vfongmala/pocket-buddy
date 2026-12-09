#pragma once

#include "StickySsd1677.h"
#include "board_hal.h"

namespace pocketbuddy {

class StickyBoard final : public BoardHal {
 public:
  StickyBoard();

  bool        init() override;
  const char* boardName() const override { return "reterminal_sticky"; }
  const char* chipArch() const override { return "esp32s3"; }
  uint32_t    capabilities() const override;
  uint16_t    screenWidth() const override;
  uint16_t    screenHeight() const override;

  Adafruit_GFX& gfx() override { return display_; }
  void          clearBuffer() override;
  void          refresh(bool forceFull = false) override;
  uint8_t       partialRefreshCount() const override { return partial_count_; }
  uint8_t       maxPartialBeforeFull() const override { return kMaxPartialBeforeFull; }

  LogicalEvent     pollEvent() override;
  BatteryInfo      readBattery() override;
  TempHumidityInfo readTempHumidity() override;

  void   prepareSdSpi() override;
  bool   mountSd() override;
  void   unmountSd() override;
  bool   isSdMounted() const override { return sd_mounted_; }
  size_t listSdRoot(SdFileEntry* out, size_t maxEntries) override;

  void       enterLightSleep(uint32_t maxMs) override;
  void       enterDeepSleep() override;
  void       powerOff() override;
  WakeReason wakeReason() const override { return wake_reason_; }

 private:
  static constexpr uint8_t  kMaxPartialBeforeFull = 10;
  static constexpr uint32_t kSpiClockHz           = 10000000;  // 10 MHz safe for shared EPD + SD bus
  static constexpr uint32_t kReleaseDebounceMs    = 15;
  static constexpr uint32_t kBackHoldMs           = 600;
  static constexpr uint32_t kSleepHoldMs          = 1200;
  static constexpr uint32_t kPowerOffHoldMs       = 3000;

  struct ButtonTracker {
    int8_t            pin              = -1;
    volatile bool     isr_latched      = false;
    volatile uint32_t isr_last_us      = 0;
    bool              stable_pressed   = false;
    bool              long_fired       = false;
    uint32_t          press_start_ms   = 0;
    uint32_t          release_start_ms = 0;
  };

  void deselectAllSpi();
  void attachButtonInterrupts();
  bool readBq27220Reg16(uint8_t reg, uint16_t& out);
  bool anyButtonPressed() const;
  bool anyButtonLatched() const;

  StickySsd1677 display_;

  ButtonTracker btn_ok_;
  ButtonTracker btn_up_;
  ButtonTracker btn_down_;

  WakeReason wake_reason_           = WakeReason::ColdBoot;
  uint8_t    partial_count_         = 0;
  bool       has_done_full_refresh_ = false;
  bool       sd_mounted_            = false;
  bool       i2c_sensors_ready_     = false;
};

}  // namespace pocketbuddy
