#pragma once

#include "StickySsd1677.h"
#include "board_hal.h"

#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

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
  uint8_t     rotation() const override { return logical_rot_; }
  void        setRotation(uint8_t rot) override;
  void        setAutoRotation(bool enabled) override { auto_rot_enabled_ = enabled; }
  bool        isAutoRotationEnabled() const override { return auto_rot_enabled_; }
  bool        updateAutoRotation(bool enabled) override;

  Adafruit_GFX& gfx() override { return display_; }
  void          clearBuffer() override;
  void          refresh(bool forceFull = false) override;
  uint8_t       partialRefreshCount() const override { return partial_count_; }
  uint8_t       maxPartialBeforeFull() const override { return kMaxPartialBeforeFull; }
  size_t        framebufferSize() const override { return StickySsd1677::kBufferSize; }
  bool          copyFramebufferOut(uint8_t* dst, size_t len) const override;
  bool          copyFramebufferIn(const uint8_t* src, size_t len) override;

  LogicalEvent     pollEvent() override;
  bool             pollTouch(TouchEvent& out) override;
  bool             isTouchReady() const override { return touch_addr_ != 0; }
  bool             isTouchPressed() const override { return touch_pressed_; }
  bool             hasPendingTouchActivity() const override;
  void             waitForActivity(uint32_t timeoutMs) override;
  void             setPowerSaving(bool enabled) override;
  BatteryInfo      readBattery() override;
  TempHumidityInfo readTempHumidity() override;
  bool             isRtcReady() const override { return rtc_ready_; }
  bool             readRtcUtc(time_t& outUtc) override;
  bool             writeRtcUtc(time_t utc) override;
  bool             isImuReady() const override { return imu_ready_; }
  bool             setImuEnabled(bool enabled) override;
  bool             readImu(ImuSample& out) override;
  void             buzzerTone(uint32_t freqHz, uint32_t durationMs = 0, uint8_t volumePct = 50) override;
  void             buzzerStop() override;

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
  static constexpr uint32_t kConfirmMaxHoldMs     = 400;
  static constexpr uint32_t kBackHoldMs           = 600;
  static constexpr uint32_t kWakeConfirmHoldMs    = 550;
  static constexpr uint32_t kSleepHoldMs          = 800;
  static constexpr uint32_t kPowerOffHoldMs       = 6000;
  static constexpr int16_t  kTouchTapSlopPx       = 28;
  static constexpr int16_t  kTouchSwipeMinPx      = 48;
  static constexpr uint32_t kTouchLongPressMs     = 550;
  static constexpr uint8_t  kTouchFastReadRetries = 3;
  static constexpr uint32_t kLowPowerCpuMhz       = 80;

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
  void attachTouchInterrupt();
  void initTouch();
  void initRtc();
  void initImu();
  void initBuzzer();
  void deinitBuzzer();
  bool imuWriteReg(uint8_t reg, uint8_t val);
  bool imuReadRegs(uint8_t reg, uint8_t* buf, uint8_t len);
  bool gt911ReadReg(uint16_t reg, uint8_t* buf, uint8_t len);
  void gt911ClearStatus();
  bool readBq27220Reg16(uint8_t reg, uint16_t& out);
  bool anyButtonPressed() const;
  bool anyButtonLatched() const;

  StickySsd1677 display_;

  ButtonTracker btn_ok_;
  ButtonTracker btn_up_;
  ButtonTracker btn_down_;

  WakeReason wake_reason_           = WakeReason::ColdBoot;
  uint8_t    partial_count_         = 0;
  uint8_t    logical_rot_           = 0;
  bool       auto_rot_enabled_      = false;
  uint8_t    auto_rot_candidate_    = 0;
  uint32_t   auto_rot_since_ms_     = 0;
  uint32_t   auto_rot_last_poll_ms_ = 0;
  bool       has_done_full_refresh_ = false;
  bool       sd_mounted_            = false;
  bool       i2c_sensors_ready_     = false;
  bool       rtc_ready_             = false;
  bool       imu_ready_             = false;
  bool       imu_enabled_           = false;
  bool       buzzer_ready_          = false;
  esp_timer_handle_t buzzer_timer_  = nullptr;
  bool       ignore_ok_until_up_    = false;
  uint8_t    touch_addr_            = 0;
  bool       touch_pressed_         = false;
  bool       touch_moved_long_      = false;
  bool       touch_moved_tap_       = false;
  bool       touch_long_fired_      = false;
  uint8_t    touch_read_failures_   = 0;
  uint32_t   touch_down_ms_         = 0;
  int16_t    touch_down_x_          = 0;
  int16_t    touch_down_y_          = 0;
  int16_t    touch_last_x_          = 0;
  int16_t    touch_last_y_          = 0;
  volatile bool      touch_irq_pending_ = false;
  SemaphoreHandle_t  activity_sem_      = nullptr;
  StaticSemaphore_t  activity_sem_buf_{};
  uint32_t           normal_cpu_mhz_    = 240;
  bool               low_power_cpu_     = false;
};

}  // namespace pocketbuddy
