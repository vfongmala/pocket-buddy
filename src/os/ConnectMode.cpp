#include "ConnectMode.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <SD.h>
#include <WebServer.h>
#include <WiFi.h>
#include <cstdio>
#include <cstring>

#include "AppInstaller.h"
#include "AppRuntime.h"
#include "OtaUpdater.h"
#include "QrRenderer.h"
#include "host_api.h"
#include "version.h"

namespace pocketbuddy {

namespace {

constexpr uint16_t    kHttpPort       = 80;
constexpr uint32_t    kStaTimeoutMs   = 8000;
constexpr const char* kApPassword     = "pocketbuddy";
constexpr const char* kMdnsHostname   = "pocket-buddy";

bool isSafeSdPath(const String& path) {
  if (path.length() < 2 || path[0] != '/') return false;
  if (path.indexOf("..") >= 0) return false;
  return true;
}

void ensureParentDirs(BoardHal& board, const String& filePath) {
  board.prepareSdSpi();
  int slash = filePath.indexOf('/', 1);
  while (slash > 0) {
    const String dir = filePath.substring(0, slash);
    if (!SD.exists(dir)) {
      SD.mkdir(dir);
    }
    slash = filePath.indexOf('/', slash + 1);
  }
}

const char kIndexHtml[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Pocket Buddy</title>
<style>
  body{font-family:system-ui,-apple-system,sans-serif;max-width:640px;margin:24px auto;padding:0 16px;color:#111;background:#f8f8f6}
  h1{margin:0 0 4px} .sub{color:#555;margin:0 0 20px;font-size:14px}
  .card{background:#fff;border:1px solid #ddd;border-radius:10px;padding:16px;margin-bottom:16px}
  h2{margin:0 0 12px;font-size:17px}
  label{display:block;font-size:13px;font-weight:600;margin:8px 0 4px}
  input[type=text],input[type=password],input[type=file],select{width:100%;box-sizing:border-box;padding:8px;border:1px solid #ccc;border-radius:6px;margin-bottom:8px;background:#fff}
  button{background:#111;color:#fff;border:0;border-radius:6px;padding:9px 14px;cursor:pointer;font-weight:600;margin-right:6px}
  button.secondary{background:#4b5563}
  button.danger{background:#b91c1c;padding:5px 10px;font-size:12px}
  .row{display:flex;justify-content:space-between;align-items:center;padding:8px 0;border-bottom:1px solid #eee}
  .row:last-child{border-bottom:0}
  #log{font-family:monospace;font-size:13px;background:#f1f1ef;padding:10px;border-radius:6px;white-space:pre-wrap;min-height:20px}
</style>
</head>
<body>
<h1>Pocket Buddy</h1>
<p class="sub" id="info">Loading device info...</p>

<div class="card">
  <h2>Installed Apps</h2>
  <div id="apps">Loading...</div>
</div>

<div class="card">
  <h2>Install / Update App (.pba)</h2>
  <label>Select a .pba app bundle (one file)</label>
  <input type="file" id="pbaFile" accept=".pba,.zip">
  <button onclick="installPba()">Install App</button>
</div>

<div class="card">
  <h2>Upload Any File to microSD</h2>
  <label>Destination path (e.g. /books/book.epub or /fonts/font.ttf)</label>
  <input type="text" id="rawPath" value="/books/">
  <input type="file" id="rawFile">
  <button onclick="uploadRaw()">Upload File</button>
</div>

<div class="card">
  <h2>Device Settings</h2>
  <label>Base OS Font Size</label>
  <select id="setFontSz">
    <option value="1">Small</option>
    <option value="2">Medium</option>
    <option value="3">Large</option>
  </select>
  <label>Sleep Timeout</label>
  <select id="setTimeout">
    <option value="60">1 min</option>
    <option value="180">3 min</option>
    <option value="300">5 min</option>
    <option value="600">10 min</option>
    <option value="0">Never</option>
  </select>
  <label>Sleep Wallpaper</label>
  <select id="setWallpaper">
    <option value="0">Minimal</option>
    <option value="1">Geometric</option>
    <option value="2">Blank</option>
  </select>
  <button onclick="saveSettings()">Save Settings</button>
</div>

<div class="card">
  <h2>Firmware Update (Dual-Slot OTA)</h2>
  <label>Local Push: upload firmware .bin</label>
  <input type="file" id="otaFile" accept=".bin">
  <button onclick="pushOta()">Flash Local .bin</button>
  <button class="secondary" onclick="pullOta()">Check Online Update</button>
</div>

<div class="card">
  <h2>Home Wi-Fi (optional)</h2>
  <label>SSID</label>
  <input type="text" id="ssid" placeholder="Your Wi-Fi network">
  <label>Password</label>
  <input type="password" id="pass" placeholder="Wi-Fi password">
  <button onclick="saveWifi()">Save Wi-Fi Credentials</button>
</div>

<div class="card">
  <h2>Status</h2>
  <div id="log">Ready.</div>
</div>

<script>
const log = (m) => { document.getElementById('log').textContent = m; };
async function refresh() {
  const info = await (await fetch('/api/info')).json();
  document.getElementById('info').textContent =
    `FW ${info.firmware_version} (${info.ota_slot}) · ${info.board} · HostApi v${info.host_api} · SD: ${info.sd_mounted ? 'OK' : 'None'} · Battery: ${info.battery_percent}%`;
  const apps = await (await fetch('/api/apps')).json();
  const el = document.getElementById('apps');
  if (!apps.length) { el.textContent = 'No apps installed yet.'; }
  else {
    el.innerHTML = apps.map(a =>
      `<div class="row"><div><b>${a.name}</b> <small>${a.version} (${a.id})</small></div>` +
      `<button class="danger" onclick="delApp('${a.id}')">Remove</button></div>`
    ).join('');
  }
  const st = await (await fetch('/api/settings')).json();
  document.getElementById('setFontSz').value = String(st.font_size_preset);
  document.getElementById('setTimeout').value = String(st.sleep_timeout_sec);
  document.getElementById('setWallpaper').value = String(st.sleep_wallpaper);
  if (st.wifi_ssid) document.getElementById('ssid').value = st.wifi_ssid;
}
async function uploadTo(path, file) {
  const fd = new FormData();
  fd.append('file', file, file.name);
  const res = await fetch('/api/upload?path=' + encodeURIComponent(path), { method: 'POST', body: fd });
  if (!res.ok) throw new Error(await res.text());
}
async function installPba() {
  try {
    const f = document.getElementById('pbaFile').files[0];
    if (!f) return log('Select a .pba file first.');
    log(`Installing ${f.name}...`);
    const fd = new FormData();
    fd.append('file', f, f.name);
    const res = await fetch('/api/apps', { method: 'POST', body: fd });
    const txt = await res.text();
    if (!res.ok) throw new Error(txt);
    log(txt + ' Exit Connect Mode on Sticky to launch.');
    await refresh();
  } catch (e) { log('Error: ' + e.message); }
}
async function uploadRaw() {
  try {
    const f = document.getElementById('rawFile').files[0];
    let p = document.getElementById('rawPath').value.trim();
    if (!f) return log('Select a file first.');
    if (p.endsWith('/')) p += f.name;
    log(`Uploading ${p}...`);
    await uploadTo(p, f);
    log(`Uploaded ${p} (${f.size} bytes).`);
    await refresh();
  } catch (e) { log('Error: ' + e.message); }
}
async function saveSettings() {
  try {
    const body = {
      font_size_preset: Number(document.getElementById('setFontSz').value),
      sleep_timeout_sec: Number(document.getElementById('setTimeout').value),
      sleep_wallpaper: Number(document.getElementById('setWallpaper').value)
    };
    const res = await fetch('/api/settings', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    });
    log(await res.text());
  } catch (e) { log('Error: ' + e.message); }
}
async function pushOta() {
  try {
    const f = document.getElementById('otaFile').files[0];
    if (!f) return log('Select a firmware .bin file first.');
    log(`Uploading ${f.name} (${f.size} bytes) to inactive OTA slot...`);
    const fd = new FormData();
    fd.append('file', f, f.name);
    const res = await fetch('/api/ota', { method: 'POST', body: fd });
    const txt = await res.text();
    if (!res.ok) throw new Error(txt);
    log(txt);
  } catch (e) { log('OTA Error: ' + e.message); }
}
async function pullOta() {
  try {
    log('Checking pocket-buddy-hub for firmware updates...');
    const res = await fetch('/api/ota/pull', { method: 'POST', body: '{}' });
    const txt = await res.text();
    if (!res.ok) throw new Error(txt);
    log(txt);
  } catch (e) { log('Online OTA Error: ' + e.message); }
}
async function delApp(id) {
  log(`Removing ${id}...`);
  await fetch('/api/apps?id=' + encodeURIComponent(id), { method: 'DELETE' });
  log(`Removed ${id}.`);
  await refresh();
}
async function saveWifi() {
  const ssid = document.getElementById('ssid').value.trim();
  const pass = document.getElementById('pass').value;
  const res = await fetch('/api/wifi', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ ssid, pass })
  });
  log(await res.text());
}
refresh();
</script>
</body>
</html>)HTML";

void drawConnectScreen(BoardHal& board,
                       bool isApMode,
                       bool showUrlQr,
                       const char* ssid,
                       const char* pass,
                       const char* ipStr,
                       const char* statusLine) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());

  board.clearBuffer();

  // Header
  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print("Connect Mode (Wi-Fi)");

  gfx.setTextColor(kColorBlack);
  int16_t y = 68;
  char buf[96];

  auto line = [&](const char* txt, uint8_t sz = 2) {
    gfx.setTextSize(sz);
    gfx.setCursor(20, y);
    gfx.print(txt);
    y += (sz * 8) + 10;
  };

  line(isApMode ? "Mode: Hotspot (SoftAP)" : "Mode: Home Wi-Fi (STA)");

  std::snprintf(buf, sizeof(buf), "SSID: %s", ssid);
  line(buf);

  if (isApMode && pass != nullptr && pass[0] != '\0') {
    std::snprintf(buf, sizeof(buf), "Pass: %s", pass);
    line(buf);
  }

  std::snprintf(buf, sizeof(buf), "URL:  http://%s", ipStr);
  line(buf);

  std::snprintf(buf, sizeof(buf), "SD: %s   FW: %s (%s)",
                board.isSdMounted() ? "OK" : "NONE",
                PB_FIRMWARE_VERSION,
                OtaUpdater::runningSlotLabel());
  line(buf);

  // QR Code block
  if (ipStr != nullptr && std::strcmp(ipStr, "connecting...") != 0) {
    char qrPayload[128] = {};
    const char* qrLabel = "";
    if (isApMode && !showUrlQr) {
      std::snprintf(qrPayload, sizeof(qrPayload), "WIFI:T:WPA;S:%s;P:%s;;",
                    ssid, pass ? pass : "");
      qrLabel = "1. Scan to Join Wi-Fi";
    } else {
      std::snprintf(qrPayload, sizeof(qrPayload), "http://%s/", ipStr);
      qrLabel = isApMode ? "2. Scan to Open Web UI" : "Scan to Open Web UI";
    }

    y += 6;
    const int16_t qrBox = 240;
    const int16_t qrX   = (w - qrBox) / 2;
    gfx.drawRect(qrX - 4, y - 4, qrBox + 8, qrBox + 8, kColorBlack);
    QrRenderer::draw(gfx, qrX, y, qrBox, qrPayload, kColorBlack, kColorWhite);
    y += qrBox + 12;

    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.setTextSize(2);
    gfx.getTextBounds(qrLabel, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor((w - static_cast<int16_t>(tw)) / 2, y);
    gfx.print(qrLabel);
    y += 28;
  }

  if (statusLine != nullptr && statusLine[0] != '\0') {
    const int16_t bannerY = h - 122;
    gfx.fillRect(16, bannerY, w - 32, 40, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(26, bannerY + 12);
    gfx.print(statusLine);
    gfx.setTextColor(kColorBlack);
  }

  // Footer
  gfx.drawFastHLine(16, h - 72, w - 32, kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, h - 58);
  gfx.print(isApMode ? "UP/DN: toggle Wi-Fi / URL QR" : "http://pocket-buddy.local");
  gfx.setCursor(16, h - 32);
  gfx.print("OK / Hold UP: exit & stop Wi-Fi");
}

}  // namespace

void ConnectMode::run(BoardHal& board, SystemSettings& settings, AppRegistry& registry) {
  if (!board.isSdMounted()) {
    board.mountSd();
  }

  bool   isApMode  = true;
  bool   showUrlQr = false;
  char   ssid[40]  = {};
  String ipStr;

  // Try saved home Wi-Fi first if configured.
  if (settings.wifi_ssid[0] != '\0') {
    drawConnectScreen(board, false, true, settings.wifi_ssid, nullptr,
                      "connecting...", "Joining Wi-Fi...");
    board.refresh(true);

    WiFi.mode(WIFI_STA);
    WiFi.begin(settings.wifi_ssid, settings.wifi_pass);
    const uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < kStaTimeoutMs) {
      delay(100);
    }

    if (WiFi.status() == WL_CONNECTED) {
      isApMode  = false;
      showUrlQr = true;
      std::strncpy(ssid, settings.wifi_ssid, sizeof(ssid) - 1);
      ipStr = WiFi.localIP().toString();
    } else {
      WiFi.disconnect(true);
    }
  }

  if (isApMode) {
    uint8_t mac[6] = {};
    WiFi.macAddress(mac);
    std::snprintf(ssid, sizeof(ssid), "PocketBuddy-%02X%02X", mac[4], mac[5]);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(ssid, kApPassword);
    delay(100);
    ipStr = WiFi.softAPIP().toString();
  }

  MDNS.begin(kMdnsHostname);

  Serial.printf("[wifi] Connect Mode active (%s) SSID=%s IP=%s\n",
                isApMode ? "AP" : "STA", ssid, ipStr.c_str());

  drawConnectScreen(board, isApMode, showUrlQr, ssid, isApMode ? kApPassword : nullptr,
                    ipStr.c_str(), "Server ready");
  board.refresh(true);

  WebServer  server(kHttpPort);
  File       uploadFile;
  bool       uploadOk      = false;
  String     uploadPath;
  size_t     uploadBytes   = 0;
  OtaUpdater otaUpdater;
  bool       otaOk         = false;
  bool       pendingReboot = false;
  bool       needsUiUpdate = false;
  char       lastStatus[64] = {};

  server.on("/", HTTP_GET, [&]() {
    server.send_P(200, "text/html", kIndexHtml);
  });

  server.on("/api/info", HTTP_GET, [&]() {
    JsonDocument doc;
    const BatteryInfo batt = board.readBattery();
    doc["board"]            = board.boardName();
    doc["arch"]             = board.chipArch();
    doc["firmware_version"] = PB_FIRMWARE_VERSION;
    doc["ota_slot"]         = OtaUpdater::runningSlotLabel();
    doc["host_api"]         = PB_HOST_API_VERSION;
    doc["sd_mounted"]       = board.isSdMounted();
    doc["apps_count"]       = registry.count();
    doc["battery_percent"]  = batt.valid ? batt.percent : -1;
    doc["wifi_mode"]        = isApMode ? "ap" : "sta";
    doc["ip"]               = ipStr;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/settings", HTTP_GET, [&]() {
    JsonDocument doc;
    doc["font_size_preset"]  = settings.font_size_preset;
    doc["sleep_timeout_sec"] = settings.sleep_timeout_sec;
    doc["sleep_wallpaper"]   = static_cast<uint8_t>(settings.sleep_wallpaper);
    doc["wifi_ssid"]         = settings.wifi_ssid;
    doc["wifi_configured"]   = (settings.wifi_ssid[0] != '\0');
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/settings", HTTP_POST, [&]() {
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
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
      if (v >= 0 && v <= 2) settings.sleep_wallpaper = static_cast<SleepWallpaperStyle>(v);
    }
    SettingsStore::save(settings);
    AppRuntime::syncSettings(settings);
    std::snprintf(lastStatus, sizeof(lastStatus), "Settings saved");
    needsUiUpdate = true;
    server.send(200, "text/plain", "Settings saved!");
  });

  server.on("/api/apps", HTTP_GET, [&]() {
    registry.scan(board);
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (size_t i = 0; i < registry.count(); ++i) {
      const AppEntry& a = registry.at(i);
      JsonObject obj    = arr.add<JsonObject>();
      obj["id"]         = a.id;
      obj["name"]       = a.name;
      obj["version"]    = a.version;
      obj["compatible"] = a.compatible;
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/apps", HTTP_DELETE, [&]() {
    const String id = server.arg("id");
    if (id.isEmpty() || id.indexOf('/') >= 0 || id.indexOf("..") >= 0) {
      server.send(400, "text/plain", "Invalid app id");
      return;
    }
    const String dir = "/apps/" + id;
    if (AppInstaller::removeRecursive(board, dir.c_str())) {
      registry.scan(board);
      std::snprintf(lastStatus, sizeof(lastStatus), "Removed: %.36s", id.c_str());
      needsUiUpdate = true;
      server.send(200, "text/plain", "OK");
    } else {
      server.send(404, "text/plain", "Not found");
    }
  });

  static constexpr const char* kTempPbaPath = "/apps/.incoming.pba";
  server.on(
      "/api/apps", HTTP_POST,
      [&]() {
        if (!uploadOk) {
          server.send(500, "text/plain", "Upload failed (check microSD)");
          return;
        }
        const InstallResult ir = AppInstaller::installPba(board, kTempPbaPath);
        board.prepareSdSpi();
        SD.remove(kTempPbaPath);
        if (ir.ok) {
          registry.scan(board);
          std::snprintf(lastStatus, sizeof(lastStatus), "Installed: %.32s", ir.app_name);
          needsUiUpdate = true;
          char msg[128];
          std::snprintf(msg, sizeof(msg), "Installed %s (%s)!", ir.app_name, ir.app_id);
          server.send(200, "text/plain", msg);
        } else {
          std::snprintf(lastStatus, sizeof(lastStatus), "Err: %.38s", ir.error);
          needsUiUpdate = true;
          server.send(400, "text/plain", ir.error[0] ? ir.error : "Install failed");
        }
      },
      [&]() {
        HTTPUpload& up = server.upload();
        if (up.status == UPLOAD_FILE_START) {
          uploadOk    = false;
          uploadBytes = 0;
          if (board.isSdMounted()) {
            ensureParentDirs(board, kTempPbaPath);
            board.prepareSdSpi();
            if (SD.exists(kTempPbaPath)) {
              SD.remove(kTempPbaPath);
            }
            uploadFile = SD.open(kTempPbaPath, FILE_WRITE);
            uploadOk   = static_cast<bool>(uploadFile);
            Serial.printf("[wifi] .pba upload start (ok=%d)\n", uploadOk ? 1 : 0);
          }
        } else if (up.status == UPLOAD_FILE_WRITE) {
          if (uploadOk && uploadFile) {
            board.prepareSdSpi();
            const size_t written = uploadFile.write(up.buf, up.currentSize);
            uploadBytes += written;
            if (written != up.currentSize) {
              uploadOk = false;
            }
          }
        } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
          if (uploadFile) {
            uploadFile.close();
          }
          if (up.status == UPLOAD_FILE_ABORTED) {
            uploadOk = false;
          }
          Serial.printf("[wifi] .pba upload done (%u bytes, ok=%d)\n",
                        static_cast<unsigned>(uploadBytes), uploadOk ? 1 : 0);
        }
      });

  server.on(
      "/api/upload", HTTP_POST,
      [&]() {
        if (uploadOk) {
          registry.scan(board);
          std::snprintf(lastStatus, sizeof(lastStatus), "Saved %u B",
                        static_cast<unsigned>(uploadBytes));
          needsUiUpdate = true;
          server.send(200, "text/plain", "OK");
        } else {
          server.send(500, "text/plain", "Upload failed (check microSD & path)");
        }
      },
      [&]() {
        HTTPUpload& up = server.upload();
        if (up.status == UPLOAD_FILE_START) {
          uploadOk    = false;
          uploadBytes = 0;
          uploadPath  = server.arg("path");
          if (board.isSdMounted() && isSafeSdPath(uploadPath)) {
            ensureParentDirs(board, uploadPath);
            board.prepareSdSpi();
            if (SD.exists(uploadPath)) {
              SD.remove(uploadPath);
            }
            uploadFile = SD.open(uploadPath, FILE_WRITE);
            uploadOk   = static_cast<bool>(uploadFile);
            Serial.printf("[wifi] Upload start: %s (ok=%d)\n", uploadPath.c_str(), uploadOk ? 1 : 0);
          }
        } else if (up.status == UPLOAD_FILE_WRITE) {
          if (uploadOk && uploadFile) {
            board.prepareSdSpi();
            const size_t written = uploadFile.write(up.buf, up.currentSize);
            uploadBytes += written;
            if (written != up.currentSize) {
              uploadOk = false;
            }
          }
        } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
          if (uploadFile) {
            uploadFile.close();
          }
          if (up.status == UPLOAD_FILE_ABORTED) {
            uploadOk = false;
          }
          Serial.printf("[wifi] Upload done: %s (%u bytes, ok=%d)\n",
                        uploadPath.c_str(), static_cast<unsigned>(uploadBytes), uploadOk ? 1 : 0);
        }
      });

  // --- Push OTA: stream firmware .bin directly to inactive OTA slot ---
  server.on(
      "/api/ota", HTTP_POST,
      [&]() {
        char err[96] = {};
        if (otaOk && otaUpdater.finishPush(err, sizeof(err))) {
          char msg[96];
          std::snprintf(msg, sizeof(msg),
                        "OTA flashed (%u bytes)! Rebooting into new slot...",
                        static_cast<unsigned>(otaUpdater.bytesWritten()));
          server.send(200, "text/plain", msg);
          pendingReboot = true;
        } else {
          otaUpdater.abortPush();
          const char* reason = err[0] ? err : (otaUpdater.lastError()[0] ? otaUpdater.lastError() : "OTA failed");
          std::snprintf(lastStatus, sizeof(lastStatus), "OTA err: %.34s", reason);
          needsUiUpdate = true;
          server.send(400, "text/plain", reason);
        }
      },
      [&]() {
        HTTPUpload& up = server.upload();
        if (up.status == UPLOAD_FILE_START) {
          otaOk = otaUpdater.beginPush(0);
        } else if (up.status == UPLOAD_FILE_WRITE) {
          if (otaOk) {
            otaOk = otaUpdater.writeChunk(up.buf, up.currentSize);
          }
        } else if (up.status == UPLOAD_FILE_ABORTED) {
          otaOk = false;
          otaUpdater.abortPush();
        }
      });

  // --- Online Pull OTA: fetch firmware.json from pocket-buddy-hub (or custom URL) ---
  server.on("/api/ota/pull", HTTP_POST, [&]() {
    if (isApMode || WiFi.status() != WL_CONNECTED) {
      server.send(400, "text/plain", "Online OTA requires Home Wi-Fi (save Wi-Fi below & reconnect).");
      return;
    }

    const char* manifestUrl = PB_HUB_FIRMWARE_URL;
    const char* directUrl   = nullptr;
    const char* sha256      = nullptr;
    bool        force       = false;

    JsonDocument doc;
    if (server.arg("plain").length() > 0 && !deserializeJson(doc, server.arg("plain"))) {
      if (doc["manifest_url"].is<const char*>()) manifestUrl = doc["manifest_url"].as<const char*>();
      if (doc["url"].is<const char*>())          directUrl   = doc["url"].as<const char*>();
      if (doc["sha256"].is<const char*>())       sha256      = doc["sha256"].as<const char*>();
      force = doc["force"] | false;
    }

    drawConnectScreen(board, isApMode, showUrlQr, ssid, nullptr,
                      ipStr.c_str(), "Checking online OTA...");
    board.refresh(false);

    const OtaPullResult r = (directUrl != nullptr && directUrl[0] != '\0')
        ? OtaUpdater::pullFromBinaryUrl(directUrl, sha256)
        : OtaUpdater::pullFromManifest(board.boardName(), manifestUrl, force);

    if (!r.ok) {
      std::snprintf(lastStatus, sizeof(lastStatus), "OTA: %.36s", r.error);
      needsUiUpdate = true;
      server.send(400, "text/plain", r.error[0] ? r.error : "Online OTA failed");
      return;
    }

    if (r.up_to_date) {
      char msg[96];
      std::snprintf(msg, sizeof(msg), "Already up to date (v%s).", PB_FIRMWARE_VERSION);
      std::snprintf(lastStatus, sizeof(lastStatus), "FW v%s up to date", PB_FIRMWARE_VERSION);
      needsUiUpdate = true;
      server.send(200, "text/plain", msg);
      return;
    }

    char msg[96];
    std::snprintf(msg, sizeof(msg), "Downloaded v%s! Rebooting into new slot...",
                  r.version[0] ? r.version : "new");
    server.send(200, "text/plain", msg);
    pendingReboot = true;
  });

  server.on("/api/wifi", HTTP_POST, [&]() {
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }
    const char* newSsid = doc["ssid"] | "";
    const char* newPass = doc["pass"] | "";
    std::strncpy(settings.wifi_ssid, newSsid, sizeof(settings.wifi_ssid) - 1);
    settings.wifi_ssid[sizeof(settings.wifi_ssid) - 1] = '\0';
    std::strncpy(settings.wifi_pass, newPass, sizeof(settings.wifi_pass) - 1);
    settings.wifi_pass[sizeof(settings.wifi_pass) - 1] = '\0';
    SettingsStore::save(settings);
    std::snprintf(lastStatus, sizeof(lastStatus), "Saved Wi-Fi: %.28s", settings.wifi_ssid);
    needsUiUpdate = true;
    server.send(200, "text/plain", "Saved! Re-enter Connect Mode to join.");
  });

  server.begin();

  while (true) {
    server.handleClient();

    if (pendingReboot) {
      drawConnectScreen(board, isApMode, showUrlQr, ssid, isApMode ? kApPassword : nullptr,
                        ipStr.c_str(), "OTA OK! Rebooting...");
      board.refresh(true);
      delay(600);
      ESP.restart();
    }

    if (needsUiUpdate) {
      needsUiUpdate = false;
      drawConnectScreen(board, isApMode, showUrlQr, ssid, isApMode ? kApPassword : nullptr,
                        ipStr.c_str(), lastStatus);
      board.refresh(false);
    }

    const LogicalEvent ev = board.pollEvent();
    if (isApMode && (ev == LogicalEvent::Up || ev == LogicalEvent::Down)) {
      showUrlQr = !showUrlQr;
      drawConnectScreen(board, isApMode, showUrlQr, ssid, kApPassword,
                        ipStr.c_str(), lastStatus);
      board.refresh(false);
    } else if (ev == LogicalEvent::Confirm || ev == LogicalEvent::Back) {
      break;
    }
    delay(2);
  }

  server.stop();
  MDNS.end();
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.println("[wifi] Connect Mode stopped (Wi-Fi OFF)");

  if (board.isSdMounted()) {
    registry.scan(board);
  }
}

}  // namespace pocketbuddy
