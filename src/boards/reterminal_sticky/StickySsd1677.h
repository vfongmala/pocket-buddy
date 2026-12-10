#pragma once

#include <Adafruit_GFX.h>
#include <SPI.h>
#include <cstdint>

namespace pocketbuddy {

// Direct SSD1677 driver for Seeed Studio reTerminal Sticky (3.97" 800x480 B/W).
// Uses Seeed Sticky's vendor refresh sequences (0xF7 full / 0xFF fast DU partial)
// with 0x24/0x26 RAM sync after every refresh for crisp, ghost-free partial updates.
class StickySsd1677 final : public Adafruit_GFX {
 public:
  static constexpr uint16_t kNativeWidth  = 800;
  static constexpr uint16_t kNativeHeight = 480;
  static constexpr size_t   kBufferSize   = (kNativeWidth / 8) * kNativeHeight;  // 48,000 bytes

  StickySsd1677(SPIClass& spi, int8_t cs, int8_t dc, int8_t rst, int8_t busy);

  void begin();
  void clearBuffer(uint16_t color = 0xFFFF);
  void refreshFull();
  void refreshFast();
  void hibernate();
  const uint8_t* framebuffer() const { return fb_; }
  uint8_t*       framebuffer() { return fb_; }

  // Adafruit_GFX overrides
  void drawPixel(int16_t x, int16_t y, uint16_t color) override;
  void fillScreen(uint16_t color) override;

 private:
  static constexpr uint32_t kEpdSpiHz = 20000000;  // 20 MHz bulk writes

  void hardwareReset();
  void waitBusy(uint32_t timeoutMs = 5000);
  void writeCmd(uint8_t cmd);
  void writeData(uint8_t data);
  void writeDataBulk(const uint8_t* data, size_t len);
  void setFullRamWindow();

  SPIClass& spi_;
  int8_t    cs_;
  int8_t    dc_;
  int8_t    rst_;
  int8_t    busy_;

  uint8_t fb_[kBufferSize];
};

}  // namespace pocketbuddy
