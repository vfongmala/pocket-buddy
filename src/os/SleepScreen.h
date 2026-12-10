#pragma once

#include <cstddef>

#include "SystemSettings.h"
#include "board_hal.h"

namespace pocketbuddy {

constexpr const char* kWallpapersDir = "/wallpapers";

struct WallpaperEntry {
  char name[64] = {};
};

// Scans /wallpapers/ on microSD for supported image files (.jpg/.jpeg/.png/.bmp/.gif).
size_t listCustomWallpapers(BoardHal& board, WallpaperEntry* out, size_t maxEntries);

void drawSleepWallpaper(BoardHal& board,
                        SleepWallpaperStyle style,
                        const char* subtitle = nullptr,
                        const char* customFile = nullptr,
                        char* outNotice = nullptr,
                        size_t outNoticeLen = 0);

}  // namespace pocketbuddy
