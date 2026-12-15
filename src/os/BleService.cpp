#include "BleService.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <SD.h>
#include <WiFi.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <vector>

#include "host_api.h"
#include "os/AppInstaller.h"
#include "os/AppRuntime.h"
#include "os/OtaUpdater.h"
#include "version.h"

namespace pocketbuddy {

namespace {

constexpr const char* kServiceUuid  = "7b504200-1d4e-4b62-a8c1-900000000001";
constexpr const char* kInfoCharUuid = "7b504200-1d4e-4b62-a8c1-900000000002";
constexpr const char* kCtrlCharUuid = "7b504200-1d4e-4b62-a8c1-900000000003";
constexpr const char* kDataCharUuid = "7b504200-1d4e-4b62-a8c1-900000000004";

constexpr size_t kMaxBleTransferBytes = 2u * 1024u * 1024u;  // 2 MB PSRAM cap

enum class XferKind : uint8_t {
  None    = 0,
  Install = 1,
  Put     = 2,
};

bool                 g_active          = false;
volatile bool        g_connected       = false;
volatile bool        g_connChanged     = false;
NimBLEServer*        g_server          = nullptr;
NimBLECharacteristic* g_infoChar       = nullptr;
NimBLECharacteristic* g_ctrlChar       = nullptr;
NimBLECharacteristic* g_dataChar       = nullptr;
SemaphoreHandle_t    g_mutex           = nullptr;

// Pending control command from NimBLE callback -> processed in loop().
char                 g_pendingCmd[512] = {};
bool                 g_hasPendingCmd   = false;

// Active binary transfer buffer in PSRAM.
XferKind             g_xferKind        = XferKind::None;
char                 g_xferPath[160]   = {};
uint8_t*             g_xferBuf         = nullptr;
size_t               g_xferExpected    = 0;
size_t               g_xferRecv        = 0;
size_t               g_xferLastProg    = 0;
uint32_t             g_xferExpectedCrc = 0;
bool                 g_xferReady       = false;
bool                 g_xferOverflow    = false;

uint32_t crc32Bytes(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc >> 1) ^ (0xEDB88320u & static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u))));
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

bool isSafeSdPath(const char* path) {
  if (path == nullptr || path[0] != '/' || path[1] == '\0') return false;
  if (std::strstr(path, "..") != nullptr || std::strchr(path, '\\') != nullptr) return false;
  return true;
}

void ensureParentDirs(BoardHal& board, const char* fullPath) {
  board.prepareSdSpi();
  String s(fullPath);
  int slash = s.indexOf('/', 1);
  while (slash > 0) {
    const String dir = s.substring(0, slash);
    if (!SD.exists(dir)) {
      SD.mkdir(dir);
    }
    slash = s.indexOf('/', slash + 1);
  }
}

void freeTransferLocked() {
  if (g_xferBuf != nullptr) {
    heap_caps_free(g_xferBuf);
    g_xferBuf = nullptr;
  }
  g_xferKind        = XferKind::None;
  g_xferPath[0]     = '\0';
  g_xferExpected    = 0;
  g_xferRecv        = 0;
  g_xferLastProg    = 0;
  g_xferExpectedCrc = 0;
  g_xferReady       = false;
  g_xferOverflow    = false;
}

void notifyCtrl(const char* msg) {
  if (!g_active || g_ctrlChar == nullptr || msg == nullptr) return;
  g_ctrlChar->setValue(reinterpret_cast<const uint8_t*>(msg), std::strlen(msg));
  if (g_connected) {
    g_ctrlChar->notify();
  }
}

String buildInfoJson(BoardHal& board, const AppRegistry& registry) {
  const BatteryInfo batt = board.readBattery();
  JsonDocument doc;
  doc["board"]            = board.boardName();
  doc["arch"]             = board.chipArch();
  doc["firmware_version"] = PB_FIRMWARE_VERSION;
  doc["ota_slot"]         = OtaUpdater::runningSlotLabel();
  doc["host_api"]         = PB_HOST_API_VERSION;
  doc["sd_mounted"]       = board.isSdMounted();
  doc["apps_count"]       = registry.count();
  doc["battery_percent"]  = batt.valid ? batt.percent : -1;
  if (WiFi.status() == WL_CONNECTED) {
    doc["wifi_mode"] = "sta";
    doc["ip"]        = WiFi.localIP().toString();
  } else {
    doc["wifi_mode"] = "off";
    doc["ip"]        = "";
  }
  String out;
  serializeJson(doc, out);
  return out;
}

String buildAppsJson(const AppRegistry& registry) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (size_t i = 0; i < registry.count(); ++i) {
    const AppEntry& a = registry.at(i);
    JsonObject obj = arr.add<JsonObject>();
    obj["id"]         = a.id;
    obj["name"]       = a.name;
    obj["version"]    = a.version;
    obj["compatible"] = a.compatible;
  }
  String out;
  serializeJson(doc, out);
  return out;
}

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* server, NimBLEConnInfo& connInfo) override {
    (void)server;
    (void)connInfo;
    g_connected   = true;
    g_connChanged = true;
    Serial.println("[ble] Client connected");
  }

  void onDisconnect(NimBLEServer* server, NimBLEConnInfo& connInfo, int reason) override {
    (void)connInfo;
    (void)reason;
    g_connected   = false;
    g_connChanged = true;
    Serial.println("[ble] Client disconnected");
    if (g_mutex != nullptr && xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      freeTransferLocked();
      xSemaphoreGive(g_mutex);
    }
    if (g_active && server != nullptr) {
      NimBLEDevice::startAdvertising();
    }
  }
};

class CtrlCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* chr, NimBLEConnInfo& connInfo) override {
    (void)connInfo;
    const std::string val = chr->getValue();
    if (val.empty() || g_mutex == nullptr) return;
    if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      size_t n = val.size();
      if (n >= sizeof(g_pendingCmd)) n = sizeof(g_pendingCmd) - 1;
      std::memcpy(g_pendingCmd, val.data(), n);
      g_pendingCmd[n] = '\0';
      while (n > 0 && (g_pendingCmd[n - 1] == '\r' || g_pendingCmd[n - 1] == '\n')) {
        g_pendingCmd[--n] = '\0';
      }
      g_hasPendingCmd = (n > 0);
      xSemaphoreGive(g_mutex);
    }
  }
};

class DataCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* chr, NimBLEConnInfo& connInfo) override {
    (void)connInfo;
    const std::string val = chr->getValue();
    if (val.empty() || g_mutex == nullptr) return;
    if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      if (g_xferKind != XferKind::None && g_xferBuf != nullptr && !g_xferReady && !g_xferOverflow) {
        if (g_xferRecv + val.size() > g_xferExpected) {
          g_xferOverflow = true;
        } else {
          std::memcpy(g_xferBuf + g_xferRecv, val.data(), val.size());
          g_xferRecv += val.size();
          if (g_xferRecv >= g_xferExpected) {
            g_xferReady = true;
          }
        }
      }
      xSemaphoreGive(g_mutex);
    }
  }
};

ServerCallbacks g_serverCbs;
CtrlCallbacks   g_ctrlCbs;
DataCallbacks   g_dataCbs;

void handleControlCommand(BoardHal& board, SystemSettings& settings, AppRegistry& registry,
                          const char* cmd, BlePollResult& out) {
  Serial.printf("[ble] CMD: %s\n", cmd);

  if (std::strcmp(cmd, "PING") == 0) {
    notifyCtrl("OK PONG");
    return;
  }

  if (std::strcmp(cmd, "INFO") == 0) {
    const String info = buildInfoJson(board, registry);
    if (g_infoChar != nullptr) {
      g_infoChar->setValue(reinterpret_cast<const uint8_t*>(info.c_str()), info.length());
    }
    String msg = "INFO ";
    msg += info;
    notifyCtrl(msg.c_str());
    return;
  }

  if (std::strcmp(cmd, "APPS") == 0) {
    String msg = "APPS ";
    msg += buildAppsJson(registry);
    notifyCtrl(msg.c_str());
    return;
  }

  if (std::strcmp(cmd, "CONNECT_MODE") == 0) {
    notifyCtrl("OK CONNECT_MODE");
    out.startConnectMode = true;
    return;
  }

  if (std::strcmp(cmd, "ABORT") == 0) {
    if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      freeTransferLocked();
      xSemaphoreGive(g_mutex);
    }
    notifyCtrl("OK ABORTED");
    return;
  }

  if (std::strncmp(cmd, "DELETE_APP ", 11) == 0) {
    const char* appId = cmd + 11;
    if (appId[0] == '\0' || std::strstr(appId, "..") != nullptr ||
        std::strchr(appId, '/') != nullptr) {
      notifyCtrl("ERR Invalid app ID");
      return;
    }
    if (!board.isSdMounted()) {
      notifyCtrl("ERR microSD not mounted");
      return;
    }
    char appDir[96];
    std::snprintf(appDir, sizeof(appDir), "/apps/%s", appId);
    if (!AppInstaller::removeRecursive(board, appDir)) {
      notifyCtrl("ERR Delete failed");
      return;
    }
    registry.scan(board);
    BleService::refreshInfo(board, registry);
    out.needsRefresh = true;
    notifyCtrl("OK DELETED");
    return;
  }

  if (std::strncmp(cmd, "INSTALL ", 8) == 0) {
    unsigned long sz = 0;
    unsigned long crc = 0;
    if (std::sscanf(cmd + 8, "%lu %lx", &sz, &crc) != 2 || sz == 0 || sz > kMaxBleTransferBytes) {
      notifyCtrl("ERR Bad INSTALL args");
      return;
    }
    if (!board.isSdMounted()) {
      notifyCtrl("ERR microSD not mounted");
      return;
    }
    uint8_t* buf = static_cast<uint8_t*>(
        heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buf == nullptr) {
      notifyCtrl("ERR Out of PSRAM");
      return;
    }
    if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      freeTransferLocked();
      g_xferKind        = XferKind::Install;
      g_xferBuf         = buf;
      g_xferExpected    = static_cast<size_t>(sz);
      g_xferExpectedCrc = static_cast<uint32_t>(crc);
      xSemaphoreGive(g_mutex);
    }
    notifyCtrl("READY");
    return;
  }

  if (std::strncmp(cmd, "PUT ", 4) == 0) {
    char sdPath[160] = {};
    unsigned long sz = 0;
    unsigned long crc = 0;
    if (std::sscanf(cmd + 4, "%159s %lu %lx", sdPath, &sz, &crc) != 3 ||
        !isSafeSdPath(sdPath) || sz == 0 || sz > kMaxBleTransferBytes) {
      notifyCtrl("ERR Bad PUT args");
      return;
    }
    if (!board.isSdMounted()) {
      notifyCtrl("ERR microSD not mounted");
      return;
    }
    uint8_t* buf = static_cast<uint8_t*>(
        heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buf == nullptr) {
      notifyCtrl("ERR Out of PSRAM");
      return;
    }
    if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      freeTransferLocked();
      g_xferKind        = XferKind::Put;
      std::strncpy(g_xferPath, sdPath, sizeof(g_xferPath) - 1);
      g_xferPath[sizeof(g_xferPath) - 1] = '\0';
      g_xferBuf         = buf;
      g_xferExpected    = static_cast<size_t>(sz);
      g_xferExpectedCrc = static_cast<uint32_t>(crc);
      xSemaphoreGive(g_mutex);
    }
    notifyCtrl("READY");
    return;
  }

  if (std::strcmp(cmd, "SETTINGS_GET") == 0) {
    JsonDocument doc;
    doc["font_size_preset"]     = settings.font_size_preset;
    doc["sleep_timeout_sec"]    = settings.sleep_timeout_sec;
    doc["sleep_wallpaper"]      = static_cast<uint8_t>(settings.sleep_wallpaper);
    doc["sleep_wallpaper_file"] = settings.sleep_wallpaper_file;
    doc["tz_offset_min"]        = settings.tz_offset_min;
    doc["use_24h_clock"]        = settings.use_24h_clock;
    doc["launcher_mode"]        = static_cast<uint8_t>(settings.launcher_mode);
    doc["wifi_ssid"]            = settings.wifi_ssid;
    doc["wifi_configured"]      = (settings.saved_wifi_count > 0);
    String payload = "SETTINGS ";
    serializeJson(doc, payload);
    notifyCtrl(payload.c_str());
    return;
  }

  if (std::strncmp(cmd, "SETTINGS_SET ", 13) == 0) {
    JsonDocument doc;
    if (deserializeJson(doc, cmd + 13)) {
      notifyCtrl("ERR Invalid settings JSON");
      return;
    }
    if (doc["font_size_preset"].is<int>()) {
      const int v = doc["font_size_preset"].as<int>();
      if (v >= 1 && v <= 3) settings.font_size_preset = static_cast<uint8_t>(v);
    }
    if (doc["sleep_timeout_sec"].is<int>()) {
      const int v = doc["sleep_timeout_sec"].as<int>();
      if (v == 0 || v == 60 || v == 180 || v == 300 || v == 600) {
        settings.sleep_timeout_sec = static_cast<uint16_t>(v);
      }
    }
    if (doc["sleep_wallpaper"].is<int>()) {
      const int v = doc["sleep_wallpaper"].as<int>();
      if (v >= 0 && v <= 4) settings.sleep_wallpaper = static_cast<SleepWallpaperStyle>(v);
    }
    if (doc["sleep_wallpaper_file"].is<const char*>()) {
      const char* wf = doc["sleep_wallpaper_file"].as<const char*>();
      std::strncpy(settings.sleep_wallpaper_file, wf ? wf : "",
                   sizeof(settings.sleep_wallpaper_file) - 1);
      settings.sleep_wallpaper_file[sizeof(settings.sleep_wallpaper_file) - 1] = '\0';
    }
    if (doc["tz_offset_min"].is<int>()) {
      const int v = doc["tz_offset_min"].as<int>();
      if (v >= -720 && v <= 840) settings.tz_offset_min = static_cast<int16_t>(v);
    }
    if (doc["use_24h_clock"].is<bool>()) {
      settings.use_24h_clock = doc["use_24h_clock"].as<bool>();
    }
    if (doc["launcher_mode"].is<int>()) {
      const int v = doc["launcher_mode"].as<int>();
      if (v >= 0 && v <= 2) settings.launcher_mode = static_cast<LauncherViewMode>(v);
    }
    SettingsStore::save(settings);
    AppRuntime::syncSettings(settings);
    out.needsRefresh = true;
    notifyCtrl("OK Settings saved!");
    return;
  }

  if (std::strncmp(cmd, "FS_LIST ", 8) == 0) {
    if (!board.isSdMounted()) {
      notifyCtrl("ERR microSD not mounted");
      return;
    }
    const char* rawPath = cmd + 8;
    String dirPath = (rawPath[0] == '\0') ? String("/") : String(rawPath);
    if (!dirPath.startsWith("/")) dirPath = "/" + dirPath;
    while (dirPath.length() > 1 && dirPath.endsWith("/")) {
      dirPath.remove(dirPath.length() - 1);
    }
    if (dirPath.indexOf("..") >= 0 || dirPath.indexOf('\\') >= 0) {
      notifyCtrl("ERR Invalid path");
      return;
    }

    board.prepareSdSpi();
    const uint64_t totalBytes = SD.totalBytes();
    const uint64_t usedBytes  = SD.usedBytes();
    File dir = SD.open(dirPath);
    const bool exists = (dir && dir.isDirectory());

    char hdr[240];
    std::snprintf(hdr, sizeof(hdr), "FS_BEGIN %d %llu %llu %s",
                  exists ? 1 : 0,
                  static_cast<unsigned long long>(totalBytes),
                  static_cast<unsigned long long>(usedBytes),
                  dirPath.c_str());
    notifyCtrl(hdr);
    delay(15);

    if (exists) {
      struct BleFsItem {
        String name;
        uint32_t size;
        bool is_dir;
      };
      std::vector<BleFsItem> items;
      while (items.size() < 120) {
        File f = dir.openNextFile();
        if (!f) break;
        const char* rn = f.name();
        const char* sl = rn ? std::strrchr(rn, '/') : nullptr;
        const char* base = sl ? (sl + 1) : rn;
        const bool isDir = f.isDirectory();
        const uint32_t sz = static_cast<uint32_t>(f.size());
        f.close();
        if (base == nullptr || base[0] == '\0' || base[0] == '.') continue;
        items.push_back(BleFsItem{String(base), sz, isDir});
      }
      dir.close();

      std::sort(items.begin(), items.end(), [](const BleFsItem& a, const BleFsItem& b) {
        if (a.is_dir != b.is_dir) return a.is_dir;
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
      });

      String batch = "FS_ITEMS\n";
      for (const auto& it : items) {
        String line = (it.is_dir ? "d\t" : "f\t") + String(it.size) + "\t" + it.name + "\n";
        if (batch.length() + line.length() > 380) {
          notifyCtrl(batch.c_str());
          delay(15);
          batch = "FS_ITEMS\n";
        }
        batch += line;
      }
      if (batch.length() > 9) {
        notifyCtrl(batch.c_str());
        delay(15);
      }
    } else if (dir) {
      dir.close();
    }

    notifyCtrl("FS_END");
    return;
  }

  if (std::strncmp(cmd, "FS_MKDIR ", 9) == 0) {
    const char* path = cmd + 9;
    if (!board.isSdMounted()) { notifyCtrl("ERR microSD not mounted"); return; }
    if (!isSafeSdPath(path)) { notifyCtrl("ERR Invalid path"); return; }
    ensureParentDirs(board, path);
    board.prepareSdSpi();
    if (!SD.exists(path) && !SD.mkdir(path)) {
      notifyCtrl("ERR Create folder failed");
      return;
    }
    notifyCtrl("OK MKDIR");
    return;
  }

  if (std::strncmp(cmd, "FS_MOVE ", 8) == 0) {
    if (!board.isSdMounted()) { notifyCtrl("ERR microSD not mounted"); return; }
    const char* sep = std::strchr(cmd + 8, '|');
    if (sep == nullptr) { notifyCtrl("ERR Bad FS_MOVE args"); return; }
    String from = String(cmd + 8).substring(0, static_cast<unsigned>(sep - (cmd + 8)));
    String to   = String(sep + 1);
    if (!isSafeSdPath(from.c_str()) || !isSafeSdPath(to.c_str())) {
      notifyCtrl("ERR Invalid path");
      return;
    }
    board.prepareSdSpi();
    if (!SD.exists(from)) { notifyCtrl("ERR Source not found"); return; }
    if (SD.exists(to)) { notifyCtrl("ERR Destination exists"); return; }
    ensureParentDirs(board, to.c_str());
    board.prepareSdSpi();
    if (!SD.rename(from, to)) {
      notifyCtrl("ERR Move failed");
      return;
    }
    if (from.startsWith("/apps") || to.startsWith("/apps")) {
      registry.scan(board);
      out.needsRefresh = true;
    }
    notifyCtrl("OK MOVED");
    return;
  }

  if (std::strncmp(cmd, "FS_DEL ", 7) == 0) {
    const char* path = cmd + 7;
    if (!board.isSdMounted()) { notifyCtrl("ERR microSD not mounted"); return; }
    if (!isSafeSdPath(path)) { notifyCtrl("ERR Invalid path"); return; }
    board.prepareSdSpi();
    if (!SD.exists(path)) { notifyCtrl("ERR Not found"); return; }
    File f = SD.open(path);
    const bool isDir = f && f.isDirectory();
    if (f) f.close();
    bool ok = isDir ? AppInstaller::removeRecursive(board, path) : SD.remove(path);
    if (!ok) { notifyCtrl("ERR Delete failed"); return; }
    if (std::strncmp(path, "/apps", 5) == 0) {
      registry.scan(board);
      out.needsRefresh = true;
    }
    notifyCtrl("OK DELETED");
    return;
  }

  notifyCtrl("ERR Unknown command");
}

void finishTransfer(BoardHal& board, AppRegistry& registry, BlePollResult& out) {
  XferKind kind = XferKind::None;
  char path[160] = {};
  uint8_t* buf = nullptr;
  size_t len = 0;
  uint32_t expectedCrc = 0;

  if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    kind        = g_xferKind;
    std::strncpy(path, g_xferPath, sizeof(path) - 1);
    buf         = g_xferBuf;
    len         = g_xferExpected;
    expectedCrc = g_xferExpectedCrc;
    g_xferBuf   = nullptr;  // Take ownership of buffer
    freeTransferLocked();
    xSemaphoreGive(g_mutex);
  }

  if (buf == nullptr || kind == XferKind::None) return;

  const uint32_t actualCrc = crc32Bytes(buf, len);
  if (actualCrc != expectedCrc) {
    heap_caps_free(buf);
    notifyCtrl("ERR CRC mismatch");
    return;
  }

  if (kind == XferKind::Install) {
    constexpr const char* kTmpPba = "/apps/.ble_tmp.pba";
    ensureParentDirs(board, kTmpPba);
    board.prepareSdSpi();
    if (SD.exists(kTmpPba)) SD.remove(kTmpPba);
    File f = SD.open(kTmpPba, FILE_WRITE);
    if (!f) {
      heap_caps_free(buf);
      notifyCtrl("ERR SD open failed");
      return;
    }
    const size_t written = f.write(buf, len);
    f.close();
    heap_caps_free(buf);
    if (written != len) {
      SD.remove(kTmpPba);
      notifyCtrl("ERR SD write failed");
      return;
    }
    const InstallResult res = AppInstaller::installPba(board, kTmpPba);
    board.prepareSdSpi();
    SD.remove(kTmpPba);
    if (!res.ok) {
      char err[96];
      std::snprintf(err, sizeof(err), "ERR %.60s", res.error);
      notifyCtrl(err);
      return;
    }
    registry.scan(board);
    BleService::refreshInfo(board, registry);
    out.needsRefresh = true;
    char okMsg[128];
    std::snprintf(okMsg, sizeof(okMsg), "OK INSTALLED %s %s", res.app_id, res.app_name);
    notifyCtrl(okMsg);
  } else if (kind == XferKind::Put) {
    ensureParentDirs(board, path);
    board.prepareSdSpi();
    if (SD.exists(path)) SD.remove(path);
    File f = SD.open(path, FILE_WRITE);
    if (!f) {
      heap_caps_free(buf);
      notifyCtrl("ERR SD open failed");
      return;
    }
    const size_t written = f.write(buf, len);
    f.close();
    heap_caps_free(buf);
    if (written != len) {
      notifyCtrl("ERR SD write failed");
      return;
    }
    if (std::strncmp(path, "/apps/", 6) == 0) {
      registry.scan(board);
    }
    BleService::refreshInfo(board, registry);
    out.needsRefresh = true;
    char okMsg[192];
    std::snprintf(okMsg, sizeof(okMsg), "OK SAVED %s", path);
    notifyCtrl(okMsg);
  }
}

}  // namespace

bool                 g_nimbleInited    = false;

bool BleService::begin(BoardHal& board, const SystemSettings& settings,
                       const AppRegistry& registry) {
  (void)settings;
  if (g_active) {
    refreshInfo(board, registry);
    return true;
  }

  if (g_mutex == nullptr) {
    g_mutex = xSemaphoreCreateMutex();
  }

  if (!g_nimbleInited) {
    NimBLEDevice::init("PocketBuddy");
    NimBLEDevice::setMTU(517);
    NimBLEDevice::setPower(ESP_PWR_LVL_P6);

    g_server = NimBLEDevice::createServer();
    g_server->setCallbacks(&g_serverCbs);

    NimBLEService* svc = g_server->createService(kServiceUuid);
    g_infoChar = svc->createCharacteristic(kInfoCharUuid, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
    g_ctrlChar = svc->createCharacteristic(kCtrlCharUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
    g_dataChar = svc->createCharacteristic(kDataCharUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);

    g_ctrlChar->setCallbacks(&g_ctrlCbs);
    g_dataChar->setCallbacks(&g_dataCbs);

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->addServiceUUID(kServiceUuid);
    adv->setName("PocketBuddy");
    adv->enableScanResponse(true);
    g_nimbleInited = true;
  }

  const String info = buildInfoJson(board, registry);
  if (g_infoChar != nullptr) {
    g_infoChar->setValue(reinterpret_cast<const uint8_t*>(info.c_str()), info.length());
  }

  g_active      = true;
  g_connected   = false;
  g_connChanged = false;
  NimBLEDevice::startAdvertising();
  Serial.println("[ble] Advertising as PocketBuddy");
  return true;
}

void BleService::stop() {
  if (!g_active) return;
  g_active      = false;
  g_connected   = false;
  g_connChanged = false;
  if (g_mutex != nullptr && xSemaphoreTake(g_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    freeTransferLocked();
    g_hasPendingCmd = false;
    xSemaphoreGive(g_mutex);
  }
  if (g_nimbleInited) {
    NimBLEDevice::stopAdvertising();
    if (g_server != nullptr) {
      const auto peers = g_server->getPeerDevices();
      for (uint16_t handle : peers) {
        g_server->disconnect(handle);
      }
    }
  }
  Serial.println("[ble] Paused");
}

void BleService::refreshInfo(BoardHal& board, const AppRegistry& registry) {
  if (!g_active || g_infoChar == nullptr) return;
  const String info = buildInfoJson(board, registry);
  g_infoChar->setValue(reinterpret_cast<const uint8_t*>(info.c_str()), info.length());
  if (g_connected) {
    g_infoChar->notify();
  }
}

void BleService::poll(BoardHal& board, SystemSettings& settings, AppRegistry& registry,
                      BlePollResult& out) {
  (void)settings;
  out = BlePollResult{};
  if (!g_active || g_mutex == nullptr) return;

  if (g_connChanged) {
    g_connChanged    = false;
    out.activity     = true;
    out.needsRefresh = true;
    refreshInfo(board, registry);
  }

  char cmd[512] = {};
  bool hasCmd = false;
  bool xferReady = false;
  bool xferOverflow = false;
  size_t progBytes = 0;

  if (xSemaphoreTake(g_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
    if (g_hasPendingCmd) {
      std::strncpy(cmd, g_pendingCmd, sizeof(cmd) - 1);
      g_hasPendingCmd = false;
      hasCmd = true;
    }
    if (g_xferOverflow) {
      xferOverflow = true;
      freeTransferLocked();
    } else if (g_xferReady) {
      xferReady = true;
    } else if (g_xferKind != XferKind::None && g_xferRecv >= g_xferLastProg + 8192u) {
      g_xferLastProg = g_xferRecv;
      progBytes = g_xferRecv;
    }
    xSemaphoreGive(g_mutex);
  }

  if (hasCmd) {
    out.activity = true;
    handleControlCommand(board, settings, registry, cmd, out);
  }
  if (xferOverflow) {
    out.activity = true;
    notifyCtrl("ERR Transfer overflow");
  } else if (xferReady) {
    out.activity = true;
    finishTransfer(board, registry, out);
  } else if (progBytes > 0) {
    out.activity = true;
    char pmsg[32];
    std::snprintf(pmsg, sizeof(pmsg), "PROG %u", static_cast<unsigned>(progBytes));
    notifyCtrl(pmsg);
  }
}

bool BleService::isActive() {
  return g_active;
}

bool BleService::isConnected() {
  return g_active && g_connected;
}

}  // namespace pocketbuddy
