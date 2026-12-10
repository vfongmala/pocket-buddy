#pragma once

#include <Adafruit_GFX.h>
#include <cstddef>
#include <cstdint>

namespace pocketbuddy {

// PSRAM-backed image decoder (JPEG/PNG/BMP/GIF via stb_image) with
// proportional scaling and Floyd-Steinberg 1-bit dithering for e-paper.
class ImageRenderer {
 public:
  // Fast header-only probe (no full pixel decode).
  static bool probe(const uint8_t* data, size_t len, uint16_t* outW, uint16_t* outH);

  // Decodes, scales to fit (maxW, maxH) preserving aspect ratio, dithers to 1-bit,
  // and draws centered horizontally inside [x, x + maxW).
  static bool draw(Adafruit_GFX& gfx,
                   int16_t x, int16_t y, uint16_t maxW, uint16_t maxH,
                   const uint8_t* data, size_t len,
                   uint16_t* outDrawnW, uint16_t* outDrawnH);

  // Decodes, aspect-fills (center-crops) to cover targetW x targetH completely,
  // dithers to 1-bit Floyd-Steinberg, and draws at (x, y).
  static bool drawCover(Adafruit_GFX& gfx,
                        int16_t x, int16_t y, uint16_t targetW, uint16_t targetH,
                        const uint8_t* data, size_t len);
};

}  // namespace pocketbuddy
