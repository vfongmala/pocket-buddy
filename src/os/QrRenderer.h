#pragma once

#include <Adafruit_GFX.h>
#include <cstdint>

namespace pocketbuddy {

class QrRenderer {
 public:
  // Renders a crisp 1-bit QR code centered inside (x, y, boxSize, boxSize)
  // with a white quiet zone around the modules.
  static bool draw(Adafruit_GFX& gfx,
                   int16_t x,
                   int16_t y,
                   int16_t boxSize,
                   const char* payload,
                   uint16_t fgColor = 0,
                   uint16_t bgColor = 1);
};

}  // namespace pocketbuddy
