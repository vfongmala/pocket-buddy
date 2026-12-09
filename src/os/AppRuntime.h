#pragma once

#include "AppRegistry.h"
#include "SystemSettings.h"
#include "TtfFontEngine.h"
#include "board_hal.h"
#include "host_api.h"

namespace pocketbuddy {

struct AppRunResult {
  bool        launched = false;
  int         exit_code = 0;
  char        error_msg[64] = {};
};

class AppRuntime {
 public:
  // Registers the HostApi export symbol with espressif/elf_loader. Call once at boot.
  static void init(BoardHal& board, const SystemSettings& settings, TtfFontEngine& fontEngine);

  // Updates global settings reflected in HostApi (e.g. font size preset).
  static void syncSettings(const SystemSettings& settings);

  // Loads, relocates, and executes an external .elf app from microSD.
  // Returns when the app exits back to Launcher (or never returns if app enters deep sleep).
  static AppRunResult runApp(const AppEntry& app, PbWakeReason wakeReason);
};

}  // namespace pocketbuddy
