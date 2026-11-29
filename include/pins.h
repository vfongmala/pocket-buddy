#pragma once

#include <Arduino.h>
#include <driver/gpio.h>

// =============================================================================
// Seeed Studio reTerminal Sticky - Hardware Pin Map
// Verified against vfongmala/CrossNext-for-Sticky (BoardConfig.h)
// =============================================================================

namespace StickyPins {

// --- Power & Charging (CRITICAL: latch first thing in setup()) ---------------
constexpr int8_t PWR_HOLD     = 45;  // Drive HIGH on boot to keep battery power on
constexpr int8_t PWR_LOCK     = 46;  // Drive HIGH on boot alongside PWR_HOLD
constexpr int8_t CHG_ENABLE   = 39;  // BQ25616 /CE (active-LOW; hold LOW so charging works awake)
constexpr int8_t CHG_STATUS   = 40;  // BQ25616 CHARGE_STATE (active-LOW = USB present/charging)

// --- Shared SPI Bus (E-Paper + microSD) --------------------------------------
constexpr int8_t SPI_SCK      = 13;
constexpr int8_t SPI_MISO     = 12;  // Used by microSD
constexpr int8_t SPI_MOSI     = 14;

// --- E-Paper Display (3.97" 800x480, SSD1677, SPI @ 10 MHz) ------------------
constexpr int16_t EPD_WIDTH   = 800;
constexpr int16_t EPD_HEIGHT  = 480;
constexpr int8_t  EPD_CS      = 15;
constexpr int8_t  EPD_DC      = 16;
constexpr int8_t  EPD_RST     = 17;
constexpr int8_t  EPD_BUSY    = 18;
constexpr int8_t  EPD_PWR_EN  = 47;  // Panel power enable

// --- microSD Card (SPI, shares SPI_SCK/SPI_MOSI with EPD) --------------------
constexpr int8_t SD_CS        = 8;
constexpr int8_t SD_PWR_EN    = 10;  // SD rail power enable

// --- Physical Buttons (active-LOW, 10K pull-ups to 3.3V) ---------------------
constexpr int8_t BTN_OK_PWR   = 4;   // Top-right: short press = confirm, long press = sleep/power
constexpr int8_t BTN_UP       = 5;
constexpr int8_t BTN_DOWN     = 6;

// --- I2C Bus 0 (Wire) - Touchscreen (GT911) ----------------------------------
constexpr int8_t  TOUCH_SDA   = 3;
constexpr int8_t  TOUCH_SCL   = 2;
constexpr int8_t  TOUCH_INT   = 21;
constexpr int8_t  TOUCH_RST   = 41;
constexpr int8_t  TOUCH_EN    = 42;
constexpr uint8_t TOUCH_ADDR  = 0x5D;  // Alternate address: 0x14

// --- I2C Bus 1 (Wire1) - Fuel Gauge, RTC, Temp/Humidity, IMU -----------------
// NOTE: GPIO0 is an ESP32-S3 strapping pin. Do not leave pull states that break boot.
constexpr int8_t  SENSOR_SDA  = 1;
constexpr int8_t  SENSOR_SCL  = 0;
constexpr uint8_t ADDR_GAUGE  = 0x55;  // BQ27220 battery fuel gauge
constexpr uint8_t ADDR_RTC    = 0x51;  // PCF8563 real-time clock
constexpr uint8_t ADDR_SHT40  = 0x44;  // SHT40 temperature & humidity
constexpr uint8_t ADDR_IMU    = 0x6A;  // LSM6DS3TR-C 6-axis IMU

// --- Audio / Feedback --------------------------------------------------------
constexpr int8_t BUZZER       = 48;  // LEDC PWM buzzer
constexpr int8_t MIC_PDM_CLK  = 19;  // MSM261DDB020 PDM microphone
constexpr int8_t MIC_PDM_DATA = 20;
constexpr int8_t MIC_PDM_EN   = 38;  // Active-HIGH load switch

}  // namespace StickyPins

// Must be called first thing in setup() so the Sticky stays powered on battery
// after you release the power button, and so USB charging stays enabled awake.
inline void holdPowerRails() {
  for (int8_t pin : {StickyPins::PWR_HOLD, StickyPins::PWR_LOCK}) {
    gpio_hold_dis(static_cast<gpio_num_t>(pin));
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
  }

  const auto chg = static_cast<gpio_num_t>(StickyPins::CHG_ENABLE);
  gpio_hold_dis(chg);
  pinMode(StickyPins::CHG_ENABLE, OUTPUT);
  digitalWrite(StickyPins::CHG_ENABLE, LOW);  // Active-LOW: enable charging
  gpio_hold_en(chg);
}
