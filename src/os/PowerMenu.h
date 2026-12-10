#pragma once

#include "SystemSettings.h"
#include "board_hal.h"

namespace pocketbuddy {

enum class PowerAction : uint8_t {
  Cancel = 0,
  Sleep,
  PowerOff,
  Restart,
};

// Shows a centered Power Menu modal over the current screen (works from both
// Base OS screens and running external .elf apps). Restores the previous
// framebuffer cleanly if the user cancels.
PowerAction showPowerMenu(BoardHal& board, const SystemSettings& settings);

}  // namespace pocketbuddy
