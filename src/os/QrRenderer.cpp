#include "QrRenderer.h"

#include <cstdlib>
#include <cstring>
#include <qrcode.h>

namespace pocketbuddy {

bool QrRenderer::draw(Adafruit_GFX& gfx,
                      int16_t x,
                      int16_t y,
                      int16_t boxSize,
                      const char* payload,
                      uint16_t fgColor,
                      uint16_t bgColor) {
  if (payload == nullptr || payload[0] == '\0' || boxSize < 40) {
    return false;
  }

  // Pick smallest QR version (ECC_LOW byte capacity) that fits the payload.
  const size_t len = std::strlen(payload);
  uint8_t version = 3;
  if (len <= 32)       version = 2;   // 25x25
  else if (len <= 53)  version = 3;   // 29x29
  else if (len <= 78)  version = 4;   // 33x33
  else if (len <= 106) version = 5;   // 37x37
  else if (len <= 134) version = 6;   // 41x41
  else if (len <= 230) version = 9;   // 53x53
  else if (len <= 271) version = 10;  // 57x57
  else return false;

  const uint16_t bufSz = qrcode_getBufferSize(version);
  uint8_t* qrBuf = static_cast<uint8_t*>(std::malloc(bufSz));
  if (qrBuf == nullptr) return false;

  QRCode qr;
  const int8_t rc = qrcode_initText(&qr, qrBuf, version, ECC_LOW, payload);
  if (rc != 0) {
    std::free(qrBuf);
    return false;
  }

  // Include a 2-module quiet zone on every side for reliable camera scanning.
  constexpr int16_t kQuietModules = 2;
  const int16_t totalModules = static_cast<int16_t>(qr.size) + (kQuietModules * 2);
  int16_t scale = boxSize / totalModules;
  if (scale < 1) scale = 1;

  const int16_t renderedPx = totalModules * scale;
  const int16_t originX = x + (boxSize - renderedPx) / 2;
  const int16_t originY = y + (boxSize - renderedPx) / 2;

  gfx.fillRect(originX, originY, renderedPx, renderedPx, bgColor);

  const int16_t modX0 = originX + kQuietModules * scale;
  const int16_t modY0 = originY + kQuietModules * scale;
  for (uint8_t cy = 0; cy < qr.size; ++cy) {
    for (uint8_t cx = 0; cx < qr.size; ++cx) {
      if (qrcode_getModule(&qr, cx, cy)) {
        gfx.fillRect(modX0 + static_cast<int16_t>(cx) * scale,
                     modY0 + static_cast<int16_t>(cy) * scale,
                     scale, scale, fgColor);
      }
    }
  }

  std::free(qrBuf);
  return true;
}

}  // namespace pocketbuddy
