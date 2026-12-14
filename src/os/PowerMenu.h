#pragma once

#include <cstdint>

#include "SystemSettings.h"
#include "board_hal.h"

namespace pocketbuddy {

enum class PowerAction : uint8_t {
  Cancel = 0,
  Sleep,
  PowerOff,
  Restart,
  SwitchProfile,
  GoToLauncher,
};

struct PowerMenuResult {
  PowerAction action     = PowerAction::Cancel;
  uint8_t     profile_id = 0;  // Valid when action == PowerAction::SwitchProfile
};

// Shows a full-screen Power Menu with quick profile switching and power actions.
// Works from both Base OS screens and running external .elf apps, restoring the
// previous framebuffer cleanly if the user cancels.
PowerMenuResult showPowerMenu(BoardHal& board, const SystemSettings& settings,
                              bool showGoToLauncher = false);

}  // namespace pocketbuddy
