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
#include "host_api.h"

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
  input[type=text],input[type=password],input[type=file]{width:100%;box-sizing:border-box;padding:8px;border:1px solid #ccc;border-radius:6px;margin-bottom:8px}
  button{background:#111;color:#fff;border:0;border-radius:6px;padding:9px 14px;cursor:pointer;font-weight:600}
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
    `${info.board} (${info.arch}) · HostApi v${info.host_api} · SD: ${info.sd_mounted ? 'OK' : 'None'} · Battery: ${info.battery_percent}%`;
  const apps = await (await fetch('/api/apps')).json();
  const el = document.getElementById('apps');
  if (!apps.length) { el.textContent = 'No apps installed yet.'; return; }
  el.innerHTML = apps.map(a =>
    `<div class="row"><div><b>${a.name}</b> <small>${a.version} (${a.id})</small></div>` +
    `<button class="danger" onclick="delApp('${a.id}')">Remove</button></div>`
  ).join('');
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
  int16_t y = 80;
  char buf[80];

  auto line = [&](const char* txt, uint8_t sz = 2) {
    gfx.setTextSize(sz);
    gfx.setCursor(20, y);
    gfx.print(txt);
    y += (sz * 8) + 14;
  };

  line(isApMode ? "Mode: Hotspot (SoftAP)" : "Mode: Home Wi-Fi (STA)");

  std::snprintf(buf, sizeof(buf), "SSID: %s", ssid);
  line(buf);

  if (isApMode && pass != nullptr && pass[0] != '\0') {
    std::snprintf(buf, sizeof(buf), "Pass: %s", pass);
    line(buf);
  }

  y += 12;
  gfx.drawRect(16, y, w - 32, 108, kColorBlack);
  gfx.drawRect(18, y + 2, w - 36, 104, kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(28, y + 16);
  gfx.print("Open in browser:");
  std::snprintf(buf, sizeof(buf), "http://%s", ipStr);
  gfx.setCursor(28, y + 48);
  gfx.print(buf);
  gfx.setCursor(28, y + 76);
  gfx.print("http://pocket-buddy.local");
  y += 128;

  std::snprintf(buf, sizeof(buf), "microSD: %s", board.isSdMounted() ? "Ready" : "NOT MOUNTED");
  line(buf);

  if (statusLine != nullptr && statusLine[0] != '\0') {
    y += 8;
    gfx.fillRect(16, y, w - 32, 44, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(26, y + 14);
    gfx.print(statusLine);
    gfx.setTextColor(kColorBlack);
  }

  // Footer
  gfx.drawFastHLine(16, h - 72, w - 32, kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, h - 58);
  gfx.print("OK / Hold UP: exit & stop Wi-Fi");
  gfx.setCursor(16, h - 32);
  gfx.print("Apps rescan automatically");
}

}  // namespace

void ConnectMode::run(BoardHal& board, SystemSettings& settings, AppRegistry& registry) {
  // Ensure microSD is mounted so uploads can write directly to it.
  if (!board.isSdMounted()) {
    board.mountSd();
  }

  bool   isApMode = true;
  char   ssid[40] = {};
  String ipStr;

  // Try saved home Wi-Fi first if configured.
  if (settings.wifi_ssid[0] != '\0') {
    drawConnectScreen(board, false, settings.wifi_ssid, nullptr, "connecting...", "Joining Wi-Fi...");
    board.refresh(true);

    WiFi.mode(WIFI_STA);
    WiFi.begin(settings.wifi_ssid, settings.wifi_pass);
    const uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < kStaTimeoutMs) {
      delay(100);
    }

    if (WiFi.status() == WL_CONNECTED) {
      isApMode = false;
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

  drawConnectScreen(board, isApMode, ssid, isApMode ? kApPassword : nullptr,
                    ipStr.c_str(), "Server ready");
  board.refresh(true);

  WebServer server(kHttpPort);
  File      uploadFile;
  bool      uploadOk      = false;
  String    uploadPath;
  size_t    uploadBytes   = 0;
  bool      needsUiUpdate = false;
  char      lastStatus[64] = {};

  server.on("/", HTTP_GET, [&]() {
    server.send_P(200, "text/html", kIndexHtml);
  });

  server.on("/api/info", HTTP_GET, [&]() {
    JsonDocument doc;
    const BatteryInfo batt = board.readBattery();
    doc["board"]           = board.boardName();
    doc["arch"]            = board.chipArch();
    doc["host_api"]        = PB_HOST_API_VERSION;
    doc["sd_mounted"]      = board.isSdMounted();
    doc["apps_count"]      = registry.count();
    doc["battery_percent"] = batt.valid ? batt.percent : -1;
    doc["ip"]              = ipStr;
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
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

  // Single-file .pba bundle installer: streams upload to /apps/.incoming.pba, validates & unpacks.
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

    if (needsUiUpdate) {
      needsUiUpdate = false;
      drawConnectScreen(board, isApMode, ssid, isApMode ? kApPassword : nullptr,
                        ipStr.c_str(), lastStatus);
      board.refresh(false);
    }

    const LogicalEvent ev = board.pollEvent();
    if (ev == LogicalEvent::Confirm || ev == LogicalEvent::Back) {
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
