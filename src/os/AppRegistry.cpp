#include "AppRegistry.h"

#include <ArduinoJson.h>
#include <SD.h>
#include <cstdio>
#include <cstring>

#include "host_api.h"

namespace pocketbuddy {

uint32_t AppRegistry::capNameToFlag(const char* name) {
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

void AppRegistry::scan(BoardHal& board) {
  count_ = 0;
  if (!board.isSdMounted()) {
    return;
  }

  board.prepareSdSpi();
  File appsDir = SD.open("/apps");
  if (!appsDir || !appsDir.isDirectory()) {
    if (appsDir) appsDir.close();
    return;
  }

  while (count_ < kMaxApps) {
    File sub = appsDir.openNextFile();
    if (!sub) {
      break;
    }

    const bool isDir = sub.isDirectory();
    char dirName[64] = {};
    if (sub.name() != nullptr) {
      // Arduino SD may return either "foo" or "/apps/foo"; grab the basename.
      const char* slash = std::strrchr(sub.name(), '/');
      const char* base  = (slash != nullptr) ? (slash + 1) : sub.name();
      std::strncpy(dirName, base, sizeof(dirName) - 1);
    }
    sub.close();

    if (!isDir || dirName[0] == '\0' || dirName[0] == '.') {
      continue;
    }

    char manifestPath[128];
    std::snprintf(manifestPath, sizeof(manifestPath), "/apps/%s/manifest.json", dirName);
    File mf = SD.open(manifestPath, FILE_READ);
    if (!mf) {
      continue;
    }

    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, mf);
    mf.close();
    if (err) {
      Serial.printf("[apps] Invalid JSON in %s: %s\n", manifestPath, err.c_str());
      continue;
    }

    AppEntry& app = apps_[count_];
    app = AppEntry{};

    const char* id      = doc["id"] | dirName;
    const char* name    = doc["name"] | id;
    const char* version = doc["version"] | "0.0.0";
    app.min_host_api    = doc["min_host_api"] | 1u;

    std::strncpy(app.id, id, sizeof(app.id) - 1);
    std::strncpy(app.name, name, sizeof(app.name) - 1);
    std::strncpy(app.version, version, sizeof(app.version) - 1);

    app.compatible = true;

    if (app.min_host_api > PB_HOST_API_VERSION) {
      app.compatible = false;
      std::snprintf(app.incompat_msg, sizeof(app.incompat_msg),
                    "Needs HostApi v%u", static_cast<unsigned>(app.min_host_api));
    }

    // Check required hardware capabilities.
    if (doc["requires"].is<JsonArray>()) {
      for (const char* req : doc["requires"].as<JsonArray>()) {
        const uint32_t flag = capNameToFlag(req);
        app.required_caps |= flag;
        if (flag != CAP_NONE && (board.capabilities() & flag) == 0) {
          app.compatible = false;
          std::snprintf(app.incompat_msg, sizeof(app.incompat_msg), "Missing %s", req);
        }
      }
    }

    // Resolve binary path for the current chip architecture.
    const char* relBin = doc["binaries"][board.chipArch()].as<const char*>();
    if (relBin == nullptr || relBin[0] == '\0') {
      app.compatible = false;
      std::snprintf(app.incompat_msg, sizeof(app.incompat_msg), "No %s binary", board.chipArch());
    } else {
      std::snprintf(app.elf_path, sizeof(app.elf_path), "/apps/%s/%s", dirName, relBin);
      if (!SD.exists(app.elf_path)) {
        app.compatible = false;
        std::strncpy(app.incompat_msg, "ELF file missing", sizeof(app.incompat_msg) - 1);
      }
    }

    ++count_;
  }

  appsDir.close();
}

const AppEntry* AppRegistry::findById(const char* id) const {
  if (id == nullptr || id[0] == '\0') {
    return nullptr;
  }
  for (size_t i = 0; i < count_; ++i) {
    if (std::strcmp(apps_[i].id, id) == 0) {
      return &apps_[i];
    }
  }
  return nullptr;
}

}  // namespace pocketbuddy
