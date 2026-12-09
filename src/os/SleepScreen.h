#pragma once

#include "SystemSettings.h"
#include "board_hal.h"

namespace pocketbuddy {

void drawSleepWallpaper(BoardHal& board, SleepWallpaperStyle style, const char* subtitle = nullptr);

}  // namespace pocketbuddy
