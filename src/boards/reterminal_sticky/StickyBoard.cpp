#include "StickyBoard.h"

#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <Wire.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <sys/time.h>

#include "pins.h"

namespace pocketbuddy {

namespace {

constexpr uint8_t kBq27220VoltageReg = 0x08;  // mV (u16 LE)
constexpr uint8_t kBq27220CurrentReg = 0x0C;  // mA (i16 LE)
constexpr uint8_t kBq27220SocReg     = 0x2C;  // %  (u16 LE)
constexpr uint8_t kSht40MeasureHigh  = 0xFD;  // High-precision temp/humidity

constexpr uint8_t  kPcf8563Ctrl1Reg   = 0x00;
constexpr uint8_t  kPcf8563TimeReg    = 0x02;
constexpr uint8_t  kPcf8563ClkoutReg  = 0x0D;
constexpr uint8_t  kPcf8563VlFlag     = 0x80;
constexpr uint8_t  kGt911AltAddr      = 0x14;
constexpr uint16_t kGt911StatusReg    = 0x814E;
constexpr uint16_t kGt911PointsReg    = 0x8150;
constexpr time_t   kMinValidUtc       = 1704067200;  // 2024-01-01 00:00:00 UTC

// LSM6DS3TR-C 6-axis IMU (I2C1 0x6A)
constexpr uint8_t  kLsm6WhoAmIReg     = 0x0F;
constexpr uint8_t  kLsm6WhoAmIVal     = 0x6A;
constexpr uint8_t  kLsm6Ctrl1XlReg    = 0x10;
constexpr uint8_t  kLsm6Ctrl2GReg     = 0x11;
constexpr uint8_t  kLsm6Ctrl3CReg     = 0x12;
constexpr uint8_t  kLsm6OutXLGReg     = 0x22;  // 12 contiguous bytes: gyro (6) + accel (6)
constexpr uint8_t  kLsm6Ctrl1Xl104Hz  = 0x40;  // 104 Hz, +/-2g
constexpr uint8_t  kLsm6Ctrl2G104Hz   = 0x40;  // 104 Hz, +/-245 dps
constexpr uint8_t  kLsm6Ctrl3BduInc   = 0x44;  // BDU=1, IF_INC=1
constexpr float    kLsm6AccelScale    = 0.061f / 1000.0f;  // g/LSB at +/-2g
constexpr float    kLsm6GyroScale     = 8.75f / 1000.0f;   // dps/LSB at +/-245 dps

// LEDC PWM buzzer (GPIO 48)
constexpr uint8_t  kBuzzerLedcBits    = 10;
constexpr uint32_t kBuzzerBaseFreqHz  = 2000;

void onBuzzerTimer(void* arg) {
  auto* board = static_cast<StickyBoard*>(arg);
  if (board != nullptr) {
    board->buzzerStop();
  }
}

uint8_t bcdToDec(uint8_t v) {
  return static_cast<uint8_t>((v >> 4) * 10u + (v & 0x0Fu));
}

uint8_t decToBcd(uint8_t v) {
  return static_cast<uint8_t>(((v / 10u) << 4) | (v % 10u));
}

int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= (m <= 2);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

const char* gestureName(TouchGesture g) {
  switch (g) {
    case TouchGesture::Tap:        return "TAP";
    case TouchGesture::LongPress:  return "LONG_PRESS";
    case TouchGesture::SwipeLeft:  return "SWIPE_LEFT";
    case TouchGesture::SwipeRight: return "SWIPE_RIGHT";
    case TouchGesture::SwipeUp:    return "SWIPE_UP";
    case TouchGesture::SwipeDown:  return "SWIPE_DOWN";
    default:                       return "NONE";
  }
}

uint8_t sht40Crc8(uint8_t b0, uint8_t b1) {
  uint8_t crc = 0xFF;
  for (uint8_t byte : {b0, b1}) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x31) : static_cast<uint8_t>(crc << 1);
    }
  }
  return crc;
}

void releaseGpioHold(int8_t pin) {
  if (pin >= 0) {
    gpio_hold_dis(static_cast<gpio_num_t>(pin));
  }
}

struct ButtonIsrCtx {
  volatile bool*     latched;
  volatile uint32_t* last_us;
  SemaphoreHandle_t* sem;
};

struct TouchIsrCtx {
  volatile bool*     pending;
  SemaphoreHandle_t* sem;
};

ButtonIsrCtx g_ok_isr_ctx{};
ButtonIsrCtx g_up_isr_ctx{};
ButtonIsrCtx g_down_isr_ctx{};
TouchIsrCtx  g_touch_isr_ctx{};

void IRAM_ATTR onButtonFalling(void* arg) {
  auto* ctx = static_cast<ButtonIsrCtx*>(arg);
  const uint32_t nowUs = static_cast<uint32_t>(esp_timer_get_time());
  // 40 ms ISR lockout filters switch contact bounce without dropping fast clicks.
  if (!(*ctx->latched) && (nowUs - *ctx->last_us) >= 40000u) {
    *ctx->latched = true;
    *ctx->last_us = nowUs;
  }
  if (ctx->sem != nullptr && *ctx->sem != nullptr) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(*ctx->sem, &woken);
    if (woken == pdTRUE) {
      portYIELD_FROM_ISR();
    }
  }
}

void IRAM_ATTR onTouchEdge(void* arg) {
  auto* ctx = static_cast<TouchIsrCtx*>(arg);
  *ctx->pending = true;
  if (ctx->sem != nullptr && *ctx->sem != nullptr) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(*ctx->sem, &woken);
    if (woken == pdTRUE) {
      portYIELD_FROM_ISR();
    }
  }
}

const char* eventName(LogicalEvent ev) {
  switch (ev) {
    case LogicalEvent::Up:         return "UP";
    case LogicalEvent::Down:       return "DOWN";
    case LogicalEvent::Confirm:    return "CONFIRM";
    case LogicalEvent::Back:       return "BACK";
    case LogicalEvent::PowerSleep: return "SLEEP";
    case LogicalEvent::PowerOff:   return "POWER_OFF";
    default:                       return "NONE";
  }
}

}  // namespace

StickyBoard::StickyBoard()
    : display_(SPI,
               StickyPins::EPD_CS,
               StickyPins::EPD_DC,
               StickyPins::EPD_RST,
               StickyPins::EPD_BUSY) {
  btn_ok_.pin   = StickyPins::BTN_OK_PWR;
  btn_up_.pin   = StickyPins::BTN_UP;
  btn_down_.pin = StickyPins::BTN_DOWN;
}

uint32_t StickyBoard::capabilities() const {
  return CAP_SD | CAP_TOUCH | CAP_TEMP_HUMIDITY | CAP_IMU | CAP_BUZZER | CAP_MIC | CAP_WIFI;
}

uint16_t StickyBoard::screenWidth() const {
  return static_cast<uint16_t>(display_.width());
}

uint16_t StickyBoard::screenHeight() const {
  return static_cast<uint16_t>(display_.height());
}

void StickyBoard::setRotation(uint8_t rot) {
  rot &= 3u;
  if (rot == logical_rot_) {
    return;
  }
  logical_rot_ = rot;
  // Native SSD1677 panel is 800x480; GFX rot 3 is upright portrait (logical 0).
  display_.setRotation(static_cast<uint8_t>((3u - rot) & 3u));
  // Cancel any in-flight touch gesture so coordinates don't jump across rotations.
  touch_pressed_ = false;
  Serial.printf("[rot] set=%u (%ux%u)\n",
                static_cast<unsigned>(logical_rot_),
                static_cast<unsigned>(display_.width()),
                static_cast<unsigned>(display_.height()));
}

bool StickyBoard::updateAutoRotation(bool enabled) {
  if (!enabled || !imu_ready_) {
    auto_rot_since_ms_ = 0;
    return false;
  }
  if (!imu_enabled_) {
    setImuEnabled(true);
    return false;
  }
  const uint32_t now = millis();
  if ((now - auto_rot_last_poll_ms_) < 200u) {
    return false;
  }
  auto_rot_last_poll_ms_ = now;

  ImuSample s{};
  if (!readImu(s) || !s.valid) {
    return false;
  }
  // Ignore when lying flat (table/desk) so orientation stays locked.
  if (std::abs(s.az) > 0.78f) {
    auto_rot_since_ms_ = 0;
    return false;
  }

  int8_t candidate = -1;
  constexpr float kThresh = 0.60f;
  if (s.ay > kThresh && std::abs(s.ax) < 0.45f) {
    candidate = 0;  // Portrait 0 deg (top edge up)
  } else if (s.ax < -kThresh && std::abs(s.ay) < 0.45f) {
    candidate = 1;  // Landscape 90 deg CW (old left edge up)
  } else if (s.ay < -kThresh && std::abs(s.ax) < 0.45f) {
    candidate = 2;  // Portrait 180 deg (old bottom edge up)
  } else if (s.ax > kThresh && std::abs(s.ay) < 0.45f) {
    candidate = 3;  // Landscape 270 deg CW (old right edge up)
  }

  if (candidate < 0 || static_cast<uint8_t>(candidate) == logical_rot_) {
    auto_rot_since_ms_ = 0;
    return false;
  }
  if (auto_rot_since_ms_ == 0 || auto_rot_candidate_ != static_cast<uint8_t>(candidate)) {
    auto_rot_candidate_ = static_cast<uint8_t>(candidate);
    auto_rot_since_ms_  = now;
    return false;
  }
  if ((now - auto_rot_since_ms_) < 600u) {
    return false;
  }
  auto_rot_since_ms_ = 0;
  Serial.printf("[rot] auto -> %u (ax=%.2f ay=%.2f az=%.2f)\n",
                static_cast<unsigned>(auto_rot_candidate_),
                static_cast<double>(s.ax),
                static_cast<double>(s.ay),
                static_cast<double>(s.az));
  setRotation(auto_rot_candidate_);
  return true;
}

void StickyBoard::deselectAllSpi() {
  digitalWrite(StickyPins::EPD_CS, HIGH);
  digitalWrite(StickyPins::SD_CS, HIGH);
}

bool StickyBoard::init() {
  // 1. Latch battery power & charger first thing on boot.
  holdPowerRails();

  pinMode(StickyPins::BTN_OK_PWR, INPUT_PULLUP);
  pinMode(StickyPins::CHG_STATUS, INPUT_PULLUP);

  // Record wake reason before sleep state is modified.
  const esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
  switch (wakeCause) {
    case ESP_SLEEP_WAKEUP_EXT0:
    case ESP_SLEEP_WAKEUP_EXT1:
    case ESP_SLEEP_WAKEUP_GPIO:
      wake_reason_ = WakeReason::ButtonWake;
      break;
    case ESP_SLEEP_WAKEUP_TIMER:
      wake_reason_ = WakeReason::TimerWake;
      break;
    default:
      wake_reason_ = WakeReason::ColdBoot;
      break;
  }

  // Require holding OK for ~550ms on deep-sleep wake or battery cold boot to prevent
  // accidental pocket wakes/boots. Skip when USB is attached or on software restart.
  const bool usbPresent = (digitalRead(StickyPins::CHG_STATUS) == LOW);
  const bool isDeepWake = (wakeCause == ESP_SLEEP_WAKEUP_EXT0);
  const bool isBattColdBoot = (!usbPresent && wakeCause == ESP_SLEEP_WAKEUP_UNDEFINED &&
                               esp_reset_reason() == ESP_RST_POWERON);
  if (isDeepWake || isBattColdBoot) {
    const uint32_t holdStart = millis();
    bool heldLongEnough = true;
    while ((millis() - holdStart) < kWakeConfirmHoldMs) {
      if (digitalRead(StickyPins::BTN_OK_PWR) != LOW) {
        heldLongEnough = false;
        break;
      }
      delay(10);
    }
    if (!heldLongEnough) {
      if (isDeepWake) {
        gpio_hold_en(static_cast<gpio_num_t>(StickyPins::PWR_HOLD));
        gpio_hold_en(static_cast<gpio_num_t>(StickyPins::PWR_LOCK));
        gpio_hold_en(static_cast<gpio_num_t>(StickyPins::CHG_ENABLE));
        gpio_hold_en(static_cast<gpio_num_t>(StickyPins::TOUCH_EN));
        gpio_deep_sleep_hold_en();
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
        esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR), 0);
        esp_deep_sleep_start();
      } else {
        gpio_deep_sleep_hold_dis();
        releaseGpioHold(StickyPins::PWR_HOLD);
        releaseGpioHold(StickyPins::PWR_LOCK);
        digitalWrite(StickyPins::PWR_HOLD, LOW);
        digitalWrite(StickyPins::PWR_LOCK, LOW);
        delay(200);
        esp_deep_sleep_start();
      }
    }
    ignore_ok_until_up_ = true;
  }

  // Release any sleep holds on peripheral power/CS pins.
  releaseGpioHold(StickyPins::EPD_PWR_EN);
  releaseGpioHold(StickyPins::SD_PWR_EN);
  releaseGpioHold(StickyPins::EPD_CS);
  releaseGpioHold(StickyPins::SD_CS);
  releaseGpioHold(StickyPins::TOUCH_EN);

  // 2. Remaining buttons (active-LOW with 10K external pull-ups) and wake semaphore.
  normal_cpu_mhz_ = getCpuFrequencyMhz();
  if (activity_sem_ == nullptr) {
    activity_sem_ = xSemaphoreCreateBinaryStatic(&activity_sem_buf_);
  }
  pinMode(StickyPins::BTN_UP, INPUT_PULLUP);
  pinMode(StickyPins::BTN_DOWN, INPUT_PULLUP);
  attachButtonInterrupts();

  // 3. Configure shared SPI chip selects HIGH before starting SPI.
  pinMode(StickyPins::EPD_CS, OUTPUT);
  pinMode(StickyPins::SD_CS, OUTPUT);
  deselectAllSpi();

  // Power on EPD rail and keep SD rail off until mountSd() is called.
  pinMode(StickyPins::EPD_PWR_EN, OUTPUT);
  digitalWrite(StickyPins::EPD_PWR_EN, HIGH);
  pinMode(StickyPins::SD_PWR_EN, OUTPUT);
  digitalWrite(StickyPins::SD_PWR_EN, LOW);
  delay(20);

  SPI.begin(StickyPins::SPI_SCK, StickyPins::SPI_MISO, StickyPins::SPI_MOSI);

  // 4. Initialise direct SSD1677 driver with Seeed Sticky vendor sequences.
  display_.begin();
  display_.setTextColor(kColorBlack);
  clearBuffer();

  // 5. Initialise sensor I2C bus (Wire1: BQ27220, PCF8563, SHT40, LSM6DS3TR-C).
  i2c_sensors_ready_ = Wire1.begin(StickyPins::SENSOR_SDA, StickyPins::SENSOR_SCL, 100000);
  if (i2c_sensors_ready_) {
    Wire1.setTimeOut(20);
  }
  initRtc();
  initImu();

  // 6. Initialise GT911 capacitive touchscreen on I2C0 (Wire) and PWM buzzer.
  initTouch();
  initBuzzer();

  return true;
}

void StickyBoard::clearBuffer() {
  display_.clearBuffer(kColorWhite);
}

bool StickyBoard::copyFramebufferOut(uint8_t* dst, size_t len) const {
  if (dst == nullptr || len < StickySsd1677::kBufferSize) {
    return false;
  }
  std::memcpy(dst, display_.framebuffer(), StickySsd1677::kBufferSize);
  return true;
}

bool StickyBoard::copyFramebufferIn(const uint8_t* src, size_t len) {
  if (src == nullptr || len < StickySsd1677::kBufferSize) {
    return false;
  }
  std::memcpy(display_.framebuffer(), src, StickySsd1677::kBufferSize);
  return true;
}

void StickyBoard::refresh(bool forceFull) {
  // Guarantee microSD is deselected before driving the panel over shared SPI.
  digitalWrite(StickyPins::SD_CS, HIGH);

  const bool doFull = !has_done_full_refresh_ || forceFull || (partial_count_ >= kMaxPartialBeforeFull);
  if (doFull) {
    display_.refreshFull();
    has_done_full_refresh_ = true;
    partial_count_ = 0;
  } else {
    display_.refreshFast();
    ++partial_count_;
  }
}

void StickyBoard::attachButtonInterrupts() {
  g_ok_isr_ctx   = {&btn_ok_.isr_latched,   &btn_ok_.isr_last_us,   &activity_sem_};
  g_up_isr_ctx   = {&btn_up_.isr_latched,   &btn_up_.isr_last_us,   &activity_sem_};
  g_down_isr_ctx = {&btn_down_.isr_latched, &btn_down_.isr_last_us, &activity_sem_};

  attachInterruptArg(digitalPinToInterrupt(StickyPins::BTN_OK_PWR), onButtonFalling, &g_ok_isr_ctx, FALLING);
  attachInterruptArg(digitalPinToInterrupt(StickyPins::BTN_UP),     onButtonFalling, &g_up_isr_ctx, FALLING);
  attachInterruptArg(digitalPinToInterrupt(StickyPins::BTN_DOWN),   onButtonFalling, &g_down_isr_ctx, FALLING);
}

void StickyBoard::attachTouchInterrupt() {
  if (touch_addr_ == 0) {
    return;
  }
  g_touch_isr_ctx = {&touch_irq_pending_, &activity_sem_};
  attachInterruptArg(digitalPinToInterrupt(StickyPins::TOUCH_INT), onTouchEdge, &g_touch_isr_ctx, CHANGE);
}

bool StickyBoard::hasPendingTouchActivity() const {
  if (touch_addr_ == 0) {
    return false;
  }
  return touch_irq_pending_;
}

void StickyBoard::waitForActivity(uint32_t timeoutMs) {
  if (timeoutMs == 0) {
    yield();
    return;
  }
  // Never block when an interrupt has already latched input or a touch/button needs fast service.
  if (touch_irq_pending_ || btn_ok_.isr_latched || btn_up_.isr_latched || btn_down_.isr_latched) {
    return;
  }
  if (anyButtonPressed() || anyButtonLatched() || touch_pressed_ ||
      (touch_read_failures_ > 0 && touch_read_failures_ <= kTouchFastReadRetries)) {
    if (timeoutMs > 10u) {
      timeoutMs = 10u;
    }
  }
  if (activity_sem_ != nullptr) {
    TickType_t ticks = pdMS_TO_TICKS(timeoutMs);
    if (ticks == 0) {
      ticks = 1;
    }
    xSemaphoreTake(activity_sem_, ticks);
  } else {
    delay(timeoutMs > 10u ? 10u : timeoutMs);
  }
}

void StickyBoard::setPowerSaving(bool enabled) {
  if (normal_cpu_mhz_ == 0) {
    return;
  }
  if (enabled && !low_power_cpu_) {
    if (setCpuFrequencyMhz(kLowPowerCpuMhz)) {
      low_power_cpu_ = true;
    }
  } else if (!enabled && low_power_cpu_) {
    if (setCpuFrequencyMhz(normal_cpu_mhz_)) {
      low_power_cpu_ = false;
    }
  }
}

bool StickyBoard::anyButtonPressed() const {
  return digitalRead(StickyPins::BTN_OK_PWR) == LOW ||
         digitalRead(StickyPins::BTN_UP) == LOW ||
         digitalRead(StickyPins::BTN_DOWN) == LOW;
}

bool StickyBoard::anyButtonLatched() const {
  return btn_ok_.isr_latched || btn_up_.isr_latched || btn_down_.isr_latched ||
         btn_ok_.stable_pressed || btn_up_.stable_pressed || btn_down_.stable_pressed;
}

LogicalEvent StickyBoard::pollEvent() {
  const uint32_t now = millis();

  auto latchPress = [now](ButtonTracker& btn) {
    if (!btn.stable_pressed) {
      const bool latched = btn.isr_latched;
      if (latched || digitalRead(btn.pin) == LOW) {
        btn.isr_latched      = false;
        btn.stable_pressed   = true;
        btn.long_fired       = false;
        btn.press_start_ms   = now;
        btn.release_start_ms = 0;
      }
    }
  };

  // Ignore OK until released after a hold-to-wake/boot so it cannot fire Confirm or PowerMenu.
  if (ignore_ok_until_up_) {
    btn_ok_.isr_latched = false;
    btn_ok_.stable_pressed = false;
    if (digitalRead(btn_ok_.pin) != LOW) {
      ignore_ok_until_up_ = false;
    }
  } else {
    latchPress(btn_ok_);
  }
  latchPress(btn_up_);
  latchPress(btn_down_);

  auto emit = [](LogicalEvent ev) -> LogicalEvent {
    if (ev != LogicalEvent::None) {
      Serial.printf("[btn] %s\n", eventName(ev));
    }
    return ev;
  };

  // --- OK / Power button (short: Confirm, 0.8s hold: Power Menu / Sleep, 6s hold: emergency PowerOff) ---
  if (btn_ok_.stable_pressed) {
    if (digitalRead(btn_ok_.pin) == LOW) {
      btn_ok_.release_start_ms = 0;
      const uint32_t held = now - btn_ok_.press_start_ms;
      if (!btn_ok_.long_fired && held >= kSleepHoldMs) {
        btn_ok_.long_fired = true;
        return emit(LogicalEvent::PowerSleep);
      }
      if (btn_ok_.long_fired && held >= kPowerOffHoldMs) {
        btn_ok_.press_start_ms = now;  // Prevent repeated immediate triggers
        return emit(LogicalEvent::PowerOff);
      }
    } else {
      if (btn_ok_.release_start_ms == 0) {
        btn_ok_.release_start_ms = now;
      } else if ((now - btn_ok_.release_start_ms) >= kReleaseDebounceMs) {
        const uint32_t held = now - btn_ok_.press_start_ms;
        const bool alreadyFired = btn_ok_.long_fired;
        btn_ok_.stable_pressed = false;
        btn_ok_.long_fired     = false;
        if (!alreadyFired && held < kConfirmMaxHoldMs) {
          return emit(LogicalEvent::Confirm);
        }
      }
    }
  }

  // --- UP button (short: Up, 600ms hold: Back) ---
  if (btn_up_.stable_pressed) {
    if (digitalRead(btn_up_.pin) == LOW) {
      btn_up_.release_start_ms = 0;
      if (!btn_up_.long_fired && (now - btn_up_.press_start_ms) >= kBackHoldMs) {
        btn_up_.long_fired = true;
        return emit(LogicalEvent::Back);
      }
    } else {
      if (btn_up_.release_start_ms == 0) {
        btn_up_.release_start_ms = now;
      } else if ((now - btn_up_.release_start_ms) >= kReleaseDebounceMs) {
        const bool alreadyFired = btn_up_.long_fired;
        btn_up_.stable_pressed = false;
        btn_up_.long_fired     = false;
        if (!alreadyFired) {
          return emit(LogicalEvent::Up);
        }
      }
    }
  }

  // --- DOWN button (short: Down) ---
  if (btn_down_.stable_pressed) {
    if (digitalRead(btn_down_.pin) == LOW) {
      btn_down_.release_start_ms = 0;
    } else {
      if (btn_down_.release_start_ms == 0) {
        btn_down_.release_start_ms = now;
      } else if ((now - btn_down_.release_start_ms) >= kReleaseDebounceMs) {
        btn_down_.stable_pressed = false;
        return emit(LogicalEvent::Down);
      }
    }
  }

  return LogicalEvent::None;
}

void StickyBoard::initTouch() {
  pinMode(StickyPins::TOUCH_EN, OUTPUT);
  digitalWrite(StickyPins::TOUCH_EN, HIGH);
  delay(50);

  Wire.begin(StickyPins::TOUCH_SDA, StickyPins::TOUCH_SCL, 400000);
  Wire.setTimeOut(10);

  auto resetWithIntLevel = [](uint8_t level) {
    pinMode(StickyPins::TOUCH_INT, OUTPUT);
    pinMode(StickyPins::TOUCH_RST, OUTPUT);
    digitalWrite(StickyPins::TOUCH_RST, LOW);
    digitalWrite(StickyPins::TOUCH_INT, level);
    delay(10);
    digitalWrite(StickyPins::TOUCH_RST, HIGH);
    delay(10);
    digitalWrite(StickyPins::TOUCH_INT, level);
    delay(50);
    pinMode(StickyPins::TOUCH_INT, INPUT);
    delay(50);
  };

  auto probeCandidates = [&]() -> bool {
    const uint8_t candidates[2] = {StickyPins::TOUCH_ADDR, kGt911AltAddr};
    for (uint8_t addr : candidates) {
      Wire.beginTransmission(addr);
      if (Wire.endTransmission() == 0) {
        touch_addr_ = addr;
        return true;
      }
    }
    return false;
  };

  touch_addr_ = 0;
  resetWithIntLevel(LOW);
  if (!probeCandidates()) {
    resetWithIntLevel(HIGH);
    probeCandidates();
  }

  if (touch_addr_ != 0) {
    gt911ClearStatus();
    attachTouchInterrupt();
    Serial.printf("[touch] GT911 ready at 0x%02X (INT=GPIO%d)\n", touch_addr_, StickyPins::TOUCH_INT);
  } else {
    Serial.println("[touch] GT911 not detected");
  }
}

bool StickyBoard::gt911ReadReg(uint16_t reg, uint8_t* buf, uint8_t len) {
  if (touch_addr_ == 0) {
    return false;
  }
  Wire.beginTransmission(touch_addr_);
  Wire.write(static_cast<uint8_t>(reg >> 8));
  Wire.write(static_cast<uint8_t>(reg & 0xFF));
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  const uint8_t got = Wire.requestFrom(touch_addr_, len, static_cast<uint8_t>(true));
  if (got != len) {
    while (Wire.available()) Wire.read();
    return false;
  }
  for (uint8_t i = 0; i < len; ++i) {
    buf[i] = Wire.read();
  }
  return true;
}

void StickyBoard::gt911ClearStatus() {
  if (touch_addr_ == 0) {
    return;
  }
  Wire.beginTransmission(touch_addr_);
  Wire.write(static_cast<uint8_t>(kGt911StatusReg >> 8));
  Wire.write(static_cast<uint8_t>(kGt911StatusReg & 0xFF));
  Wire.write(static_cast<uint8_t>(0x00));
  Wire.endTransmission();
}

bool StickyBoard::pollTouch(TouchEvent& out) {
  out = TouchEvent{};
  if (touch_addr_ == 0) {
    return false;
  }

  // Clear IRQ flag before reading 0x814E so any edge arriving during I2C re-latches it.
  touch_irq_pending_ = false;

  const uint32_t now = millis();

  // Fire long-press while finger is still held motionless (no new frames arrive).
  if (touch_pressed_ && !touch_long_fired_ && !touch_moved_long_ &&
      (now - touch_down_ms_) >= kTouchLongPressMs) {
    touch_long_fired_ = true;
    out.gesture = TouchGesture::LongPress;
    out.x       = touch_last_x_;
    out.y       = touch_last_y_;
    out.start_x = touch_down_x_;
    out.start_y = touch_down_y_;
    Serial.printf("[touch] %s (%d,%d)\n", gestureName(out.gesture), out.x, out.y);
    return true;
  }

  uint8_t status = 0;
  if (!gt911ReadReg(kGt911StatusReg, &status, 1)) {
    if (touch_read_failures_ <= kTouchFastReadRetries) {
      ++touch_read_failures_;
    }
    return false;
  }
  touch_read_failures_ = 0;

  if ((status & 0x80u) == 0) {
    return false;  // Buffer not ready
  }

  const uint8_t count = status & 0x0Fu;
  if (count > 0) {
    uint8_t raw[8] = {};
    const bool ok = gt911ReadReg(kGt911PointsReg, raw, sizeof(raw));
    gt911ClearStatus();
    if (!ok) {
      return false;
    }

    // Sticky's GT911 reports coordinates starting at byte 0 (no track-id):
    // rawX in 0..479, rawY in 0..799. Upright portrait (logical_rot_=0): px=rawX, py=799-rawY.
    const uint16_t rawX = static_cast<uint16_t>(raw[0]) | (static_cast<uint16_t>(raw[1]) << 8);
    const uint16_t rawY = static_cast<uint16_t>(raw[2]) | (static_cast<uint16_t>(raw[3]) << 8);
    const int16_t px = static_cast<int16_t>(rawX);
    const int16_t py = static_cast<int16_t>(799 - static_cast<int16_t>(rawY));
    int16_t lx = px;
    int16_t ly = py;
    switch (logical_rot_) {
      case 1:  // Landscape 90 CW (800x480)
        lx = static_cast<int16_t>(799 - py);
        ly = px;
        break;
      case 2:  // Portrait 180 (480x800)
        lx = static_cast<int16_t>(479 - px);
        ly = static_cast<int16_t>(799 - py);
        break;
      case 3:  // Landscape 270 CW (800x480)
        lx = py;
        ly = static_cast<int16_t>(479 - px);
        break;
      case 0:
      default:
        break;
    }
    const int16_t maxX  = static_cast<int16_t>(screenWidth()) - 1;
    const int16_t maxY  = static_cast<int16_t>(screenHeight()) - 1;
    if (lx < 0) lx = 0;
    if (lx > maxX) lx = maxX;
    if (ly < 0) ly = 0;
    if (ly > maxY) ly = maxY;

    if (!touch_pressed_) {
      touch_pressed_    = true;
      touch_moved_long_ = false;
      touch_moved_tap_  = false;
      touch_long_fired_ = false;
      touch_down_ms_    = now;
      touch_down_x_     = lx;
      touch_down_y_     = ly;
    }
    touch_last_x_ = lx;
    touch_last_y_ = ly;

    const int16_t dx = lx - touch_down_x_;
    const int16_t dy = ly - touch_down_y_;
    if (std::abs(dx) > kTouchTapSlopPx || std::abs(dy) > kTouchTapSlopPx || count > 1) {
      touch_moved_long_ = true;
    }
    if (std::abs(dx) >= kTouchSwipeMinPx || std::abs(dy) >= kTouchSwipeMinPx || count > 1) {
      touch_moved_tap_ = true;
    }
    return false;
  }

  gt911ClearStatus();
  if (!touch_pressed_) {
    return false;
  }

  touch_pressed_ = false;
  if (touch_long_fired_) {
    return false;
  }

  const int16_t dx = touch_last_x_ - touch_down_x_;
  const int16_t dy = touch_last_y_ - touch_down_y_;
  out.x       = touch_last_x_;
  out.y       = touch_last_y_;
  out.start_x = touch_down_x_;
  out.start_y = touch_down_y_;

  if (std::abs(dx) >= kTouchSwipeMinPx || std::abs(dy) >= kTouchSwipeMinPx) {
    if (std::abs(dx) >= std::abs(dy)) {
      out.gesture = (dx > 0) ? TouchGesture::SwipeRight : TouchGesture::SwipeLeft;
    } else {
      out.gesture = (dy > 0) ? TouchGesture::SwipeDown : TouchGesture::SwipeUp;
    }
  } else if (!touch_moved_tap_) {
    // Use touch-down point for tap routing so finger roll during lift doesn't miss small targets.
    out.gesture = TouchGesture::Tap;
    out.x       = touch_down_x_;
    out.y       = touch_down_y_;
  } else {
    return false;
  }

  Serial.printf("[touch] %s (%d,%d)->(%d,%d)\n",
                gestureName(out.gesture), out.start_x, out.start_y, out.x, out.y);
  return true;
}

void StickyBoard::initRtc() {
  rtc_ready_ = false;
  if (!i2c_sensors_ready_) {
    return;
  }

  Wire1.beginTransmission(StickyPins::ADDR_RTC);
  Wire1.write(kPcf8563Ctrl1Reg);
  if (Wire1.endTransmission(true) != 0) {
    Serial.println("[rtc] PCF8563 not detected");
    return;
  }
  if (Wire1.requestFrom(StickyPins::ADDR_RTC, static_cast<uint8_t>(1)) != 1) {
    Serial.println("[rtc] PCF8563 read failed");
    return;
  }
  (void)Wire1.read();

  // Disable unused 32 kHz CLKOUT to save power.
  Wire1.beginTransmission(StickyPins::ADDR_RTC);
  Wire1.write(kPcf8563ClkoutReg);
  Wire1.write(static_cast<uint8_t>(0x00));
  Wire1.endTransmission();

  rtc_ready_ = true;

  time_t utc = 0;
  if (readRtcUtc(utc) && utc >= kMinValidUtc) {
    struct timeval tv{};
    tv.tv_sec  = utc;
    tv.tv_usec = 0;
    settimeofday(&tv, nullptr);
    Serial.printf("[rtc] PCF8563 ready, seeded UTC=%ld\n", static_cast<long>(utc));
  } else {
    Serial.println("[rtc] PCF8563 ready (time unset)");
  }
}

bool StickyBoard::readRtcUtc(time_t& outUtc) {
  if (!rtc_ready_ || !i2c_sensors_ready_) {
    return false;
  }

  Wire1.beginTransmission(StickyPins::ADDR_RTC);
  Wire1.write(kPcf8563TimeReg);
  if (Wire1.endTransmission(true) != 0) {
    return false;
  }
  if (Wire1.requestFrom(StickyPins::ADDR_RTC, static_cast<uint8_t>(7)) != 7) {
    return false;
  }

  uint8_t raw[7] = {};
  for (uint8_t i = 0; i < 7; ++i) {
    raw[i] = Wire1.read();
  }
  if (raw[0] & kPcf8563VlFlag) {
    return false;  // Voltage-low / oscillator stopped -> time not trustworthy
  }

  const uint8_t  sec   = bcdToDec(raw[0] & 0x7Fu);
  const uint8_t  min   = bcdToDec(raw[1] & 0x7Fu);
  const uint8_t  hour  = bcdToDec(raw[2] & 0x3Fu);
  const uint8_t  day   = bcdToDec(raw[3] & 0x3Fu);
  const uint8_t  month = bcdToDec(raw[5] & 0x1Fu);
  const uint8_t  yy    = bcdToDec(raw[6]);
  const uint16_t year  = (raw[5] & 0x80u) ? static_cast<uint16_t>(1900 + yy)
                                          : static_cast<uint16_t>(2000 + yy);

  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 59) {
    return false;
  }

  const int64_t days = daysFromCivil(year, month, day);
  outUtc = static_cast<time_t>(days * 86400LL +
                               static_cast<int64_t>(hour) * 3600LL +
                               static_cast<int64_t>(min) * 60LL +
                               static_cast<int64_t>(sec));
  return true;
}

bool StickyBoard::writeRtcUtc(time_t utc) {
  if (utc < kMinValidUtc) {
    return false;
  }

  // Always update ESP32 system clock as well.
  struct timeval tv{};
  tv.tv_sec  = utc;
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);

  if (!rtc_ready_ || !i2c_sensors_ready_) {
    return false;
  }

  struct tm t{};
  gmtime_r(&utc, &t);
  const int year = t.tm_year + 1900;
  const uint8_t centuryBit = (year < 2000) ? 0x80u : 0x00u;

  Wire1.beginTransmission(StickyPins::ADDR_RTC);
  Wire1.write(kPcf8563TimeReg);
  Wire1.write(decToBcd(static_cast<uint8_t>(t.tm_sec)));  // Bit 7 = 0 clears VL flag
  Wire1.write(decToBcd(static_cast<uint8_t>(t.tm_min)));
  Wire1.write(decToBcd(static_cast<uint8_t>(t.tm_hour)));
  Wire1.write(decToBcd(static_cast<uint8_t>(t.tm_mday)));
  Wire1.write(decToBcd(static_cast<uint8_t>(t.tm_wday)));
  Wire1.write(static_cast<uint8_t>(decToBcd(static_cast<uint8_t>(t.tm_mon + 1)) | centuryBit));
  Wire1.write(decToBcd(static_cast<uint8_t>(year % 100)));
  return Wire1.endTransmission() == 0;
}

bool StickyBoard::readBq27220Reg16(uint8_t reg, uint16_t& out) {
  if (!i2c_sensors_ready_) {
    return false;
  }

  Wire1.beginTransmission(StickyPins::ADDR_GAUGE);
  Wire1.write(reg);
  if (Wire1.endTransmission(true) != 0) {
    return false;
  }

  if (Wire1.requestFrom(StickyPins::ADDR_GAUGE, static_cast<uint8_t>(2)) != 2) {
    return false;
  }

  const uint8_t lo = Wire1.read();
  const uint8_t hi = Wire1.read();
  out = static_cast<uint16_t>(lo) | (static_cast<uint16_t>(hi) << 8);
  delayMicroseconds(66);  // BQ27220 minimum bus-free time between transactions
  return true;
}

BatteryInfo StickyBoard::readBattery() {
  BatteryInfo info{};
  info.charging = (digitalRead(StickyPins::CHG_STATUS) == LOW);

  uint16_t mv  = 0;
  uint16_t soc = 0;
  uint16_t rawCurrent = 0;

  const bool okV = readBq27220Reg16(kBq27220VoltageReg, mv);
  const bool okS = readBq27220Reg16(kBq27220SocReg, soc);
  const bool okI = readBq27220Reg16(kBq27220CurrentReg, rawCurrent);

  if (okV && okS) {
    info.voltage_mv = mv;
    info.percent    = static_cast<int8_t>(soc > 100 ? 100 : soc);
    info.current_ma = okI ? static_cast<int16_t>(rawCurrent) : 0;
    info.valid      = true;
  }
  return info;
}

TempHumidityInfo StickyBoard::readTempHumidity() {
  TempHumidityInfo info{};
  if (!i2c_sensors_ready_) {
    return info;
  }

  Wire1.beginTransmission(StickyPins::ADDR_SHT40);
  Wire1.write(kSht40MeasureHigh);
  if (Wire1.endTransmission() != 0) {
    return info;
  }

  delay(10);  // SHT40 high-repeatability max measurement duration (~8.3 ms)

  if (Wire1.requestFrom(StickyPins::ADDR_SHT40, static_cast<uint8_t>(6)) != 6) {
    return info;
  }

  const uint8_t tHi  = Wire1.read();
  const uint8_t tLo  = Wire1.read();
  const uint8_t tCrc = Wire1.read();
  const uint8_t hHi  = Wire1.read();
  const uint8_t hLo  = Wire1.read();
  const uint8_t hCrc = Wire1.read();

  if (sht40Crc8(tHi, tLo) != tCrc || sht40Crc8(hHi, hLo) != hCrc) {
    return info;
  }

  const uint16_t rawT = (static_cast<uint16_t>(tHi) << 8) | tLo;
  const uint16_t rawH = (static_cast<uint16_t>(hHi) << 8) | hLo;
  info.temperature_c  = -45.0f + 175.0f * (static_cast<float>(rawT) / 65535.0f);
  info.humidity_rh    = -6.0f + 125.0f * (static_cast<float>(rawH) / 65535.0f);
  if (info.humidity_rh < 0.0f)   info.humidity_rh = 0.0f;
  if (info.humidity_rh > 100.0f) info.humidity_rh = 100.0f;
  info.valid = true;
  return info;
}

void StickyBoard::prepareSdSpi() {
  digitalWrite(StickyPins::EPD_CS, HIGH);
}

bool StickyBoard::mountSd() {
  if (sd_mounted_) {
    return true;
  }

  digitalWrite(StickyPins::EPD_CS, HIGH);
  digitalWrite(StickyPins::SD_PWR_EN, HIGH);
  delay(50);  // Allow card rail to stabilise

  if (!SD.begin(StickyPins::SD_CS, SPI, kSpiClockHz)) {
    digitalWrite(StickyPins::SD_CS, HIGH);
    digitalWrite(StickyPins::SD_PWR_EN, LOW);
    sd_mounted_ = false;
    return false;
  }

  sd_mounted_ = true;
  return true;
}

void StickyBoard::unmountSd() {
  if (sd_mounted_) {
    SD.end();
    sd_mounted_ = false;
  }
  digitalWrite(StickyPins::SD_CS, HIGH);
  digitalWrite(StickyPins::SD_PWR_EN, LOW);
}

size_t StickyBoard::listSdRoot(SdFileEntry* out, size_t maxEntries) {
  if (!sd_mounted_ || out == nullptr || maxEntries == 0) {
    return 0;
  }

  digitalWrite(StickyPins::EPD_CS, HIGH);
  File root = SD.open("/");
  if (!root || !root.isDirectory()) {
    return 0;
  }

  size_t count = 0;
  while (count < maxEntries) {
    File entry = root.openNextFile();
    if (!entry) {
      break;
    }

    const char* name = entry.name();
    if (name != nullptr && name[0] != '.') {
      std::strncpy(out[count].name, name, sizeof(out[count].name) - 1);
      out[count].name[sizeof(out[count].name) - 1] = '\0';
      out[count].size_bytes = static_cast<uint32_t>(entry.size());
      out[count].is_dir     = entry.isDirectory();
      ++count;
    }
    entry.close();
  }
  root.close();
  digitalWrite(StickyPins::SD_CS, HIGH);
  return count;
}

void StickyBoard::enterLightSleep(uint32_t maxMs) {
  // Do not sleep while a button or touch is held, or an interrupt click is pending.
  if (anyButtonPressed() || anyButtonLatched() || touch_pressed_) {
    delay(10);
    return;
  }

  gpio_wakeup_enable(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR), GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable(static_cast<gpio_num_t>(StickyPins::BTN_UP), GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable(static_cast<gpio_num_t>(StickyPins::BTN_DOWN), GPIO_INTR_LOW_LEVEL);
  if (touch_addr_ != 0 && maxMs > 150) {
    maxMs = 150;
  }
  esp_sleep_enable_gpio_wakeup();
  uart_set_wakeup_threshold(UART_NUM_0, 3);
  esp_sleep_enable_uart_wakeup(0);
  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(maxMs) * 1000ULL);

  esp_light_sleep_start();

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_disable(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR));
  gpio_wakeup_disable(static_cast<gpio_num_t>(StickyPins::BTN_UP));
  gpio_wakeup_disable(static_cast<gpio_num_t>(StickyPins::BTN_DOWN));
  // Restore falling-edge ISRs after light-sleep GPIO_INTR_LOW_LEVEL override.
  attachButtonInterrupts();
}

void StickyBoard::enterDeepSleep() {
  // Wait for power button release so EXT0 doesn't immediately re-wake.
  while (digitalRead(StickyPins::BTN_OK_PWR) == LOW) {
    delay(10);
  }

  unmountSd();
  setImuEnabled(false);
  deinitBuzzer();
  display_.hibernate();
  digitalWrite(StickyPins::EPD_PWR_EN, LOW);

  // Release touch I2C & control pins before cutting TOUCH_EN to avoid back-powering GT911.
  if (touch_addr_ != 0) {
    Wire.end();
    pinMode(StickyPins::TOUCH_SDA, INPUT);
    pinMode(StickyPins::TOUCH_SCL, INPUT);
    pinMode(StickyPins::TOUCH_INT, INPUT);
    pinMode(StickyPins::TOUCH_RST, INPUT);
  }
  digitalWrite(StickyPins::TOUCH_EN, LOW);

  // Keep battery power rails latched, charger enabled, and touch rail off during deep sleep.
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::PWR_HOLD));
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::PWR_LOCK));
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::CHG_ENABLE));
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::TOUCH_EN));
  gpio_deep_sleep_hold_en();

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR), 0);
  esp_deep_sleep_start();
}

void StickyBoard::powerOff() {
  unmountSd();
  setImuEnabled(false);
  deinitBuzzer();
  display_.hibernate();
  digitalWrite(StickyPins::EPD_PWR_EN, LOW);
  digitalWrite(StickyPins::TOUCH_EN, LOW);

  gpio_deep_sleep_hold_dis();
  releaseGpioHold(StickyPins::PWR_HOLD);
  releaseGpioHold(StickyPins::PWR_LOCK);
  digitalWrite(StickyPins::PWR_HOLD, LOW);
  digitalWrite(StickyPins::PWR_LOCK, LOW);
  delay(200);

  // If USB power is still attached, fall back to deep sleep waiting on OK/PWR.
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR), 0);
  esp_deep_sleep_start();
}

void StickyBoard::initImu() {
  imu_ready_ = false;
  imu_enabled_ = false;
  if (!i2c_sensors_ready_) {
    return;
  }
  uint8_t who = 0;
  if (!imuReadRegs(kLsm6WhoAmIReg, &who, 1) || who != kLsm6WhoAmIVal) {
    Serial.println("[imu] LSM6DS3TR-C not detected");
    return;
  }
  if (!imuWriteReg(kLsm6Ctrl3CReg, kLsm6Ctrl3BduInc) ||
      !imuWriteReg(kLsm6Ctrl1XlReg, 0x00) ||
      !imuWriteReg(kLsm6Ctrl2GReg, 0x00)) {
    Serial.println("[imu] LSM6DS3TR-C config failed");
    return;
  }
  imu_ready_ = true;
  Serial.printf("[imu] LSM6DS3TR-C ready at 0x%02X (standby)\n", StickyPins::ADDR_IMU);
}

bool StickyBoard::imuWriteReg(uint8_t reg, uint8_t val) {
  if (!i2c_sensors_ready_) {
    return false;
  }
  Wire1.beginTransmission(StickyPins::ADDR_IMU);
  Wire1.write(reg);
  Wire1.write(val);
  return Wire1.endTransmission() == 0;
}

bool StickyBoard::imuReadRegs(uint8_t reg, uint8_t* buf, uint8_t len) {
  if (!i2c_sensors_ready_ || buf == nullptr || len == 0) {
    return false;
  }
  Wire1.beginTransmission(StickyPins::ADDR_IMU);
  Wire1.write(reg);
  if (Wire1.endTransmission(false) != 0) {
    return false;
  }
  const uint8_t got = Wire1.requestFrom(StickyPins::ADDR_IMU, len, static_cast<uint8_t>(true));
  if (got != len) {
    while (Wire1.available()) Wire1.read();
    return false;
  }
  for (uint8_t i = 0; i < len; ++i) {
    buf[i] = Wire1.read();
  }
  return true;
}

bool StickyBoard::setImuEnabled(bool enabled) {
  if (!imu_ready_) {
    return false;
  }
  if (enabled == imu_enabled_) {
    return true;
  }
  const bool ok = enabled
      ? (imuWriteReg(kLsm6Ctrl1XlReg, kLsm6Ctrl1Xl104Hz) &&
         imuWriteReg(kLsm6Ctrl2GReg, kLsm6Ctrl2G104Hz))
      : (imuWriteReg(kLsm6Ctrl1XlReg, 0x00) &&
         imuWriteReg(kLsm6Ctrl2GReg, 0x00));
  if (ok) {
    imu_enabled_ = enabled;
  }
  return ok;
}

bool StickyBoard::readImu(ImuSample& out) {
  out = ImuSample{};
  if (!imu_ready_ || !imu_enabled_) {
    return false;
  }
  uint8_t raw[12] = {};
  if (!imuReadRegs(kLsm6OutXLGReg, raw, sizeof(raw))) {
    return false;
  }
  const int16_t rgx = static_cast<int16_t>(raw[0] | (static_cast<uint16_t>(raw[1]) << 8));
  const int16_t rgy = static_cast<int16_t>(raw[2] | (static_cast<uint16_t>(raw[3]) << 8));
  const int16_t rgz = static_cast<int16_t>(raw[4] | (static_cast<uint16_t>(raw[5]) << 8));
  const int16_t rax = static_cast<int16_t>(raw[6] | (static_cast<uint16_t>(raw[7]) << 8));
  const int16_t ray = static_cast<int16_t>(raw[8] | (static_cast<uint16_t>(raw[9]) << 8));
  const int16_t raz = static_cast<int16_t>(raw[10] | (static_cast<uint16_t>(raw[11]) << 8));

  // Map LSM6DS3TR-C to standard right-handed portrait frame (+X right, +Y up, +Z out of screen).
  // Verified on Sticky: upright portrait has raw ray ~ -1g, so chip is rotated 180 deg in XY.
  out.ax    = -rax * kLsm6AccelScale;
  out.ay    = -ray * kLsm6AccelScale;
  out.az    =  raz * kLsm6AccelScale;
  out.gx    = -rgx * kLsm6GyroScale;
  out.gy    = -rgy * kLsm6GyroScale;
  out.gz    =  rgz * kLsm6GyroScale;
  out.valid = true;
  return true;
}

void StickyBoard::initBuzzer() {
  buzzer_ready_ = false;
  if (ledcAttach(static_cast<uint8_t>(StickyPins::BUZZER), kBuzzerBaseFreqHz, kBuzzerLedcBits)) {
    ledcWrite(static_cast<uint8_t>(StickyPins::BUZZER), 0);
    if (buzzer_timer_ == nullptr) {
      esp_timer_create_args_t args{};
      args.callback = &onBuzzerTimer;
      args.arg      = this;
      args.name     = "pb_buzzer";
      esp_timer_create(&args, &buzzer_timer_);
    }
    buzzer_ready_ = true;
    Serial.printf("[buzzer] LEDC PWM ready on GPIO%d\n", StickyPins::BUZZER);
  }
}

void StickyBoard::deinitBuzzer() {
  if (!buzzer_ready_) {
    return;
  }
  buzzerStop();
  if (buzzer_timer_ != nullptr) {
    esp_timer_delete(buzzer_timer_);
    buzzer_timer_ = nullptr;
  }
  ledcDetach(static_cast<uint8_t>(StickyPins::BUZZER));
  pinMode(StickyPins::BUZZER, INPUT_PULLDOWN);
  buzzer_ready_ = false;
}

void StickyBoard::buzzerTone(uint32_t freqHz, uint32_t durationMs, uint8_t volumePct) {
  if (!buzzer_ready_) {
    return;
  }
  if (buzzer_timer_ != nullptr) {
    esp_timer_stop(buzzer_timer_);
  }
  if (freqHz == 0 || volumePct == 0) {
    buzzerStop();
    return;
  }
  if (volumePct > 100) {
    volumePct = 100;
  }
  const uint8_t pin = static_cast<uint8_t>(StickyPins::BUZZER);
  ledcWriteTone(pin, freqHz);
  // 10-bit resolution: 512 is 50% duty cycle (loudest symmetric square wave).
  uint32_t duty = (static_cast<uint32_t>(volumePct) * 512u) / 100u;
  if (duty == 0) {
    duty = 1;
  }
  ledcWrite(pin, duty);
  if (durationMs > 0 && buzzer_timer_ != nullptr) {
    esp_timer_start_once(buzzer_timer_, static_cast<uint64_t>(durationMs) * 1000ULL);
  }
}

void StickyBoard::buzzerStop() {
  if (!buzzer_ready_) {
    return;
  }
  if (buzzer_timer_ != nullptr) {
    esp_timer_stop(buzzer_timer_);
  }
  const uint8_t pin = static_cast<uint8_t>(StickyPins::BUZZER);
  ledcWriteTone(pin, 0);
  ledcWrite(pin, 0);
}

#if defined(POCKET_BUDDY_BOARD_STICKY)
BoardHal& getBoard() {
  static StickyBoard instance;
  return instance;
}
#endif

}  // namespace pocketbuddy
