#pragma once

#include <cstddef>

#include "board_hal.h"

namespace pocketbuddy {

// Displays a full-screen touch QWERTY + symbol keyboard.
// Returns true if the user tapped Save (writing up to outLen-1 chars to outBuf),
// or false if cancelled.
bool showTouchKeyboard(BoardHal& board,
                       const char* title,
                       const char* initialText,
                       char* outBuf,
                       size_t outLen,
                       bool allowEmpty = false);

}  // namespace pocketbuddy
