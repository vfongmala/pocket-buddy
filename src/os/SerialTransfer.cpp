#include "SerialTransfer.h"

#include <Arduino.h>
#include <SD.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>

#include "os/AppInstaller.h"

namespace pocketbuddy {

namespace {

constexpr size_t   kChunkMax      = 4096u;
constexpr uint32_t kMaxFileBytes  = 16u * 1024u * 1024u;
constexpr uint32_t kChunkTimeoutMs = 5000u;

bool readExact(uint8_t* dst, size_t len, uint32_t timeoutMs) {
  size_t got = 0;
  uint32_t lastMs = millis();
  while (got < len) {
    const int avail = Serial.available();
    if (avail > 0) {
      const size_t want = len - got;
      const size_t take = (static_cast<size_t>(avail) < want) ? static_cast<size_t>(avail) : want;
      const size_t n = Serial.readBytes(dst + got, take);
      if (n > 0) {
        got += n;
        lastMs = millis();
      }
    } else {
      if ((millis() - lastMs) >= timeoutMs) {
        return false;
      }
      delay(1);
    }
  }
  return true;
}

void ensureParentDirs(const char* fullPath) {
  if (fullPath == nullptr || fullPath[0] != '/') return;
  char tmp[160];
  std::strncpy(tmp, fullPath, sizeof(tmp) - 1);
  tmp[sizeof(tmp) - 1] = '\0';
  for (char* p = tmp + 1; *p != '\0'; ++p) {
    if (*p == '/') {
      *p = '\0';
      if (!SD.exists(tmp)) {
        SD.mkdir(tmp);
      }
      *p = '/';
    }
  }
}

bool receiveFileChunked(BoardHal& board, const char* tmpPath, uint32_t expectedSize,
                        uint32_t expectedCrc, char* errOut, size_t errCap) {
  if (!board.isSdMounted() && !board.mountSd()) {
    std::snprintf(errOut, errCap, "NO_SD");
    return false;
  }
  if (expectedSize == 0 || expectedSize > kMaxFileBytes) {
    std::snprintf(errOut, errCap, "BAD_SIZE");
    return false;
  }

  uint8_t* buf = static_cast<uint8_t*>(
      heap_caps_malloc(kChunkMax, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (buf == nullptr) {
    buf = static_cast<uint8_t*>(malloc(kChunkMax));
  }
  if (buf == nullptr) {
    std::snprintf(errOut, errCap, "OOM");
    return false;
  }

  board.prepareSdSpi();
  ensureParentDirs(tmpPath);
  if (SD.exists(tmpPath)) {
    SD.remove(tmpPath);
  }
  File out = SD.open(tmpPath, FILE_WRITE);
  if (!out) {
    free(buf);
    std::snprintf(errOut, errCap, "OPEN_FAIL");
    return false;
  }

  // Tell host we're ready to receive binary chunks.
  Serial.println("PB_READY");
  Serial.flush();

  uint32_t remaining = expectedSize;
  uint32_t crc = 0;
  bool ok = true;

  while (remaining > 0) {
    uint8_t hdr[2];
    if (!readExact(hdr, 2, kChunkTimeoutMs)) {
      std::snprintf(errOut, errCap, "TIMEOUT_HDR");
      ok = false;
      break;
    }
    const uint16_t chunkLen = static_cast<uint16_t>(hdr[0]) |
                              (static_cast<uint16_t>(hdr[1]) << 8);
    if (chunkLen == 0 || chunkLen > kChunkMax || chunkLen > remaining) {
      std::snprintf(errOut, errCap, "BAD_CHUNK");
      ok = false;
      break;
    }
    if (!readExact(buf, chunkLen, kChunkTimeoutMs)) {
      std::snprintf(errOut, errCap, "TIMEOUT_DATA");
      ok = false;
      break;
    }

    crc = esp_rom_crc32_le(crc, buf, chunkLen);
    board.prepareSdSpi();
    if (out.write(buf, chunkLen) != chunkLen) {
      std::snprintf(errOut, errCap, "WRITE_FAIL");
      ok = false;
      break;
    }
    remaining -= chunkLen;

    Serial.println("PB_ACK");
    Serial.flush();
    yield();
  }

  out.close();
  free(buf);

  if (!ok) {
    board.prepareSdSpi();
    SD.remove(tmpPath);
    return false;
  }
  if (crc != expectedCrc) {
    board.prepareSdSpi();
    SD.remove(tmpPath);
    std::snprintf(errOut, errCap, "CRC_MISMATCH_%08X", static_cast<unsigned>(crc));
    return false;
  }
  return true;
}

char   g_line_buf[224];
size_t g_line_len = 0;

void handleLine(BoardHal& board, AppRegistry& registry, const char* line, bool& outNeedsRefresh) {
  if (std::strncmp(line, "PB_XFER ", 8) != 0) {
    return;
  }
  const char* args = line + 8;

  if (std::strcmp(args, "PING") == 0) {
    Serial.println("PB_OK PONG");
    Serial.flush();
    return;
  }

  if (std::strncmp(args, "INSTALL ", 8) == 0) {
    unsigned long sizeVal = 0;
    unsigned long crcVal  = 0;
    if (std::sscanf(args + 8, "%lu %lx", &sizeVal, &crcVal) != 2) {
      Serial.println("PB_ERR BAD_ARGS");
      Serial.flush();
      return;
    }
    static constexpr const char* kTempPba = "/apps/.incoming.pba";
    char err[48] = {};
    if (!receiveFileChunked(board, kTempPba, static_cast<uint32_t>(sizeVal),
                            static_cast<uint32_t>(crcVal), err, sizeof(err))) {
      Serial.printf("PB_ERR %s\n", err[0] ? err : "XFER_FAIL");
      Serial.flush();
      return;
    }
    const InstallResult ir = AppInstaller::installPba(board, kTempPba);
    board.prepareSdSpi();
    SD.remove(kTempPba);
    if (ir.ok) {
      registry.scan(board);
      outNeedsRefresh = true;
      Serial.printf("PB_OK INSTALLED %s %s\n", ir.app_id, ir.app_name);
    } else {
      Serial.printf("PB_ERR %s\n", ir.error[0] ? ir.error : "INSTALL_FAIL");
    }
    Serial.flush();
    return;
  }

  if (std::strncmp(args, "PUT ", 4) == 0) {
    char sdPath[128]      = {};
    unsigned long sizeVal = 0;
    unsigned long crcVal  = 0;
    if (std::sscanf(args + 4, "%127s %lu %lx", sdPath, &sizeVal, &crcVal) != 3) {
      Serial.println("PB_ERR BAD_ARGS");
      Serial.flush();
      return;
    }
    if (sdPath[0] != '/' || std::strstr(sdPath, "..") != nullptr) {
      Serial.println("PB_ERR BAD_PATH");
      Serial.flush();
      return;
    }
    char tmpPath[140];
    std::snprintf(tmpPath, sizeof(tmpPath), "%s.part", sdPath);
    char err[48] = {};
    if (!receiveFileChunked(board, tmpPath, static_cast<uint32_t>(sizeVal),
                            static_cast<uint32_t>(crcVal), err, sizeof(err))) {
      Serial.printf("PB_ERR %s\n", err[0] ? err : "XFER_FAIL");
      Serial.flush();
      return;
    }
    board.prepareSdSpi();
    if (SD.exists(sdPath)) {
      SD.remove(sdPath);
    }
    if (!SD.rename(tmpPath, sdPath)) {
      SD.remove(tmpPath);
      Serial.println("PB_ERR RENAME_FAIL");
    } else {
      Serial.printf("PB_OK PUT %s\n", sdPath);
    }
    Serial.flush();
    return;
  }

  Serial.println("PB_ERR UNKNOWN_CMD");
  Serial.flush();
}

}  // namespace

bool SerialTransfer::poll(BoardHal& board, AppRegistry& registry, bool& outNeedsRefresh) {
  outNeedsRefresh = false;
  if (Serial.available() <= 0) {
    return false;
  }

  bool handled = false;
  while (Serial.available() > 0) {
    const int c = Serial.read();
    if (c < 0) break;
    if (c == '\r') continue;
    if (c == '\n') {
      g_line_buf[g_line_len] = '\0';
      if (g_line_len > 0 && std::strncmp(g_line_buf, "PB_XFER ", 8) == 0) {
        handled = true;
        handleLine(board, registry, g_line_buf, outNeedsRefresh);
      }
      g_line_len = 0;
      if (handled) break;
    } else if (g_line_len + 1 < sizeof(g_line_buf)) {
      g_line_buf[g_line_len++] = static_cast<char>(c);
    } else {
      // Discard overlong noise line.
      g_line_len = 0;
    }
  }
  return handled;
}

}  // namespace pocketbuddy
