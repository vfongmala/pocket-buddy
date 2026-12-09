#pragma once

#include <SD.h>
#include <cstddef>
#include <cstdint>
#include "board_hal.h"

namespace pocketbuddy {

struct ZipEntry {
  char     name[128]         = {};
  uint16_t method            = 0;  // 0 = STORE, 8 = DEFLATE
  uint32_t compressed_size   = 0;
  uint32_t uncompressed_size = 0;
  uint32_t local_hdr_offset  = 0;
  bool     is_dir            = false;
};

// Lightweight ZIP archive reader backed by microSD + ESP32 ROM miniz (tinfl) + PSRAM.
// Shared between .pba app installation (Phase 3) and .epub reading (Phase 2).
class ZipArchive {
 public:
  static constexpr size_t kMaxEntries = 512;

  ZipArchive() = default;
  ~ZipArchive();
  ZipArchive(const ZipArchive&) = delete;
  ZipArchive& operator=(const ZipArchive&) = delete;

  bool open(BoardHal& board, const char* sdPath);
  void close();

  size_t          entryCount() const { return count_; }
  const ZipEntry& entry(size_t idx) const { return entries_[idx]; }
  int             findEntry(const char* name) const;

  // Allocates uncompressed payload in PSRAM (caller frees with heap_caps_free).
  bool extractToMemory(size_t idx, uint8_t** outBuf, size_t* outLen);

  // Extracts entry directly to a file on microSD (creating parent directories).
  bool extractToFile(size_t idx, const char* dstSdPath);

  static bool isSafeEntryName(const char* name);

 private:
  static uint16_t readU16(const uint8_t* p);
  static uint32_t readU32(const uint8_t* p);

  BoardHal* board_   = nullptr;
  File      file_;
  ZipEntry* entries_ = nullptr;
  size_t    count_   = 0;
};

}  // namespace pocketbuddy
