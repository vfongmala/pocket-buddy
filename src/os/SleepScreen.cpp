#include "SleepScreen.h"

#include <cstdio>

namespace pocketbuddy {

void drawSleepWallpaper(BoardHal& board, SleepWallpaperStyle style, const char* subtitle) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());

  board.clearBuffer();
  gfx.setTextColor(kColorBlack);
  gfx.setTextWrap(false);

  if (style == SleepWallpaperStyle::Blank) {
    return;
  }

  if (style == SleepWallpaperStyle::Geometric) {
    for (int16_t y = 40; y < h - 120; y += 48) {
      for (int16_t x = 32; x < w - 32; x += 48) {
        gfx.drawRect(x, y, 24, 24, kColorBlack);
      }
    }
    gfx.fillRect(60, h / 2 - 64, w - 120, 128, kColorWhite);
    gfx.drawRect(60, h / 2 - 64, w - 120, 128, kColorBlack);
    gfx.drawRect(64, h / 2 - 60, w - 128, 120, kColorBlack);
  }

  const char* title = "pocket-buddy";
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.setTextSize(3);
  gfx.getTextBounds(title, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor((w - static_cast<int16_t>(tw)) / 2, h / 2 - 24);
  gfx.print(title);

  const char* sub = (subtitle != nullptr) ? subtitle : "Press OK to wake";
  gfx.setTextSize(2);
  gfx.getTextBounds(sub, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor((w - static_cast<int16_t>(tw)) / 2, h / 2 + 22);
  gfx.print(sub);
}

}  // namespace pocketbuddy
