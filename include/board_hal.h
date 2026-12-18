#pragma once

#include <Adafruit_GFX.h>
#include <cstddef>
#include <cstdint>
#include <ctime>

namespace pocketbuddy {

constexpr uint16_t kColorBlack = 0x0000;
constexpr uint16_t kColorWhite = 0xFFFF;

// Hardware capability flags exposed by each BoardHal implementation.
enum BoardCapabilities : uint32_t {
  CAP_NONE          = 0,
  CAP_SD            = 1u << 0,
  CAP_TOUCH         = 1u << 1,
  CAP_TEMP_HUMIDITY = 1u << 2,
  CAP_IMU           = 1u << 3,
  CAP_BUZZER        = 1u << 4,
  CAP_MIC           = 1u << 5,
  CAP_WIFI          = 1u << 6,
};

// Hardware-agnostic logical navigation & power events.
enum class LogicalEvent : uint8_t {
  None = 0,
  Up,
  Down,
  Confirm,
  Back,
  PowerSleep,
  PowerOff,
};

inline const char* logicalEventName(LogicalEvent ev) {
  switch (ev) {
    case LogicalEvent::Up:         return "UP";
    case LogicalEvent::Down:       return "DOWN";
    case LogicalEvent::Confirm:    return "CONFIRM";
    case LogicalEvent::Back:       return "BACK";
    case LogicalEvent::PowerSleep: return "POWER_SLEEP";
    case LogicalEvent::PowerOff:   return "POWER_OFF";
    case LogicalEvent::None:
    default:                       return "NONE";
  }
}

enum class WakeReason : uint8_t {
  ColdBoot = 0,
  ButtonWake,
  TimerWake,
};

inline const char* wakeReasonName(WakeReason reason) {
  switch (reason) {
    case WakeReason::ButtonWake: return "WAKE";
    case WakeReason::TimerWake:  return "TIMER";
    case WakeReason::ColdBoot:
    default:                     return "COLD";
  }
}

struct BatteryInfo {
  int8_t   percent    = -1;     // 0..100, or -1 if unavailable
  uint16_t voltage_mv = 0;
  int16_t  current_ma = 0;
  bool     charging   = false;
  bool     valid      = false;
};

struct TempHumidityInfo {
  float temperature_c = 0.0f;
  float humidity_rh   = 0.0f;
  bool  valid         = false;
};

struct ImuSample {
  float ax    = 0.0f;  // Acceleration in g
  float ay    = 0.0f;
  float az    = 0.0f;
  float gx    = 0.0f;  // Angular velocity in deg/s
  float gy    = 0.0f;
  float gz    = 0.0f;
  bool  valid = false;
};

struct SdFileEntry {
  char     name[64]   = {};
  uint32_t size_bytes = 0;
  bool     is_dir     = false;
};

enum class TouchGesture : uint8_t {
  None = 0,
  Tap,
  LongPress,
  SwipeLeft,
  SwipeRight,
  SwipeUp,
  SwipeDown,
};

struct TouchEvent {
  TouchGesture gesture = TouchGesture::None;
  int16_t      x       = 0;
  int16_t      y       = 0;
  int16_t      start_x = 0;
  int16_t      start_y = 0;
};

// Portable hardware abstraction implemented once per supported ESP32 board.
class BoardHal {
 public:
  virtual ~BoardHal() = default;

  virtual bool        init() = 0;
  virtual const char* boardName() const = 0;
  virtual const char* chipArch() const = 0;
  virtual uint32_t    capabilities() const = 0;
  virtual uint16_t    screenWidth() const = 0;
  virtual uint16_t    screenHeight() const = 0;
  virtual uint8_t     rotation() const { return 0; }
  virtual void        setRotation(uint8_t rot) { (void)rot; }
  virtual void        setAutoRotation(bool enabled) { (void)enabled; }
  virtual bool        isAutoRotationEnabled() const { return false; }
  virtual bool        updateAutoRotation(bool enabled) {
    (void)enabled;
    return false;
  }
  bool                updateAutoRotation() { return updateAutoRotation(isAutoRotationEnabled()); }

  // Display (Phase 1A exposes Adafruit_GFX; Phase 1B wraps behind HostApi).
  virtual Adafruit_GFX& gfx() = 0;
  virtual void          clearBuffer() = 0;
  virtual void          refresh(bool forceFull = false) = 0;
  virtual uint8_t       partialRefreshCount() const = 0;
  virtual uint8_t       maxPartialBeforeFull() const = 0;
  virtual size_t        framebufferSize() const { return 0; }
  virtual bool          copyFramebufferOut(uint8_t* dst, size_t len) const {
    (void)dst;
    (void)len;
    return false;
  }
  virtual bool          copyFramebufferIn(const uint8_t* src, size_t len) {
    (void)src;
    (void)len;
    return false;
  }

  // Input
  virtual LogicalEvent pollEvent() = 0;
  virtual bool         pollTouch(TouchEvent& out) {
    out = TouchEvent{};
    return false;
  }
  virtual bool         isTouchReady() const { return false; }
  virtual bool         isTouchPressed() const { return false; }
  virtual bool         hasPendingTouchActivity() const { return false; }
  virtual void         waitForActivity(uint32_t timeoutMs) {
    (void)timeoutMs;
  }
  virtual void         setPowerSaving(bool enabled) {
    (void)enabled;
  }

  // Battery, Sensors & RTC
  virtual BatteryInfo      readBattery() = 0;
  virtual TempHumidityInfo readTempHumidity() = 0;
  virtual bool             isRtcReady() const { return false; }
  virtual bool             readRtcUtc(time_t& outUtc) {
    (void)outUtc;
    return false;
  }
  virtual bool             writeRtcUtc(time_t utc) {
    (void)utc;
    return false;
  }
  virtual bool             isImuReady() const { return false; }
  virtual bool             setImuEnabled(bool enabled) {
    (void)enabled;
    return false;
  }
  virtual bool             readImu(ImuSample& out) {
    out = ImuSample{};
    return false;
  }
  virtual void             buzzerTone(uint32_t freqHz, uint32_t durationMs = 0, uint8_t volumePct = 50) {
    (void)freqHz;
    (void)durationMs;
    (void)volumePct;
  }
  virtual void             buzzerStop() {}

  // Storage (microSD)
  virtual void   prepareSdSpi() = 0;
  virtual bool   mountSd() = 0;
  virtual void   unmountSd() = 0;
  virtual bool   isSdMounted() const = 0;
  virtual size_t listSdRoot(SdFileEntry* out, size_t maxEntries) = 0;

  // Power management
  virtual void       enterLightSleep(uint32_t maxMs) = 0;
  virtual void       enterDeepSleep() = 0;
  virtual void       powerOff() = 0;
  virtual WakeReason wakeReason() const = 0;
};

// Returns the compile-time selected BoardHal singleton.
BoardHal& getBoard();

}  // namespace pocketbuddy
