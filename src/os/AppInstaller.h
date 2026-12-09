#pragma once

#include <cstddef>
#include "board_hal.h"

namespace pocketbuddy {

struct InstallResult {
  bool ok           = false;
  char app_id[64]   = {};
  char app_name[48] = {};
  char error[64]    = {};
};

class AppInstaller {
 public:
  // Validates and installs a .pba ZIP archive from microSD into /apps/<app-id>/.
  static InstallResult installPba(BoardHal& board, const char* pbaSdPath);

  // Recursively deletes a file or directory on microSD.
  static bool removeRecursive(BoardHal& board, const char* sdPath);
};

}  // namespace pocketbuddy
