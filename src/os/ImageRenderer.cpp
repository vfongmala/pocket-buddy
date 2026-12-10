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

bool ImageRenderer::drawCover(Adafruit_GFX& gfx,
                              int16_t x, int16_t y, uint16_t targetW, uint16_t targetH,
                              const uint8_t* data, size_t len) {
  if (data == nullptr || len == 0 || targetW == 0 || targetH == 0) {
    return false;
  }

  int srcW = 0, srcH = 0, comp = 0;
  if (!stbi_info_from_memory(data, static_cast<int>(len), &srcW, &srcH, &comp) ||
      srcW <= 0 || srcH <= 0) {
    Serial.println("[img] drawCover: unsupported or corrupt image");
    return false;
  }
  const uint64_t approxBytes =
      static_cast<uint64_t>(srcW) * static_cast<uint64_t>(srcH) *
      static_cast<uint64_t>(comp > 0 ? comp : 3);
  const size_t freePsram = ESP.getFreePsram();
  if (approxBytes + 512u * 1024u > static_cast<uint64_t>(freePsram)) {
    Serial.printf("[img] drawCover: %dx%dx%d too large for PSRAM (%u KB free)\n",
                  srcW, srcH, comp, static_cast<unsigned>(freePsram / 1024u));
    return false;
  }

  unsigned char* gray = stbi_load_from_memory(
      data, static_cast<int>(len), &srcW, &srcH, &comp, 1);
  if (gray == nullptr || srcW <= 0 || srcH <= 0) {
    if (gray != nullptr) stbi_image_free(gray);
    Serial.println("[img] drawCover: stbi_load_from_memory failed");
    return false;
  }

  // Compute centered crop box in source pixel coordinates that matches target aspect ratio.
  const float targetAspect = static_cast<float>(targetW) / static_cast<float>(targetH);
  const float srcAspect    = static_cast<float>(srcW) / static_cast<float>(srcH);

  float cropX = 0.0f;
  float cropY = 0.0f;
  float cropW = static_cast<float>(srcW);
  float cropH = static_cast<float>(srcH);
  if (srcAspect > targetAspect) {
    cropW = cropH * targetAspect;
    cropX = (static_cast<float>(srcW) - cropW) * 0.5f;
  } else {
    cropH = cropW / targetAspect;
    cropY = (static_cast<float>(srcH) - cropH) * 0.5f;
  }

  const size_t rowLen = static_cast<size_t>(targetW) + 2;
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

  const float stepX = cropW / static_cast<float>(targetW);
  const float stepY = cropH / static_cast<float>(targetH);
  const bool  downscale = (stepX > 1.25f || stepY > 1.25f);

  for (uint16_t dy = 0; dy < targetH; ++dy) {
    if ((dy & 15u) == 0u) {
      yield();
    }
    const float fy0 = cropY + static_cast<float>(dy) * stepY;
    const float fy1 = fy0 + stepY;
    int sy0 = static_cast<int>(fy0);
    int sy1 = static_cast<int>(fy1);
    if (sy0 < 0) sy0 = 0;
    if (sy0 >= srcH) sy0 = srcH - 1;
    if (sy1 <= sy0) sy1 = sy0 + 1;
    if (sy1 > srcH) sy1 = srcH;

    for (uint16_t dx = 0; dx < targetW; ++dx) {
      const float fx0 = cropX + static_cast<float>(dx) * stepX;
      int16_t sample = 255;

      if (downscale) {
        int sx0 = static_cast<int>(fx0);
        int sx1 = static_cast<int>(fx0 + stepX);
        if (sx0 < 0) sx0 = 0;
        if (sx0 >= srcW) sx0 = srcW - 1;
        if (sx1 <= sx0) sx1 = sx0 + 1;
        if (sx1 > srcW) sx1 = srcW;

        uint32_t sum = 0;
        uint32_t cnt = 0;
        for (int sy = sy0; sy < sy1; ++sy) {
          const unsigned char* rowPtr = gray + static_cast<size_t>(sy) * static_cast<size_t>(srcW);
          for (int sx = sx0; sx < sx1; ++sx) {
            sum += rowPtr[sx];
            ++cnt;
          }
        }
        sample = static_cast<int16_t>(cnt > 0 ? (sum / cnt) : 255u);
      } else {
        // Bilinear interpolation for smooth upscaling or ~1:1 images.
        const float fx = fx0;
        const float fy = fy0;
        int x0 = static_cast<int>(fx);
        int y0 = static_cast<int>(fy);
        int x1 = x0 + 1;
        int y1 = y0 + 1;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x0 >= srcW) x0 = srcW - 1;
        if (y0 >= srcH) y0 = srcH - 1;
        if (x1 >= srcW) x1 = srcW - 1;
        if (y1 >= srcH) y1 = srcH - 1;

        const float wx = fx - static_cast<float>(x0);
        const float wy = fy - static_cast<float>(y0);
        const float p00 = static_cast<float>(gray[static_cast<size_t>(y0) * srcW + x0]);
        const float p10 = static_cast<float>(gray[static_cast<size_t>(y0) * srcW + x1]);
        const float p01 = static_cast<float>(gray[static_cast<size_t>(y1) * srcW + x0]);
        const float p11 = static_cast<float>(gray[static_cast<size_t>(y1) * srcW + x1]);
        const float top = p00 + (p10 - p00) * wx;
        const float bot = p01 + (p11 - p01) * wx;
        sample = static_cast<int16_t>(top + (bot - top) * wy + 0.5f);
      }

      int16_t val = sample + errCur[dx + 1];
      if (val < 0)   val = 0;
      if (val > 255) val = 255;

      const bool isWhite = (val >= 128);
      gfx.drawPixel(x + static_cast<int16_t>(dx),
                    y + static_cast<int16_t>(dy),
                    isWhite ? kColorWhite : kColorBlack);

      const int16_t err = val - (isWhite ? 255 : 0);
      errCur[dx + 2]  += static_cast<int16_t>((err * 7) / 16);
      errNext[dx]     += static_cast<int16_t>((err * 3) / 16);
      errNext[dx + 1] += static_cast<int16_t>((err * 5) / 16);
      errNext[dx + 2] += static_cast<int16_t>((err * 1) / 16);
    }

    int16_t* tmp = errCur;
    errCur       = errNext;
    errNext      = tmp;
    std::memset(errNext, 0, rowLen * sizeof(int16_t));
  }

  pb_stb_free(errCur);
  pb_stb_free(errNext);
  stbi_image_free(gray);
  return true;
}

}  // namespace pocketbuddy
