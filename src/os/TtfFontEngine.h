#pragma once

#include <Adafruit_GFX.h>
#include <cstddef>
#include <cstdint>
#include "board_hal.h"

namespace pocketbuddy {

// PSRAM-backed TrueType font rasteriser (stb_truetype) with a 1-bit glyph cache.
// Falls back cleanly to Adafruit_GFX's built-in bitmap font when no .ttf is loaded.
class TtfFontEngine {
 public:
  TtfFontEngine() = default;
  ~TtfFontEngine();

  bool loadFromSd(BoardHal& board, const char* fontName);
  void unload();
  bool isLoaded() const { return loaded_; }
  const char* loadedName() const { return name_; }

  // Draws UTF-8 text where y is the top of the line box.
  void drawText(Adafruit_GFX& gfx, int16_t x, int16_t y, const char* utf8,
                uint16_t pixelHeight, uint16_t color);

  uint16_t measureText(const char* utf8, uint16_t pixelHeight);
  uint16_t lineHeight(uint16_t pixelHeight);

  // Maps Base OS preset (1=Small, 2=Medium, 3=Large) to readable e-ink pixel height.
  static uint16_t presetToPixelHeight(uint8_t preset);

 private:
  struct GlyphEntry {
    uint32_t codepoint = 0;
    uint16_t px_height = 0;
    int16_t  w         = 0;
    int16_t  h         = 0;
    int16_t  xoff      = 0;
    int16_t  yoff      = 0;
    int16_t  advance   = 0;
    uint8_t* bits      = nullptr;  // 1-bit packed rows, allocated in PSRAM
    bool     used      = false;
  };

  static constexpr size_t kCacheSlots = 512;

  static uint32_t nextUtf8(const char*& p);
  const GlyphEntry* getGlyph(uint32_t cp, uint16_t pxHeight);
  void clearCache();

  uint8_t*    font_data_ = nullptr;
  size_t      font_size_ = 0;
  void*       font_info_ = nullptr;  // stbtt_fontinfo* in PSRAM
  GlyphEntry* cache_     = nullptr;  // kCacheSlots in PSRAM
  bool        loaded_    = false;
  char        name_[48]  = {};
};

}  // namespace pocketbuddy
