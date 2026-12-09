#include "TtfFontEngine.h"

#include <Arduino.h>
#include <SD.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <stb_config.h>

namespace pocketbuddy {

namespace {

uint8_t fallbackTextSize(uint16_t pxHeight) {
  if (pxHeight <= 14) return 1;
  if (pxHeight <= 24) return 2;
  if (pxHeight <= 34) return 3;
  return 4;
}

}  // namespace

TtfFontEngine::~TtfFontEngine() {
  unload();
}

uint16_t TtfFontEngine::presetToPixelHeight(uint8_t preset) {
  switch (preset) {
    case 1:  return 20;
    case 3:  return 30;
    case 2:
    default: return 24;
  }
}

void TtfFontEngine::clearCache() {
  if (cache_ == nullptr) return;
  for (size_t i = 0; i < kCacheSlots; ++i) {
    if (cache_[i].bits != nullptr) {
      pb_stb_free(cache_[i].bits);
      cache_[i].bits = nullptr;
    }
    cache_[i].used = false;
  }
}

void TtfFontEngine::unload() {
  clearCache();
  if (cache_ != nullptr) {
    pb_stb_free(cache_);
    cache_ = nullptr;
  }
  if (font_info_ != nullptr) {
    pb_stb_free(font_info_);
    font_info_ = nullptr;
  }
  if (font_data_ != nullptr) {
    pb_stb_free(font_data_);
    font_data_ = nullptr;
  }
  font_size_ = 0;
  loaded_    = false;
  name_[0]   = '\0';
}

bool TtfFontEngine::loadFromSd(BoardHal& board, const char* fontName) {
  unload();
  if (!board.isSdMounted() || fontName == nullptr || fontName[0] == '\0') {
    return false;
  }

  char path[128];
  if (fontName[0] == '/') {
    std::snprintf(path, sizeof(path), "%s", fontName);
  } else {
    std::snprintf(path, sizeof(path), "/fonts/%s", fontName);
  }

  board.prepareSdSpi();
  File f = SD.open(path, FILE_READ);
  if (!f) {
    Serial.printf("[font] Cannot open %s\n", path);
    return false;
  }

  const size_t sz = static_cast<size_t>(f.size());
  if (sz < 256 || sz > 3u * 1024u * 1024u) {
    f.close();
    Serial.printf("[font] Unsupported size %u for %s\n", static_cast<unsigned>(sz), path);
    return false;
  }

  font_data_ = static_cast<uint8_t*>(pb_stb_malloc(sz));
  if (font_data_ == nullptr) {
    f.close();
    return false;
  }

  board.prepareSdSpi();
  const size_t got = f.read(font_data_, sz);
  f.close();
  if (got != sz) {
    unload();
    return false;
  }
  font_size_ = sz;

  auto* info = static_cast<stbtt_fontinfo*>(pb_stb_malloc(sizeof(stbtt_fontinfo)));
  if (info == nullptr || !stbtt_InitFont(info, font_data_, stbtt_GetFontOffsetForIndex(font_data_, 0))) {
    if (info != nullptr) pb_stb_free(info);
    unload();
    Serial.printf("[font] Invalid TTF: %s\n", path);
    return false;
  }
  font_info_ = info;

  cache_ = static_cast<GlyphEntry*>(pb_stb_malloc(kCacheSlots * sizeof(GlyphEntry)));
  if (cache_ == nullptr) {
    unload();
    return false;
  }
  std::memset(cache_, 0, kCacheSlots * sizeof(GlyphEntry));

  std::strncpy(name_, fontName, sizeof(name_) - 1);
  name_[sizeof(name_) - 1] = '\0';
  loaded_ = true;
  Serial.printf("[font] Loaded %s (%u KB into PSRAM)\n", name_, static_cast<unsigned>(sz / 1024));
  return true;
}

uint32_t TtfFontEngine::nextUtf8(const char*& p) {
  const uint8_t c0 = static_cast<uint8_t>(*p++);
  if (c0 < 0x80) return c0;
  if ((c0 & 0xE0) == 0xC0 && p[0]) {
    const uint8_t c1 = static_cast<uint8_t>(*p++);
    return ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
  }
  if ((c0 & 0xF0) == 0xE0 && p[0] && p[1]) {
    const uint8_t c1 = static_cast<uint8_t>(*p++);
    const uint8_t c2 = static_cast<uint8_t>(*p++);
    return ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
  }
  if ((c0 & 0xF8) == 0xF0 && p[0] && p[1] && p[2]) {
    const uint8_t c1 = static_cast<uint8_t>(*p++);
    const uint8_t c2 = static_cast<uint8_t>(*p++);
    const uint8_t c3 = static_cast<uint8_t>(*p++);
    return ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
  }
  return '?';
}

const TtfFontEngine::GlyphEntry* TtfFontEngine::getGlyph(uint32_t cp, uint16_t pxHeight) {
  if (!loaded_ || cache_ == nullptr || font_info_ == nullptr) {
    return nullptr;
  }

  const size_t slot = ((cp * 2654435761u) ^ (static_cast<uint32_t>(pxHeight) * 40503u)) % kCacheSlots;
  GlyphEntry& e = cache_[slot];
  if (e.used && e.codepoint == cp && e.px_height == pxHeight) {
    return &e;
  }

  // Evict previous glyph in this slot.
  if (e.bits != nullptr) {
    pb_stb_free(e.bits);
    e.bits = nullptr;
  }

  auto* info = static_cast<const stbtt_fontinfo*>(font_info_);
  const float scale = stbtt_ScaleForPixelHeight(info, static_cast<float>(pxHeight));

  int adv = 0, lsb = 0;
  stbtt_GetCodepointHMetrics(info, static_cast<int>(cp), &adv, &lsb);

  int w = 0, h = 0, xoff = 0, yoff = 0;
  unsigned char* gray = stbtt_GetCodepointBitmap(
      info, 0, scale, static_cast<int>(cp), &w, &h, &xoff, &yoff);

  e.codepoint = cp;
  e.px_height = pxHeight;
  e.w         = static_cast<int16_t>(w);
  e.h         = static_cast<int16_t>(h);
  e.xoff      = static_cast<int16_t>(xoff);
  e.yoff      = static_cast<int16_t>(yoff);
  e.advance   = static_cast<int16_t>(adv * scale + 0.5f);
  e.used      = true;

  if (gray != nullptr && w > 0 && h > 0) {
    const size_t rowBytes = static_cast<size_t>((w + 7) / 8);
    e.bits = static_cast<uint8_t*>(pb_stb_malloc(rowBytes * static_cast<size_t>(h)));
    if (e.bits != nullptr) {
      std::memset(e.bits, 0, rowBytes * static_cast<size_t>(h));
      // 1-bit threshold tuned for crisp e-ink reading contrast.
      for (int row = 0; row < h; ++row) {
        uint8_t* dstRow = e.bits + static_cast<size_t>(row) * rowBytes;
        const unsigned char* srcRow = gray + static_cast<size_t>(row) * static_cast<size_t>(w);
        for (int col = 0; col < w; ++col) {
          if (srcRow[col] >= 115) {
            dstRow[col >> 3] |= static_cast<uint8_t>(0x80u >> (col & 7));
          }
        }
      }
    }
    stbtt_FreeBitmap(gray, nullptr);
  } else if (gray != nullptr) {
    stbtt_FreeBitmap(gray, nullptr);
  }

  return &e;
}

uint16_t TtfFontEngine::lineHeight(uint16_t pixelHeight) {
  if (!loaded_ || font_info_ == nullptr) {
    return static_cast<uint16_t>(fallbackTextSize(pixelHeight) * 8 + 6);
  }
  auto* info = static_cast<const stbtt_fontinfo*>(font_info_);
  const float scale = stbtt_ScaleForPixelHeight(info, static_cast<float>(pixelHeight));
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(info, &ascent, &descent, &lineGap);
  const int lh = static_cast<int>((ascent - descent + lineGap) * scale + 0.5f);
  return static_cast<uint16_t>(lh > static_cast<int>(pixelHeight) ? lh : pixelHeight + 4);
}

uint16_t TtfFontEngine::measureText(const char* utf8, uint16_t pixelHeight) {
  if (utf8 == nullptr || utf8[0] == '\0') return 0;
  if (!loaded_) {
    const uint8_t sz = fallbackTextSize(pixelHeight);
    return static_cast<uint16_t>(std::strlen(utf8) * 6u * sz);
  }
  int32_t width = 0;
  const char* p = utf8;
  while (*p) {
    const uint32_t cp = nextUtf8(p);
    const GlyphEntry* g = getGlyph(cp, pixelHeight);
    if (g != nullptr) {
      width += g->advance;
    }
  }
  return static_cast<uint16_t>(width > 0 ? width : 0);
}

void TtfFontEngine::drawText(Adafruit_GFX& gfx, int16_t x, int16_t y, const char* utf8,
                             uint16_t pixelHeight, uint16_t color) {
  if (utf8 == nullptr || utf8[0] == '\0') return;
  if (!loaded_) {
    gfx.setTextWrap(false);
    gfx.setTextSize(fallbackTextSize(pixelHeight));
    gfx.setTextColor(color);
    gfx.setCursor(x, y);
    gfx.print(utf8);
    return;
  }

  auto* info = static_cast<const stbtt_fontinfo*>(font_info_);
  const float scale = stbtt_ScaleForPixelHeight(info, static_cast<float>(pixelHeight));
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(info, &ascent, &descent, &lineGap);
  const int16_t baseline = y + static_cast<int16_t>(ascent * scale + 0.5f);

  int16_t curX = x;
  const char* p = utf8;
  while (*p) {
    const uint32_t cp = nextUtf8(p);
    const GlyphEntry* g = getGlyph(cp, pixelHeight);
    if (g == nullptr) continue;

    if (g->bits != nullptr && g->w > 0 && g->h > 0) {
      const size_t rowBytes = static_cast<size_t>((g->w + 7) / 8);
      const int16_t gx = curX + g->xoff;
      const int16_t gy = baseline + g->yoff;
      for (int16_t row = 0; row < g->h; ++row) {
        const uint8_t* srcRow = g->bits + static_cast<size_t>(row) * rowBytes;
        for (int16_t col = 0; col < g->w; ++col) {
          if (srcRow[col >> 3] & (0x80u >> (col & 7))) {
            gfx.drawPixel(gx + col, gy + row, color);
          }
        }
      }
    }
    curX += g->advance;
  }
}

}  // namespace pocketbuddy
