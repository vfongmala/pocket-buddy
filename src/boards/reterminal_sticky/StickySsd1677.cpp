#include "StickySsd1677.h"

#include <Arduino.h>
#include <cstring>

namespace pocketbuddy {

namespace {

// SSD1677 commands
constexpr uint8_t CMD_DRIVER_OUTPUT_CTRL   = 0x01;
constexpr uint8_t CMD_BOOSTER_SOFT_START   = 0x0C;
constexpr uint8_t CMD_DEEP_SLEEP           = 0x10;
constexpr uint8_t CMD_DATA_ENTRY_MODE      = 0x11;
constexpr uint8_t CMD_SW_RESET             = 0x12;
constexpr uint8_t CMD_TEMP_SENSOR_CTRL     = 0x18;
constexpr uint8_t CMD_MASTER_ACTIVATION    = 0x20;
constexpr uint8_t CMD_UPDATE_CTRL1         = 0x21;
constexpr uint8_t CMD_UPDATE_CTRL2         = 0x22;
constexpr uint8_t CMD_WRITE_RAM_BW         = 0x24;
constexpr uint8_t CMD_WRITE_RAM_RED        = 0x26;
constexpr uint8_t CMD_BORDER_WAVEFORM      = 0x3C;
constexpr uint8_t CMD_SET_RAM_X_RANGE      = 0x44;
constexpr uint8_t CMD_SET_RAM_Y_RANGE      = 0x45;
constexpr uint8_t CMD_AUTO_WRITE_BW_RAM    = 0x46;
constexpr uint8_t CMD_AUTO_WRITE_RED_RAM   = 0x47;
constexpr uint8_t CMD_SET_RAM_X_COUNTER    = 0x4E;
constexpr uint8_t CMD_SET_RAM_Y_COUNTER    = 0x4F;

// Seeed Sticky vendor sequences (verified in CrossNext/FreeInkDisplay Ssd1677Driver)
constexpr uint8_t SEQ_STICKY_FULL          = 0xF7;
constexpr uint8_t SEQ_STICKY_FAST_DU       = 0xFF;
constexpr uint8_t BORDER_STICKY_FULL       = 0x01;
constexpr uint8_t BORDER_STICKY_FAST       = 0x80;

}  // namespace

StickySsd1677::StickySsd1677(SPIClass& spi, int8_t cs, int8_t dc, int8_t rst, int8_t busy)
    : Adafruit_GFX(kNativeWidth, kNativeHeight),
      spi_(spi),
      cs_(cs),
      dc_(dc),
      rst_(rst),
      busy_(busy) {
  std::memset(fb_, 0xFF, sizeof(fb_));
}

void StickySsd1677::hardwareReset() {
  digitalWrite(rst_, HIGH);
  delay(20);
  digitalWrite(rst_, LOW);
  delay(10);
  digitalWrite(rst_, HIGH);
  delay(20);
  waitBusy(2000);
}

void StickySsd1677::waitBusy(uint32_t timeoutMs) {
  const uint32_t start = millis();
  while (digitalRead(busy_) == HIGH) {
    if ((millis() - start) >= timeoutMs) {
      Serial.println("[epd] waitBusy timeout");
      break;
    }
    delay(2);
  }
}

void StickySsd1677::writeCmd(uint8_t cmd) {
  spi_.beginTransaction(SPISettings(kEpdSpiHz, MSBFIRST, SPI_MODE0));
  digitalWrite(dc_, LOW);
  digitalWrite(cs_, LOW);
  spi_.transfer(cmd);
  digitalWrite(cs_, HIGH);
  spi_.endTransaction();
}

void StickySsd1677::writeData(uint8_t data) {
  spi_.beginTransaction(SPISettings(kEpdSpiHz, MSBFIRST, SPI_MODE0));
  digitalWrite(dc_, HIGH);
  digitalWrite(cs_, LOW);
  spi_.transfer(data);
  digitalWrite(cs_, HIGH);
  spi_.endTransaction();
}

void StickySsd1677::writeDataBulk(const uint8_t* data, size_t len) {
  spi_.beginTransaction(SPISettings(kEpdSpiHz, MSBFIRST, SPI_MODE0));
  digitalWrite(dc_, HIGH);
  digitalWrite(cs_, LOW);
  spi_.writeBytes(data, len);
  digitalWrite(cs_, HIGH);
  spi_.endTransaction();
}

void StickySsd1677::setFullRamWindow() {
  // Gates are physically reversed on this panel: X-increment, Y-decrement (0x01).
  writeCmd(CMD_DATA_ENTRY_MODE);
  writeData(0x01);

  writeCmd(CMD_SET_RAM_X_RANGE);
  writeData(0x00);
  writeData(0x00);
  writeData((kNativeWidth - 1) & 0xFF);
  writeData((kNativeWidth - 1) >> 8);

  writeCmd(CMD_SET_RAM_Y_RANGE);
  writeData((kNativeHeight - 1) & 0xFF);
  writeData((kNativeHeight - 1) >> 8);
  writeData(0x00);
  writeData(0x00);

  writeCmd(CMD_SET_RAM_X_COUNTER);
  writeData(0x00);
  writeData(0x00);

  writeCmd(CMD_SET_RAM_Y_COUNTER);
  writeData((kNativeHeight - 1) & 0xFF);
  writeData((kNativeHeight - 1) >> 8);
}

void StickySsd1677::begin() {
  pinMode(cs_, OUTPUT);
  pinMode(dc_, OUTPUT);
  pinMode(rst_, OUTPUT);
  pinMode(busy_, INPUT);
  digitalWrite(cs_, HIGH);
  digitalWrite(dc_, HIGH);

  hardwareReset();

  writeCmd(CMD_SW_RESET);
  delay(10);
  waitBusy(2000);

  writeCmd(CMD_TEMP_SENSOR_CTRL);
  writeData(0x80);  // Internal temperature sensor

  // Booster soft-start (Seeed Sticky vendor values)
  writeCmd(CMD_BOOSTER_SOFT_START);
  writeData(0xAE);
  writeData(0xC7);
  writeData(0xC3);
  writeData(0xC0);
  writeData(0x80);

  // Driver output control (480 gates, SM=1 interlaced)
  writeCmd(CMD_DRIVER_OUTPUT_CTRL);
  writeData((kNativeHeight - 1) & 0xFF);
  writeData((kNativeHeight - 1) >> 8);
  writeData(0x02);

  writeCmd(CMD_BORDER_WAVEFORM);
  writeData(BORDER_STICKY_FULL);

  setFullRamWindow();

  // Seed both controller RAM planes to white.
  writeCmd(CMD_AUTO_WRITE_BW_RAM);
  writeData(0xF7);
  waitBusy(2000);

  writeCmd(CMD_AUTO_WRITE_RED_RAM);
  writeData(0xF7);
  waitBusy(2000);

  // Portrait (480x800) right-side up on reTerminal Sticky.
  setRotation(3);
  clearBuffer(0xFFFF);
}

void StickySsd1677::clearBuffer(uint16_t color) {
  std::memset(fb_, (color == 0) ? 0x00 : 0xFF, sizeof(fb_));
}

void StickySsd1677::fillScreen(uint16_t color) {
  clearBuffer(color);
}

void StickySsd1677::drawPixel(int16_t x, int16_t y, uint16_t color) {
  if (x < 0 || y < 0 || x >= width() || y >= height()) {
    return;
  }

  int16_t nx = x;
  int16_t ny = y;
  switch (getRotation()) {
    case 1:
      nx = kNativeWidth - 1 - y;
      ny = x;
      break;
    case 2:
      nx = kNativeWidth - 1 - x;
      ny = kNativeHeight - 1 - y;
      break;
    case 3:
      nx = y;
      ny = kNativeHeight - 1 - x;
      break;
    case 0:
    default:
      break;
  }

  const size_t  byteIdx = static_cast<size_t>(ny) * (kNativeWidth / 8) + static_cast<size_t>(nx >> 3);
  const uint8_t bitMask = static_cast<uint8_t>(0x80u >> (nx & 7));
  if (color == 0) {
    fb_[byteIdx] &= static_cast<uint8_t>(~bitMask);  // 0 = black
  } else {
    fb_[byteIdx] |= bitMask;                         // 1 = white
  }
}

void StickySsd1677::refreshFull() {
  setFullRamWindow();
  writeCmd(CMD_WRITE_RAM_BW);
  writeDataBulk(fb_, kBufferSize);
  writeCmd(CMD_WRITE_RAM_RED);
  writeDataBulk(fb_, kBufferSize);

  writeCmd(CMD_UPDATE_CTRL1);
  writeData(0x40);  // Bypass RED for full refresh
  writeCmd(CMD_BORDER_WAVEFORM);
  writeData(BORDER_STICKY_FULL);
  writeCmd(CMD_UPDATE_CTRL2);
  writeData(SEQ_STICKY_FULL);
  writeCmd(CMD_MASTER_ACTIVATION);
  waitBusy(5000);

  // Keep BW & RED planes in sync as the exact baseline for subsequent fast refreshes.
  setFullRamWindow();
  writeCmd(CMD_WRITE_RAM_BW);
  writeDataBulk(fb_, kBufferSize);
  writeCmd(CMD_WRITE_RAM_RED);
  writeDataBulk(fb_, kBufferSize);
}

void StickySsd1677::refreshFast() {
  setFullRamWindow();
  // Write only the new frame to BW (0x24); RED (0x26) already holds the previous frame.
  writeCmd(CMD_WRITE_RAM_BW);
  writeDataBulk(fb_, kBufferSize);

  writeCmd(CMD_UPDATE_CTRL1);
  writeData(0x00);  // Differential compare BW (0x24) vs RED (0x26)
  writeCmd(CMD_BORDER_WAVEFORM);
  writeData(BORDER_STICKY_FAST);
  writeCmd(CMD_UPDATE_CTRL2);
  writeData(SEQ_STICKY_FAST_DU);
  writeCmd(CMD_MASTER_ACTIVATION);
  waitBusy(2000);

  // Sync both RAM planes to the newly displayed frame for the next differential update.
  setFullRamWindow();
  writeCmd(CMD_WRITE_RAM_BW);
  writeDataBulk(fb_, kBufferSize);
  writeCmd(CMD_WRITE_RAM_RED);
  writeDataBulk(fb_, kBufferSize);
}

void StickySsd1677::hibernate() {
  writeCmd(CMD_DEEP_SLEEP);
  writeData(0x01);
}

}  // namespace pocketbuddy
