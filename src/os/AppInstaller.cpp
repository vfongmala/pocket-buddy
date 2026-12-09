#include "AppInstaller.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SD.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>

#include "ZipArchive.h"
#include "host_api.h"

namespace pocketbuddy {

namespace {

bool isSafeAppId(const char* id) {
  if (id == nullptr || id[0] == '\0' || id[0] == '.') {
    return false;
  }
  for (const char* p = id; *p != '\0'; ++p) {
    const char c = *p;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    if (!ok) return false;
  }
  return std::strstr(id, "..") == nullptr;
}

uint32_t capNameToFlag(const char* name) {
  if (name == nullptr) return CAP_NONE;
  if (std::strcmp(name, "sd") == 0)            return CAP_SD;
  if (std::strcmp(name, "touch") == 0)         return CAP_TOUCH;
  if (std::strcmp(name, "temp_humidity") == 0) return CAP_TEMP_HUMIDITY;
  if (std::strcmp(name, "imu") == 0)           return CAP_IMU;
  if (std::strcmp(name, "buzzer") == 0)        return CAP_BUZZER;
  if (std::strcmp(name, "mic") == 0)           return CAP_MIC;
  if (std::strcmp(name, "wifi") == 0)          return CAP_WIFI;
  return CAP_NONE;
}

}  // namespace

bool AppInstaller::removeRecursive(BoardHal& board, const char* sdPath) {
  board.prepareSdSpi();
  String path(sdPath);
  File f = SD.open(path);
  if (!f) return false;
  if (!f.isDirectory()) {
    f.close();
    return SD.remove(path);
  }

  while (true) {
    File child = f.openNextFile();
    if (!child) break;
    String childPath = child.name();
    if (!childPath.startsWith("/")) {
      childPath = path + "/" + childPath;
    }
    const bool isDir = child.isDirectory();
    child.close();
    if (isDir) {
      removeRecursive(board, childPath.c_str());
    } else {
      board.prepareSdSpi();
      SD.remove(childPath);
    }
  }
  f.close();
  board.prepareSdSpi();
  return SD.rmdir(path);
}

InstallResult AppInstaller::installPba(BoardHal& board, const char* pbaSdPath) {
  InstallResult res{};
  if (!board.isSdMounted()) {
    std::strncpy(res.error, "microSD not mounted", sizeof(res.error) - 1);
    return res;
  }

  ZipArchive zip;
  if (!zip.open(board, pbaSdPath)) {
    std::strncpy(res.error, "Invalid .pba ZIP archive", sizeof(res.error) - 1);
    return res;
  }

  // 1. Read & validate manifest.json inside the bundle.
  const int mfIdx = zip.findEntry("manifest.json");
  if (mfIdx < 0) {
    std::strncpy(res.error, "Missing manifest.json in .pba", sizeof(res.error) - 1);
    return res;
  }

  uint8_t* mfBuf = nullptr;
  size_t   mfLen = 0;
  if (!zip.extractToMemory(static_cast<size_t>(mfIdx), &mfBuf, &mfLen)) {
    std::strncpy(res.error, "Failed to read manifest.json", sizeof(res.error) - 1);
    return res;
  }

  JsonDocument doc;
  const DeserializationError jerr = deserializeJson(doc, mfBuf, mfLen);
  heap_caps_free(mfBuf);
  if (jerr) {
    std::snprintf(res.error, sizeof(res.error), "Bad manifest JSON: %s", jerr.c_str());
    return res;
  }

  const char* id   = doc["id"].as<const char*>();
  const char* name = doc["name"].as<const char*>();
  if (!isSafeAppId(id)) {
    std::strncpy(res.error, "Invalid or missing app id", sizeof(res.error) - 1);
    return res;
  }

  const uint32_t minApi = doc["min_host_api"] | 1u;
  if (minApi > PB_HOST_API_VERSION) {
    std::snprintf(res.error, sizeof(res.error), "Needs HostApi v%u (have v%u)",
                  static_cast<unsigned>(minApi), static_cast<unsigned>(PB_HOST_API_VERSION));
    return res;
  }

  if (doc["requires"].is<JsonArray>()) {
    for (const char* req : doc["requires"].as<JsonArray>()) {
      const uint32_t flag = capNameToFlag(req);
      if (flag != CAP_NONE && (board.capabilities() & flag) == 0) {
        std::snprintf(res.error, sizeof(res.error), "Device lacks %s", req);
        return res;
      }
    }
  }

  const char* relBin = doc["binaries"][board.chipArch()].as<const char*>();
  if (relBin == nullptr || zip.findEntry(relBin) < 0) {
    std::snprintf(res.error, sizeof(res.error), "No %s binary in .pba", board.chipArch());
    return res;
  }

  // 2. Replace any previous installation cleanly and extract all entries.
  char targetRoot[96];
  std::snprintf(targetRoot, sizeof(targetRoot), "/apps/%s", id);
  board.prepareSdSpi();
  if (SD.exists(targetRoot)) {
    removeRecursive(board, targetRoot);
  }

  for (size_t i = 0; i < zip.entryCount(); ++i) {
    const ZipEntry& e = zip.entry(i);
    if (e.is_dir) continue;
    if (!ZipArchive::isSafeEntryName(e.name)) {
      Serial.printf("[install] Skipping unsafe zip entry: %s\n", e.name);
      continue;
    }

    char dstPath[256];
    std::snprintf(dstPath, sizeof(dstPath), "%s/%s", targetRoot, e.name);
    if (!zip.extractToFile(i, dstPath)) {
      std::snprintf(res.error, sizeof(res.error), "Extract failed: %.36s", e.name);
      removeRecursive(board, targetRoot);
      return res;
    }
  }

  zip.close();
  std::strncpy(res.app_id, id, sizeof(res.app_id) - 1);
  std::strncpy(res.app_name, name ? name : id, sizeof(res.app_name) - 1);
  res.ok = true;
  Serial.printf("[install] Installed %s (%s) into %s\n", res.app_name, res.app_id, targetRoot);
  return res;
}

}  // namespace pocketbuddy
