#include "ImageRenderer.h"

#include <Arduino.h>
#include <cstring>
#include <stb_config.h>

#include "board_hal.h"

namespace pocketbuddy {

bool ImageRenderer::probe(const uint8_t* data, size_t len, uint16_t* outW, uint16_t* outH) {
  if (data == nullptr || len == 0) return false;
  int w = 0, h = 0, comp = 0;
  if (!stbi_info_from_memory(data, static_cast<int>(len), &w, &h, &comp) || w <= 0 || h <= 0) {
    return false;
  }
  if (outW != nullptr) *outW = static_cast<uint16_t>(w > 65535 ? 65535 : w);
  if (outH != nullptr) *outH = static_cast<uint16_t>(h > 65535 ? 65535 : h);
  return true;
}

bool ImageRenderer::draw(Adafruit_GFX& gfx,
                         int16_t x, int16_t y, uint16_t maxW, uint16_t maxH,
                         const uint8_t* data, size_t len,
                         uint16_t* outDrawnW, uint16_t* outDrawnH) {
  if (data == nullptr || len == 0 || maxW == 0 || maxH == 0) {
    return false;
  }

  int srcW = 0, srcH = 0, comp = 0;
  // Decode directly to 1-channel 8-bit grayscale in PSRAM (via pb_stb_malloc).
  unsigned char* gray = stbi_load_from_memory(
      data, static_cast<int>(len), &srcW, &srcH, &comp, 1);
  if (gray == nullptr || srcW <= 0 || srcH <= 0) {
    if (gray != nullptr) stbi_image_free(gray);
    return false;
  }

  // Compute aspect-preserving target dimensions (never upscale tiny icons beyond 2x).
  float scaleW = static_cast<float>(maxW) / static_cast<float>(srcW);
  float scaleH = static_cast<float>(maxH) / static_cast<float>(srcH);
  float scale  = (scaleW < scaleH) ? scaleW : scaleH;
  if (scale > 1.0f) scale = 1.0f;

  const uint16_t dstW = static_cast<uint16_t>(srcW * scale + 0.5f);
  const uint16_t dstH = static_cast<uint16_t>(srcH * scale + 0.5f);
  if (dstW == 0 || dstH == 0) {
    stbi_image_free(gray);
    return false;
  }

  const int16_t drawX = x + static_cast<int16_t>((maxW - dstW) / 2);
  const int16_t drawY = y;

  // Two-row Floyd-Steinberg error diffusion buffer in PSRAM (int16_t fixed-point).
  const size_t rowLen = static_cast<size_t>(dstW) + 2;
  auto* errCur  = static_cast<int16_t*>(pb_stb_malloc(rowLen * sizeof(int16_t)));
  auto* errNext = static_cast<int16_t*>(pb_stb_malloc(rowLen * sizeof(int16_t)));
  if (errCur == nullptr || errNext == nullptr) {
    if (errCur != nullptr) pb_stb_free(errCur);
    if (errNext != nullptr) pb_stb_free(errNext);
    stbi_image_free(gray);
    return false;
  }
  std::memset(errCur, 0, rowLen * sizeof(int16_t));
  std::memset(errNext, 0, rowLen * sizeof(int16_t));

  for (uint16_t dy = 0; dy < dstH; ++dy) {
    const int sy0 = (static_cast<int>(dy) * srcH) / dstH;
    const int sy1 = ((static_cast<int>(dy + 1) * srcH) / dstH);
    const int yEnd = (sy1 > sy0) ? sy1 : (sy0 + 1);

    for (uint16_t dx = 0; dx < dstW; ++dx) {
      const int sx0 = (static_cast<int>(dx) * srcW) / dstW;
      const int sx1 = ((static_cast<int>(dx + 1) * srcW) / dstW);
      const int xEnd = (sx1 > sx0) ? sx1 : (sx0 + 1);

      // Box-average downsampling for crisp anti-aliased source grayscale.
      uint32_t sum = 0;
      uint32_t cnt = 0;
      for (int sy = sy0; sy < yEnd && sy < srcH; ++sy) {
        const unsigned char* rowPtr = gray + static_cast<size_t>(sy) * static_cast<size_t>(srcW);
        for (int sx = sx0; sx < xEnd && sx < srcW; ++sx) {
          sum += rowPtr[sx];
          ++cnt;
        }
      }
      int16_t val = static_cast<int16_t>((cnt > 0 ? (sum / cnt) : 255u)) + errCur[dx + 1];
      if (val < 0)   val = 0;
      if (val > 255) val = 255;

      const bool isWhite = (val >= 128);
      gfx.drawPixel(drawX + static_cast<int16_t>(dx),
                    drawY + static_cast<int16_t>(dy),
                    isWhite ? kColorWhite : kColorBlack);

      const int16_t err = val - (isWhite ? 255 : 0);
      errCur[dx + 2]  += static_cast<int16_t>((err * 7) / 16);
      errNext[dx]     += static_cast<int16_t>((err * 3) / 16);
      errNext[dx + 1] += static_cast<int16_t>((err * 5) / 16);
      errNext[dx + 2] += static_cast<int16_t>((err * 1) / 16);
    }

    // Swap error rows and clear next row.
    int16_t* tmp = errCur;
    errCur       = errNext;
    errNext      = tmp;
    std::memset(errNext, 0, rowLen * sizeof(int16_t));
  }

  pb_stb_free(errCur);
  pb_stb_free(errNext);
  stbi_image_free(gray);

  if (outDrawnW != nullptr) *outDrawnW = dstW;
  if (outDrawnH != nullptr) *outDrawnH = dstH;
  return true;
}

}  // namespace pocketbuddy
