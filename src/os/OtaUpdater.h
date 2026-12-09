#pragma once

#include <cstddef>
#include <cstdint>

namespace pocketbuddy {

struct OtaPullResult {
  bool ok           = false;
  bool up_to_date   = false;
  char version[32]  = {};
  char error[96]    = {};
};

class OtaUpdater {
 public:
  // Call once during boot after hardware self-check succeeds.
  // Commits a newly OTA-flashed image so the bootloader does not roll back.
  static void markBootValidIfPending();

  // Returns the active OTA partition label (e.g. "app0" or "app1").
  static const char* runningSlotLabel();

  // --- Push OTA (streaming upload via local HTTP POST /api/ota) ---
  bool beginPush(size_t expectedBytes = 0);
  bool writeChunk(const uint8_t* data, size_t len);
  bool finishPush(char* errOut, size_t errCap);
  void abortPush();

  size_t bytesWritten() const { return bytes_written_; }
  const char* lastError() const { return last_error_; }

  // --- Online Pull OTA (requires active STA Wi-Fi with internet access) ---
  // Fetches firmware.json, checks boards[boardName], downloads .bin, verifies SHA-256,
  // and flashes the inactive OTA slot. Caller should reboot when result.ok && !result.up_to_date.
  static OtaPullResult pullFromManifest(const char* boardName,
                                        const char* manifestUrl,
                                        bool forceInstall = false);

  // Direct .bin pull with optional lowercase hex SHA-256 verification.
  static OtaPullResult pullFromBinaryUrl(const char* binUrl,
                                         const char* expectedSha256Hex);

 private:
  bool   active_        = false;
  bool   checked_magic_ = false;
  size_t bytes_written_ = 0;
  char   last_error_[96] = {};
};

}  // namespace pocketbuddy
