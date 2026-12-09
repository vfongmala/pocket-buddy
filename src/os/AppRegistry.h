#pragma once

#include <cstddef>
#include <cstdint>
#include "board_hal.h"

namespace pocketbuddy {

struct AppEntry {
  char     id[64]           = {};
  char     name[48]         = {};
  char     version[16]      = {};
  char     elf_path[128]    = {};  // Full SD path, e.g. /apps/com.pocketbuddy.hello/bin/esp32s3.elf
  uint32_t min_host_api     = 1;
  uint32_t required_caps    = CAP_NONE;
  bool     compatible       = false;
  char     incompat_msg[48] = {};
};

class AppRegistry {
 public:
  static constexpr size_t kMaxApps = 16;

  void            scan(BoardHal& board);
  size_t          count() const { return count_; }
  const AppEntry& at(size_t idx) const { return apps_[idx]; }
  const AppEntry* findById(const char* id) const;

 private:
  static uint32_t capNameToFlag(const char* name);

  AppEntry apps_[kMaxApps];
  size_t   count_ = 0;
};

}  // namespace pocketbuddy
