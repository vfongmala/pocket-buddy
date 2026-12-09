#include "StickyBoard.h"

#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <Wire.h>
#include <cstring>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_timer.h>

#include "pins.h"

namespace pocketbuddy {

namespace {

constexpr uint8_t kBq27220VoltageReg = 0x08;  // mV (u16 LE)
constexpr uint8_t kBq27220CurrentReg = 0x0C;  // mA (i16 LE)
constexpr uint8_t kBq27220SocReg     = 0x2C;  // %  (u16 LE)
constexpr uint8_t kSht40MeasureHigh  = 0xFD;  // High-precision temp/humidity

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
};

ButtonIsrCtx g_ok_isr_ctx{};
ButtonIsrCtx g_up_isr_ctx{};
ButtonIsrCtx g_down_isr_ctx{};

void IRAM_ATTR onButtonFalling(void* arg) {
  auto* ctx = static_cast<ButtonIsrCtx*>(arg);
  const uint32_t nowUs = static_cast<uint32_t>(esp_timer_get_time());
  // 40 ms ISR lockout filters switch contact bounce without dropping fast clicks.
  if (!(*ctx->latched) && (nowUs - *ctx->last_us) >= 40000u) {
    *ctx->latched = true;
    *ctx->last_us = nowUs;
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

void StickyBoard::deselectAllSpi() {
  digitalWrite(StickyPins::EPD_CS, HIGH);
  digitalWrite(StickyPins::SD_CS, HIGH);
}

bool StickyBoard::init() {
  // 1. Latch battery power & charger first thing on boot.
  holdPowerRails();

  // Record wake reason before sleep state is modified.
  switch (esp_sleep_get_wakeup_cause()) {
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

  // Release any sleep holds on peripheral power/CS pins.
  releaseGpioHold(StickyPins::EPD_PWR_EN);
  releaseGpioHold(StickyPins::SD_PWR_EN);
  releaseGpioHold(StickyPins::EPD_CS);
  releaseGpioHold(StickyPins::SD_CS);

  // 2. Buttons & charge status inputs (active-LOW with 10K external pull-ups).
  pinMode(StickyPins::BTN_OK_PWR, INPUT_PULLUP);
  pinMode(StickyPins::BTN_UP, INPUT_PULLUP);
  pinMode(StickyPins::BTN_DOWN, INPUT_PULLUP);
  pinMode(StickyPins::CHG_STATUS, INPUT_PULLUP);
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
  i2c_sensors_ready_ = Wire1.begin(StickyPins::SENSOR_SDA, StickyPins::SENSOR_SCL, 400000);

  return true;
}

void StickyBoard::clearBuffer() {
  display_.clearBuffer(kColorWhite);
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
  g_ok_isr_ctx   = {&btn_ok_.isr_latched,   &btn_ok_.isr_last_us};
  g_up_isr_ctx   = {&btn_up_.isr_latched,   &btn_up_.isr_last_us};
  g_down_isr_ctx = {&btn_down_.isr_latched, &btn_down_.isr_last_us};

  attachInterruptArg(digitalPinToInterrupt(StickyPins::BTN_OK_PWR), onButtonFalling, &g_ok_isr_ctx, FALLING);
  attachInterruptArg(digitalPinToInterrupt(StickyPins::BTN_UP),     onButtonFalling, &g_up_isr_ctx, FALLING);
  attachInterruptArg(digitalPinToInterrupt(StickyPins::BTN_DOWN),   onButtonFalling, &g_down_isr_ctx, FALLING);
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

  latchPress(btn_ok_);
  latchPress(btn_up_);
  latchPress(btn_down_);

  auto emit = [](LogicalEvent ev) -> LogicalEvent {
    if (ev != LogicalEvent::None) {
      Serial.printf("[btn] %s\n", eventName(ev));
    }
    return ev;
  };

  // --- OK / Power button (short: Confirm, 1.2s release: PowerSleep, 3s hold: PowerOff) ---
  if (btn_ok_.stable_pressed) {
    if (digitalRead(btn_ok_.pin) == LOW) {
      btn_ok_.release_start_ms = 0;
      if (!btn_ok_.long_fired && (now - btn_ok_.press_start_ms) >= kPowerOffHoldMs) {
        btn_ok_.long_fired = true;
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
        if (!alreadyFired) {
          return emit((held >= kSleepHoldMs) ? LogicalEvent::PowerSleep : LogicalEvent::Confirm);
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

bool StickyBoard::readBq27220Reg16(uint8_t reg, uint16_t& out) {
  if (!i2c_sensors_ready_) {
    return false;
  }

  Wire1.beginTransmission(StickyPins::ADDR_GAUGE);
  Wire1.write(reg);
  if (Wire1.endTransmission(false) != 0) {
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
  // Do not sleep while a button is physically held or an interrupt click is pending.
  if (anyButtonPressed() || anyButtonLatched()) {
    delay(10);
    return;
  }

  gpio_wakeup_enable(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR), GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable(static_cast<gpio_num_t>(StickyPins::BTN_UP), GPIO_INTR_LOW_LEVEL);
  gpio_wakeup_enable(static_cast<gpio_num_t>(StickyPins::BTN_DOWN), GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(maxMs) * 1000ULL);

  esp_light_sleep_start();

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  // Restore falling-edge ISRs after light-sleep GPIO_INTR_LOW_LEVEL override.
  attachButtonInterrupts();
}

void StickyBoard::enterDeepSleep() {
  // Wait for power button release so EXT0 doesn't immediately re-wake.
  while (digitalRead(StickyPins::BTN_OK_PWR) == LOW) {
    delay(10);
  }

  unmountSd();
  display_.hibernate();
  digitalWrite(StickyPins::EPD_PWR_EN, LOW);

  // Keep battery power rails latched and charger enabled during deep sleep.
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::PWR_HOLD));
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::PWR_LOCK));
  gpio_hold_en(static_cast<gpio_num_t>(StickyPins::CHG_ENABLE));
  gpio_deep_sleep_hold_en();

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(StickyPins::BTN_OK_PWR), 0);
  esp_deep_sleep_start();
}

void StickyBoard::powerOff() {
  unmountSd();
  display_.hibernate();
  digitalWrite(StickyPins::EPD_PWR_EN, LOW);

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

#if defined(POCKET_BUDDY_BOARD_STICKY)
BoardHal& getBoard() {
  static StickyBoard instance;
  return instance;
}
#endif

}  // namespace pocketbuddy
