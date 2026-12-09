#pragma once

#include "AppRegistry.h"
#include "SystemSettings.h"
#include "board_hal.h"

namespace pocketbuddy {

// On-demand Wi-Fi Connect Mode (STA with SoftAP fallback + mDNS + local HTTP Web UI/API).
// Wi-Fi is completely disabled again when run() returns.
class ConnectMode {
 public:
  static void run(BoardHal& board, SystemSettings& settings, AppRegistry& registry);
};

}  // namespace pocketbuddy
