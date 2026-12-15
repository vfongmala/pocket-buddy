#pragma once

#include <cstdint>

#include "board_hal.h"
#include "os/AppRegistry.h"
#include "os/SystemSettings.h"

namespace pocketbuddy {

struct BlePollResult {
  bool activity         = false;  // Any BLE command/data processed (resets idle timer)
  bool needsRefresh     = false;  // Apps/files/connection state changed -> redraw header/UI
  bool startConnectMode = false;  // Phone requested Connect Mode Wi-Fi Web UI
};

class BleService {
 public:
  // Starts NimBLE GATT server & advertising as "PocketBuddy". Safe to call if already active.
  static bool begin(BoardHal& board, const SystemSettings& settings, const AppRegistry& registry);

  // Stops advertising and deinitialises NimBLE to free RAM & radio before apps or deep sleep.
  static void stop();

  // Processes queued BLE control commands & completed transfers safely on the main loop task.
  static void poll(BoardHal& board, SystemSettings& settings, AppRegistry& registry,
                   BlePollResult& out);

  // Updates the INFO characteristic JSON snapshot (e.g. after Wi-Fi/battery/apps change).
  static void refreshInfo(BoardHal& board, const AppRegistry& registry);

  static bool isActive();
  static bool isConnected();
};

}  // namespace pocketbuddy
