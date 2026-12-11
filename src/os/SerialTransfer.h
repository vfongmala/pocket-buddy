#pragma once

#include "board_hal.h"
#include "os/AppRegistry.h"

namespace pocketbuddy {

class SerialTransfer {
 public:
  // Polls USB Serial for PB_XFER commands (PING, INSTALL, PUT).
  // Returns true if a transfer command was handled (resets idle timer).
  // Sets outNeedsRefresh=true if apps/files changed and UI should redraw.
  static bool poll(BoardHal& board, AppRegistry& registry, bool& outNeedsRefresh);
};

}  // namespace pocketbuddy
