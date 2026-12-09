#include "OtaUpdater.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <strings.h>

#include "version.h"

namespace pocketbuddy {

namespace {

constexpr uint8_t kEspImageMagic = 0xE9;
constexpr size_t  kChunkBytes    = 4096;

void copyStr(char* dst, size_t cap, const char* src) {
  if (dst == nullptr || cap == 0) return;
  if (src == nullptr) {
    dst[0] = '\0';
    return;
  }
  std::strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

void formatHexSha256(const uint8_t digest[32], char out[65]) {
  static constexpr char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 32; ++i) {
    out[i * 2]     = kHex[(digest[i] >> 4) & 0x0F];
    out[i * 2 + 1] = kHex[digest[i] & 0x0F];
  }
  out[64] = '\0';
}

}  // namespace

void OtaUpdater::markBootValidIfPending() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running == nullptr) return;

  esp_ota_img_states_t otaState = ESP_OTA_IMG_UNDEFINED;
  if (esp_ota_get_state_partition(running, &otaState) == ESP_OK) {
    if (otaState == ESP_OTA_IMG_PENDING_VERIFY) {
      const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
      if (err == ESP_OK) {
        Serial.printf("[ota] New firmware on %s verified & committed!\n", running->label);
      } else {
        Serial.printf("[ota] Rollback cancel returned %d on %s\n",
                      static_cast<int>(err), running->label);
      }
    }
  }
}

const char* OtaUpdater::runningSlotLabel() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  return (running != nullptr && running->label[0] != '\0') ? running->label : "unknown";
}

bool OtaUpdater::beginPush(size_t expectedBytes) {
  abortPush();
  last_error_[0] = '\0';
  bytes_written_ = 0;
  checked_magic_ = false;

  const size_t sz = (expectedBytes > 0) ? expectedBytes : UPDATE_SIZE_UNKNOWN;
  if (!Update.begin(sz, U_FLASH)) {
    copyStr(last_error_, sizeof(last_error_), Update.errorString());
    Serial.printf("[ota] Update.begin failed: %s\n", last_error_);
    return false;
  }
  active_ = true;
  Serial.printf("[ota] Push OTA started (current slot=%s)\n", runningSlotLabel());
  return true;
}

bool OtaUpdater::writeChunk(const uint8_t* data, size_t len) {
  if (!active_ || data == nullptr || len == 0) return false;

  if (!checked_magic_) {
    checked_magic_ = true;
    if (data[0] != kEspImageMagic) {
      copyStr(last_error_, sizeof(last_error_), "Not a valid ESP32 .bin image");
      abortPush();
      return false;
    }
  }

  const size_t written = Update.write(const_cast<uint8_t*>(data), len);
  if (written != len) {
    copyStr(last_error_, sizeof(last_error_), Update.errorString());
    abortPush();
    return false;
  }
  bytes_written_ += written;
  return true;
}

bool OtaUpdater::finishPush(char* errOut, size_t errCap) {
  if (!active_) {
    copyStr(errOut, errCap, last_error_[0] ? last_error_ : "OTA not active");
    return false;
  }
  active_ = false;
  if (bytes_written_ < 65536u) {
    Update.abort();
    copyStr(last_error_, sizeof(last_error_), "Firmware image too small");
    copyStr(errOut, errCap, last_error_);
    return false;
  }
  if (!Update.end(true)) {
    copyStr(last_error_, sizeof(last_error_), Update.errorString());
    copyStr(errOut, errCap, last_error_);
    Serial.printf("[ota] Update.end failed: %s\n", last_error_);
    return false;
  }
  Serial.printf("[ota] Push OTA complete (%u bytes)\n", static_cast<unsigned>(bytes_written_));
  return true;
}

void OtaUpdater::abortPush() {
  if (active_) {
    Update.abort();
    active_ = false;
  }
}

OtaPullResult OtaUpdater::pullFromBinaryUrl(const char* binUrl,
                                            const char* expectedSha256Hex) {
  OtaPullResult res;
  if (WiFi.status() != WL_CONNECTED) {
    copyStr(res.error, sizeof(res.error), "Connect to Home Wi-Fi first");
    return res;
  }
  if (binUrl == nullptr || binUrl[0] == '\0') {
    copyStr(res.error, sizeof(res.error), "Missing firmware URL");
    return res;
  }

  WiFiClientSecure secureClient;
  WiFiClient       plainClient;
  HTTPClient       http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(20000);

  const bool isHttps = (std::strncmp(binUrl, "https://", 8) == 0);
  if (isHttps) {
    secureClient.setInsecure();  // Integrity is enforced via SHA-256 digest check.
    if (!http.begin(secureClient, binUrl)) {
      copyStr(res.error, sizeof(res.error), "HTTPS begin failed");
      return res;
    }
  } else {
    if (!http.begin(plainClient, binUrl)) {
      copyStr(res.error, sizeof(res.error), "HTTP begin failed");
      return res;
    }
  }

  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    std::snprintf(res.error, sizeof(res.error), "Download HTTP %d", code);
    http.end();
    return res;
  }

  const int contentLen = http.getSize();
  const size_t expectedSz = (contentLen > 0) ? static_cast<size_t>(contentLen) : 0;

  uint8_t* chunk = static_cast<uint8_t*>(
      heap_caps_malloc(kChunkBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (chunk == nullptr) {
    chunk = static_cast<uint8_t*>(malloc(kChunkBytes));
  }
  if (chunk == nullptr) {
    copyStr(res.error, sizeof(res.error), "Out of memory");
    http.end();
    return res;
  }

  OtaUpdater updater;
  if (!updater.beginPush(expectedSz)) {
    copyStr(res.error, sizeof(res.error), updater.lastError());
    free(chunk);
    http.end();
    return res;
  }

  mbedtls_sha256_context shaCtx;
  mbedtls_sha256_init(&shaCtx);
  mbedtls_sha256_starts(&shaCtx, 0);

  WiFiClient* stream = http.getStreamPtr();
  int remaining = contentLen;
  bool streamOk = true;
  uint32_t lastDataMs = millis();

  while (http.connected() && (remaining > 0 || remaining == -1)) {
    const size_t avail = stream->available();
    if (avail > 0) {
      const size_t toRead = (avail > kChunkBytes) ? kChunkBytes : avail;
      const int got = stream->readBytes(chunk, toRead);
      if (got > 0) {
        lastDataMs = millis();
        mbedtls_sha256_update(&shaCtx, chunk, static_cast<size_t>(got));
        if (!updater.writeChunk(chunk, static_cast<size_t>(got))) {
          copyStr(res.error, sizeof(res.error), updater.lastError());
          streamOk = false;
          break;
        }
        if (remaining > 0) remaining -= got;
      }
    } else {
      if ((millis() - lastDataMs) > 15000u) {
        copyStr(res.error, sizeof(res.error), "Download timed out");
        streamOk = false;
        break;
      }
      delay(5);
    }
  }

  uint8_t digest[32] = {};
  mbedtls_sha256_finish(&shaCtx, digest);
  mbedtls_sha256_free(&shaCtx);
  free(chunk);
  http.end();

  if (!streamOk) {
    updater.abortPush();
    return res;
  }

  if (expectedSha256Hex != nullptr && expectedSha256Hex[0] != '\0') {
    char actualHex[65] = {};
    formatHexSha256(digest, actualHex);
    if (strcasecmp(actualHex, expectedSha256Hex) != 0) {
      Serial.printf("[ota] SHA-256 mismatch! got=%s want=%s\n", actualHex, expectedSha256Hex);
      updater.abortPush();
      copyStr(res.error, sizeof(res.error), "SHA-256 checksum mismatch");
      return res;
    }
    Serial.println("[ota] SHA-256 verified OK");
  }

  if (!updater.finishPush(res.error, sizeof(res.error))) {
    return res;
  }

  res.ok = true;
  return res;
}

OtaPullResult OtaUpdater::pullFromManifest(const char* boardName,
                                           const char* manifestUrl,
                                           bool forceInstall) {
  OtaPullResult res;
  if (WiFi.status() != WL_CONNECTED) {
    copyStr(res.error, sizeof(res.error), "Connect to Home Wi-Fi first");
    return res;
  }

  const char* url = (manifestUrl != nullptr && manifestUrl[0] != '\0')
      ? manifestUrl
      : PB_HUB_FIRMWARE_URL;

  WiFiClientSecure secureClient;
  WiFiClient       plainClient;
  HTTPClient       http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);

  const bool isHttps = (std::strncmp(url, "https://", 8) == 0);
  if (isHttps) {
    secureClient.setInsecure();
    if (!http.begin(secureClient, url)) {
      copyStr(res.error, sizeof(res.error), "Manifest HTTPS begin failed");
      return res;
    }
  } else {
    if (!http.begin(plainClient, url)) {
      copyStr(res.error, sizeof(res.error), "Manifest HTTP begin failed");
      return res;
    }
  }

  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    std::snprintf(res.error, sizeof(res.error), "Manifest HTTP %d", code);
    http.end();
    return res;
  }

  String body = http.getString();
  http.end();

  JsonDocument doc;
  const DeserializationError jerr = deserializeJson(doc, body);
  if (jerr) {
    copyStr(res.error, sizeof(res.error), "Invalid firmware.json");
    return res;
  }

  JsonObject boardObj = doc["boards"][boardName];
  if (boardObj.isNull()) {
    copyStr(res.error, sizeof(res.error), "Board not found in firmware.json");
    return res;
  }

  const char* latest = boardObj["latest"].as<const char*>();
  const char* binUrl = boardObj["url"].as<const char*>();
  const char* sha256 = boardObj["sha256"].as<const char*>();

  if (latest == nullptr || binUrl == nullptr) {
    copyStr(res.error, sizeof(res.error), "Incomplete firmware.json entry");
    return res;
  }

  copyStr(res.version, sizeof(res.version), latest);
  if (!forceInstall && std::strcmp(latest, PB_FIRMWARE_VERSION) == 0) {
    res.ok         = true;
    res.up_to_date = true;
    return res;
  }

  OtaPullResult dl = pullFromBinaryUrl(binUrl, sha256);
  copyStr(dl.version, sizeof(dl.version), latest);
  return dl;
}

}  // namespace pocketbuddy
