#pragma once

#include <cstddef>

#include "board_hal.h"

namespace pocketbuddy {

// Displays a full-screen touch QWERTY keyboard.
// Returns true if the user tapped Save with a non-empty string (written to outBuf),
// or false if cancelled.
bool showTouchKeyboard(BoardHal& board,
                       const char* title,
                       const char* initialText,
                       char* outBuf,
                       size_t outLen);

}  // namespace pocketbuddy
