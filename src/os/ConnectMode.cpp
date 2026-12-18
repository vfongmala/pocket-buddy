#include "ConnectMode.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <SD.h>
#include <WebServer.h>
#include <WiFi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <vector>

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
constexpr size_t      kMaxFsEntries   = 200;

String normalizeSdPath(const String& raw) {
  String p = raw;
  p.trim();
  if (p.isEmpty()) return "";
  while (p.length() > 1 && p.endsWith("/")) {
    p.remove(p.length() - 1);
  }
  return p;
}

bool isSafeSdPath(const String& path, bool allowRoot = false) {
  if (path.isEmpty() || path[0] != '/') return false;
  if (!allowRoot && path.length() < 2) return false;
  if (path.indexOf("..") >= 0 || path.indexOf('\\') >= 0 ||
      path.indexOf('\r') >= 0 || path.indexOf('\n') >= 0) {
    return false;
  }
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

bool ensureDirRecursive(BoardHal& board, const String& dirPath) {
  ensureParentDirs(board, dirPath);
  board.prepareSdSpi();
  if (SD.exists(dirPath)) {
    File f = SD.open(dirPath);
    const bool isDir = f && f.isDirectory();
    if (f) f.close();
    return isDir;
  }
  return SD.mkdir(dirPath);
}

struct FsListItem {
  String   name;
  uint32_t size;
  bool     is_dir;
};

const char kIndexHtml[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Pocket Buddy</title>
<style>
  :root{--bg:#f6f6f3;--card:#fff;--ink:#141413;--muted:#5c5c58;--line:#e2e2dc;--accent:#111}
  *{box-sizing:border-box}
  body{font-family:system-ui,-apple-system,sans-serif;max-width:740px;margin:20px auto;padding:0 14px 40px;color:var(--ink);background:var(--bg)}
  h1{margin:0 0 4px;font-size:24px}
  .sub{color:var(--muted);margin:0 0 16px;font-size:13px}
  .tabs{display:flex;gap:6px;border-bottom:2px solid var(--line);margin-bottom:16px;overflow-x:auto}
  .tab{background:transparent;color:var(--muted);border:0;border-bottom:3px solid transparent;border-radius:6px 6px 0 0;padding:10px 14px;cursor:pointer;font-weight:600;font-size:14px;white-space:nowrap;margin-bottom:-2px}
  .tab:hover{color:var(--ink)}
  .tab.active{color:var(--ink);border-bottom-color:var(--accent);background:#fff}
  .panel{display:none}
  .panel.active{display:block}
  .card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:16px;margin-bottom:14px}
  h2{margin:0 0 12px;font-size:16px}
  label{display:block;font-size:13px;font-weight:600;margin:8px 0 4px}
  input[type=text],input[type=password],input[type=file],select{width:100%;padding:8px;border:1px solid #ccc;border-radius:6px;margin-bottom:8px;background:#fff;font-size:14px}
  button{background:var(--accent);color:#fff;border:0;border-radius:6px;padding:8px 13px;cursor:pointer;font-weight:600;font-size:13px}
  button.secondary{background:#4b5563}
  button.ghost{background:#eeeeea;color:var(--ink)}
  button.sm{padding:5px 9px;font-size:12px}
  button.danger{background:#b91c1c}
  .row{display:flex;justify-content:space-between;align-items:center;gap:8px;padding:9px 0;border-bottom:1px solid #eee;flex-wrap:wrap}
  .row:last-child{border-bottom:0}
  .actions{display:flex;gap:5px;flex-wrap:wrap}
  .pills{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:10px}
  .pill{background:#eeeeea;color:var(--ink);border:0;border-radius:999px;padding:4px 10px;font-size:12px;font-weight:600;cursor:pointer}
  .pill:hover{background:#dcdcd6}
  .toolbar{display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;margin-bottom:10px;padding-bottom:10px;border-bottom:1px solid var(--line)}
  .crumbs{font-size:14px;font-weight:600;display:flex;align-items:center;flex-wrap:wrap;gap:4px}
  .crumbs a{color:var(--ink);text-decoration:none;padding:2px 5px;border-radius:4px;background:#f1f1ed}
  .crumbs a:hover{background:#e2e2dc}
  .fname{display:flex;align-items:center;gap:8px;min-width:0;flex:1;word-break:break-word}
  .fname.dir{cursor:pointer;font-weight:600}
  .fname.dir:hover{text-decoration:underline}
  .fsize{font-size:12px;color:var(--muted);white-space:nowrap}
  .storage{font-size:12px;color:var(--muted);margin-top:10px;padding-top:8px;border-top:1px solid #eee}
  .kv{display:grid;grid-template-columns:130px 1fr;gap:6px 12px;font-size:14px}
  .kv .k{color:var(--muted);font-weight:600}
  #log{font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:12px;background:#1f2937;color:#f9fafb;padding:10px 12px;border-radius:8px;white-space:pre-wrap;min-height:20px;margin-top:12px}
  .hdr{display:flex;align-items:center;justify-content:space-between;gap:10px}
  .badge{display:inline-flex;align-items:center;gap:6px;padding:4px 10px;border-radius:999px;font-size:12px;font-weight:600;border:1px solid var(--line);background:#fff}
  .dot{width:8px;height:8px;border-radius:50%;background:#999}
  .badge.on{border-color:#86efac;background:#f0fdf4;color:#166534}.badge.on .dot{background:#22c55e}
  .badge.off{border-color:#fca5a5;background:#fef2f2;color:#991b1b}.badge.off .dot{background:#ef4444}
</style>
</head>
<body>
<div class="hdr">
  <h1>Pocket Buddy</h1>
  <span id="connBadge" class="badge"><span class="dot"></span>Connecting...</span>
</div>
<p class="sub" id="info">Loading device info...</p>

<nav class="tabs" role="tablist">
  <button class="tab active" data-tab="apps" onclick="switchTab('apps')">Apps</button>
  <button class="tab" data-tab="files" onclick="switchTab('files')">Files (SD)</button>
  <button class="tab" data-tab="settings" onclick="switchTab('settings')">Settings</button>
  <button class="tab" data-tab="system" onclick="switchTab('system')">System / OTA</button>
</nav>

<section id="tab-apps" class="panel active">
  <div class="card">
    <h2>Installed Apps</h2>
    <div id="apps">Loading...</div>
  </div>
  <div class="card" id="appSettingsCard" style="display:none">
    <div style="display:flex;justify-content:space-between;align-items:center;gap:8px;margin-bottom:8px">
      <h2 id="appSetTitle" style="margin:0">App Settings</h2>
      <button class="ghost sm" onclick="closeAppSettings()">Close</button>
    </div>
    <p class="hint" id="appSetProfile" style="margin:0 0 10px"></p>
    <div id="appSetFields"></div>
    <button onclick="saveAppSettings()">Save App Settings</button>
  </div>
  <div class="card">
    <h2>Install / Update App (.pba)</h2>
    <label>Select a single .pba app bundle</label>
    <input type="file" id="pbaFile" accept=".pba,.zip">
    <button onclick="installPba()">Install App</button>
  </div>
</section>

<section id="tab-files" class="panel">
  <div class="card">
    <div class="pills">
      <button class="pill" onclick="openDir('/')">/ (root)</button>
      <button class="pill" onclick="openDir('/books')">/books</button>
      <button class="pill" onclick="openDir('/fonts')">/fonts</button>
      <button class="pill" onclick="openDir('/wallpapers')">/wallpapers</button>
      <button class="pill" onclick="openDir('/apps')">/apps</button>
      <button class="pill" onclick="openDir('/data')">/data</button>
    </div>
    <div class="toolbar">
      <div class="crumbs" id="fsCrumbs">SD</div>
      <div class="actions">
        <button class="ghost sm" onclick="goUpDir()">Up</button>
        <button class="ghost sm" onclick="fsMkdir()">+ New Folder</button>
        <button class="sm" onclick="document.getElementById('fsUploadInput').click()">Upload Here</button>
        <input type="file" id="fsUploadInput" multiple style="display:none" onchange="fsUploadFiles(this.files)">
      </div>
    </div>
    <div id="fsList">Loading...</div>
    <div class="storage" id="fsStorage"></div>
    <p class="hint">Tip: Images uploaded into <code>/wallpapers</code> are automatically resized to 480&times;800 for fast e-ink display (direct SD files must be &le; 2 MB).</p>
  </div>
</section>

<section id="tab-settings" class="panel">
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
      <option value="3">Custom (SD /wallpapers/)</option>
      <option value="4">Random (SD /wallpapers/)</option>
    </select>
    <label>Clock Format</label>
    <select id="setClk24h">
      <option value="1">24-hour (17:30)</option>
      <option value="0">12-hour (5:30p)</option>
    </select>
    <label>Launcher Layout</label>
    <select id="setLauncherMode">
      <option value="0">List</option>
      <option value="1">Card</option>
      <option value="2">Thumbnail Grid</option>
    </select>
    <div style="display:flex;gap:8px;flex-wrap:wrap">
      <button onclick="saveSettings()">Save Settings</button>
      <button class="ghost" onclick="syncBrowserTime()">Sync Clock &amp; Timezone from Browser</button>
    </div>
  </div>
  <div class="card">
    <h2>User Profiles</h2>
    <div id="profilesList">Loading...</div>
    <div style="display:flex;gap:8px;margin-top:8px">
      <input type="text" id="newProfName" placeholder="New profile name" style="margin:0;flex:1">
      <button onclick="addProfile()">Add</button>
    </div>
  </div>
  <div class="card">
    <h2>Saved Wi-Fi Networks (up to 5)</h2>
    <div id="wifiList">Loading...</div>
    <label>Add / Update SSID</label>
    <input type="text" id="ssid" placeholder="Your Wi-Fi network">
    <label>Password</label>
    <input type="password" id="pass" placeholder="Wi-Fi password">
    <button onclick="saveWifi()">Add / Update Wi-Fi</button>
  </div>
</section>

<section id="tab-system" class="panel">
  <div class="card">
    <h2>Device Info</h2>
    <div class="kv" id="sysInfo">Loading...</div>
  </div>
  <div class="card">
    <h2>Firmware Update (Dual-Slot OTA)</h2>
    <label>Local Push: upload firmware .bin</label>
    <input type="file" id="otaFile" accept=".bin">
    <div class="actions">
      <button onclick="pushOta()">Flash Local .bin</button>
      <button class="secondary" onclick="pullOta()">Check Online Update</button>
    </div>
  </div>
</section>

<div id="log">Ready.</div>

<script>
const log = (m) => { document.getElementById('log').textContent = m; };
const esc = (s) => String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const fmtBytes = (b) => {
  if (b < 1024) return b + ' B';
  if (b < 1048576) return (b / 1024).toFixed(1) + ' KB';
  if (b < 1073741824) return (b / 1048576).toFixed(1) + ' MB';
  return (b / 1073741824).toFixed(2) + ' GB';
};

let curDir = '/books';

function switchTab(name) {
  document.querySelectorAll('.tab').forEach(b => b.classList.toggle('active', b.dataset.tab === name));
  document.querySelectorAll('.panel').forEach(p => p.classList.toggle('active', p.id === 'tab-' + name));
  history.replaceState(null, '', '#' + name);
  if (name === 'files') openDir(curDir);
}

async function refresh() {
  const info = await (await fetch('/api/info')).json();
  document.getElementById('info').textContent =
    `FW ${info.firmware_version} (${info.ota_slot}) · ${info.board} · HostApi v${info.host_api} · SD: ${info.sd_mounted ? 'OK' : 'None'} · Battery: ${info.battery_percent}%`;
  document.getElementById('sysInfo').innerHTML =
    `<div class="k">Firmware</div><div>${esc(info.firmware_version)} (slot: ${esc(info.ota_slot)})</div>` +
    `<div class="k">Board / Arch</div><div>${esc(info.board)} (${esc(info.arch)})</div>` +
    `<div class="k">HostApi</div><div>v${info.host_api}</div>` +
    `<div class="k">Wi-Fi</div><div>${esc(info.wifi_mode.toUpperCase())} · ${esc(info.ip)}</div>` +
    `<div class="k">microSD</div><div>${info.sd_mounted ? 'Mounted' : 'Not mounted'}</div>` +
    `<div class="k">Battery</div><div>${info.battery_percent}%</div>`;

  const apps = await (await fetch('/api/apps')).json();
  const el = document.getElementById('apps');
  if (!apps.length) { el.textContent = 'No apps installed yet.'; }
  else {
    el.innerHTML = apps.map(a =>
      `<div class="row"><div><b>${esc(a.name)}</b> <small>${esc(a.version)} (${esc(a.id)})</small></div>` +
      `<div class="actions">` +
      (a.has_settings ? `<button class="ghost sm" onclick="openAppSettings('${encodeURIComponent(a.id)}','${esc(a.name)}')">Settings</button>` : '') +
      `<button class="danger sm" onclick="delApp('${encodeURIComponent(a.id)}')">Remove</button></div></div>`
    ).join('');
  }
  const st = await (await fetch('/api/settings')).json();
  document.getElementById('setFontSz').value = String(st.font_size_preset);
  document.getElementById('setTimeout').value = String(st.sleep_timeout_sec);
  document.getElementById('setWallpaper').value = String(st.sleep_wallpaper);
  if (typeof st.use_24h_clock === 'boolean') {
    document.getElementById('setClk24h').value = st.use_24h_clock ? '1' : '0';
  }
  if (typeof st.launcher_mode === 'number') {
    document.getElementById('setLauncherMode').value = String(st.launcher_mode);
  }
  const wlist = document.getElementById('wifiList');
  if (wlist) {
    const ssids = Array.isArray(st.saved_wifi) ? st.saved_wifi : (st.wifi_ssid ? [st.wifi_ssid] : []);
    if (!ssids.length) {
      wlist.innerHTML = '<div class="row"><div style="color:#666">No saved Wi-Fi networks.</div></div>';
    } else {
      wlist.innerHTML = ssids.map(s =>
        `<div class="row"><div><b>${esc(s)}</b></div>` +
        `<button class="danger sm" onclick="delWifi('${encodeURIComponent(s)}')">Forget</button></div>`
      ).join('');
    }
  }

  try {
    const pr = await (await fetch('/api/profiles')).json();
    const pel = document.getElementById('profilesList');
    pel.innerHTML = pr.profiles.map(p =>
      `<div class="row"><div><b>${esc(p.name)}</b> ${p.active ? '<small>(Active)</small>' : ''}</div>` +
      `<div style="display:flex;gap:6px">` +
      (p.active ? '' : `<button class="sm" onclick="profileAct('switch',${p.id})">Switch</button>`) +
      `<button class="ghost sm" onclick="renameProfile(${p.id},'${esc(p.name)}')">Rename</button>` +
      (p.id > 0 ? `<button class="danger sm" onclick="deleteProfile(${p.id},'${esc(p.name)}')">Delete</button>` : '') +
      `</div></div>`
    ).join('');
  } catch (_) {}
}

function joinPath(dir, name) {
  return (dir === '/' ? '' : dir) + '/' + name;
}

function renderCrumbs(path) {
  const parts = path.split('/').filter(Boolean);
  let html = `<a href="#files" onclick="openDir('/');return false">SD</a>`;
  let acc = '';
  for (const part of parts) {
    acc += '/' + part;
    const p = acc;
    html += ` <span>/</span> <a href="#files" onclick="openDir(decodeURIComponent('${encodeURIComponent(p)}'));return false">${esc(part)}</a>`;
  }
  document.getElementById('fsCrumbs').innerHTML = html;
}

async function openDir(path) {
  try {
    curDir = path || '/';
    renderCrumbs(curDir);
    const upInp = document.getElementById('fsUploadInput');
    if (upInp) {
      const isWpDir = (curDir === '/wallpapers' || curDir.startsWith('/wallpapers/'));
      upInp.accept = isWpDir ? 'image/jpeg,image/png,image/bmp,image/gif,image/webp,.jpg,.jpeg,.png,.bmp,.gif,.webp' : '';
    }
    const res = await fetch('/api/fs?path=' + encodeURIComponent(curDir));
    if (!res.ok) throw new Error(await res.text());
    const data = await res.json();
    const listEl = document.getElementById('fsList');
    if (!data.exists) {
      listEl.innerHTML = `<div class="row"><div>Folder <code>${esc(curDir)}</code> does not exist yet. Click <b>+ New Folder</b> or <b>Upload Here</b> to create it.</div></div>`;
    } else if (!data.entries.length) {
      listEl.innerHTML = `<div class="row"><div style="color:#666">This folder is empty.</div></div>`;
    } else {
      listEl.innerHTML = data.entries.map(e => {
        const full = joinPath(curDir, e.name);
        const enc = encodeURIComponent(full);
        if (e.is_dir) {
          return `<div class="row">` +
            `<div class="fname dir" onclick="openDir(decodeURIComponent('${enc}'))">📁 ${esc(e.name)}/</div>` +
            `<div class="actions">` +
              `<button class="ghost sm" onclick="fsMove(decodeURIComponent('${enc}'))">Move</button>` +
              `<button class="danger sm" onclick="fsDelete(decodeURIComponent('${enc}'), true)">Delete</button>` +
            `</div></div>`;
        }
        return `<div class="row">` +
          `<div class="fname">📄 ${esc(e.name)}</div>` +
          `<span class="fsize">${fmtBytes(e.size)}</span>` +
          `<div class="actions">` +
            `<button class="ghost sm" onclick="fsDownload(decodeURIComponent('${enc}'))">DL</button>` +
            `<button class="ghost sm" onclick="fsMove(decodeURIComponent('${enc}'))">Move</button>` +
            `<button class="danger sm" onclick="fsDelete(decodeURIComponent('${enc}'), false)">Delete</button>` +
          `</div></div>`;
      }).join('');
    }
    if (data.total_bytes > 0) {
      document.getElementById('fsStorage').textContent =
        `microSD: ${fmtBytes(data.used_bytes)} used / ${fmtBytes(data.total_bytes)} total`;
    } else {
      document.getElementById('fsStorage').textContent = '';
    }
  } catch (e) { log('Files Error: ' + e.message); }
}

function goUpDir() {
  if (curDir === '/') return;
  const idx = curDir.lastIndexOf('/');
  openDir(idx <= 0 ? '/' : curDir.slice(0, idx));
}

async function fsMkdir() {
  const name = prompt('New folder name inside ' + curDir + ':');
  if (!name || !name.trim()) return;
  const clean = name.trim().replace(/^\/+|\/+$/g, '');
  if (!clean) return;
  const full = joinPath(curDir, clean);
  try {
    const res = await fetch('/api/fs/mkdir', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ path: full })
    });
    const txt = await res.text();
    if (!res.ok) throw new Error(txt);
    log('Created folder ' + full);
    await openDir(curDir);
  } catch (e) { log('Mkdir Error: ' + e.message); }
}

async function resizeWallpaperForSticky(file) {
  const bmp = await createImageBitmap(file);
  const tw = 480, th = 800;
  const c = document.createElement('canvas');
  c.width = tw; c.height = th;
  const ctx = c.getContext('2d');
  ctx.fillStyle = '#fff';
  ctx.fillRect(0, 0, tw, th);
  const scale = Math.max(tw / bmp.width, th / bmp.height);
  const dw = bmp.width * scale, dh = bmp.height * scale;
  ctx.drawImage(bmp, (tw - dw) / 2, (th - dh) / 2, dw, dh);
  bmp.close();
  const blob = await new Promise(res => c.toBlob(res, 'image/jpeg', 0.9));
  const base = file.name.replace(/\.[^.]+$/, '');
  return { blob, name: base + '.jpg' };
}

async function fsUploadFiles(fileList) {
  if (!fileList || !fileList.length) return;
  const files = Array.from(fileList);
  try {
    for (let i = 0; i < files.length; ++i) {
      let f = files[i];
      let uploadName = f.name;
      const isWpDir = (curDir === '/wallpapers' || curDir.startsWith('/wallpapers/'));
      if (isWpDir) {
        if (!/\.(jpe?g|png|bmp|gif|webp)$/i.test(f.name)) {
          log(`Skipped ${f.name}: /wallpapers only accepts image files (.jpg, .png, .bmp, .gif, .webp).`);
          continue;
        }
        log(`Resizing wallpaper ${f.name} to 480x800...`);
        const resized = await resizeWallpaperForSticky(f);
        f = resized.blob;
        uploadName = resized.name;
      }
      const dest = joinPath(curDir, uploadName);
      log(`Uploading (${i + 1}/${files.length}): ${dest} (${Math.round(f.size / 1024)} KB)...`);
      const fd = new FormData();
      fd.append('file', f, uploadName);
      const res = await fetch('/api/upload?path=' + encodeURIComponent(dest), { method: 'POST', body: fd });
      if (!res.ok) throw new Error(await res.text());
    }
    log(`Uploaded ${files.length} file(s) to ${curDir}.`);
    document.getElementById('fsUploadInput').value = '';
    await openDir(curDir);
    if (curDir.startsWith('/apps')) await refresh();
  } catch (e) { log('Upload Error: ' + e.message); }
}

async function fsMove(fromPath) {
  const toPath = prompt('Move or rename to full path:', fromPath);
  if (!toPath || toPath.trim() === fromPath) return;
  try {
    const res = await fetch('/api/fs/move', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ from: fromPath, to: toPath.trim() })
    });
    const txt = await res.text();
    if (!res.ok) throw new Error(txt);
    log(`Moved ${fromPath} -> ${toPath.trim()}`);
    await openDir(curDir);
    if (fromPath.startsWith('/apps') || toPath.trim().startsWith('/apps')) await refresh();
  } catch (e) { log('Move Error: ' + e.message); }
}

async function fsDelete(path, isDir) {
  const label = isDir ? `folder "${path}" and ALL its contents` : `file "${path}"`;
  if (!confirm(`Delete ${label}?`)) return;
  try {
    const res = await fetch('/api/fs?path=' + encodeURIComponent(path), { method: 'DELETE' });
    const txt = await res.text();
    if (!res.ok) throw new Error(txt);
    log('Deleted ' + path);
    await openDir(curDir);
    if (path.startsWith('/apps')) await refresh();
  } catch (e) { log('Delete Error: ' + e.message); }
}

function fsDownload(path) {
  window.location.href = '/api/fs/download?path=' + encodeURIComponent(path);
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

let activeAppSettingsId = '';
let activeAppSettingsSchema = [];

function closeAppSettings() {
  activeAppSettingsId = '';
  activeAppSettingsSchema = [];
  document.getElementById('appSettingsCard').style.display = 'none';
}

async function openAppSettings(encId, appName) {
  const id = decodeURIComponent(encId);
  try {
    const res = await fetch('/api/app-settings?id=' + encodeURIComponent(id));
    if (!res.ok) throw new Error(await res.text());
    const data = await res.json();
    activeAppSettingsId = id;
    activeAppSettingsSchema = data.schema || [];
    document.getElementById('appSetTitle').textContent = (appName || id) + ' Settings';
    document.getElementById('appSetProfile').textContent = 'Saving for active profile: ' + (data.profile || 'Default');
    const vals = data.values || {};
    const setPw = data.set_passwords || {};
    document.getElementById('appSetFields').innerHTML = activeAppSettingsSchema.map(f => {
      const fid = 'appset_' + f.key;
      const v = vals[f.key] != null ? String(vals[f.key]) : '';
      if (f.type === 'select' && Array.isArray(f.options)) {
        const opts = f.options.map(o => `<option value="${esc(o)}"${o === v ? ' selected' : ''}>${esc(o)}</option>`).join('');
        return `<label>${esc(f.label || f.key)}</label><select id="${esc(fid)}">${opts}</select>`;
      }
      if (f.type === 'checkbox') {
        const chk = (v === '1' || v === 'true') ? ' checked' : '';
        return `<label style="display:flex;align-items:center;gap:8px;margin-bottom:10px"><input type="checkbox" id="${esc(fid)}" style="width:auto;margin:0"${chk}> ${esc(f.label || f.key)}</label>`;
      }
      const itype = (f.type === 'password' || f.type === 'number') ? f.type : 'text';
      const ph = (f.type === 'password' && setPw[f.key]) ? 'Saved (leave blank to keep)' : (f.placeholder || '');
      return `<label>${esc(f.label || f.key)}</label><input type="${itype}" id="${esc(fid)}" value="${f.type === 'password' ? '' : esc(v)}" placeholder="${esc(ph)}">`;
    }).join('');
    document.getElementById('appSettingsCard').style.display = 'block';
  } catch (e) { log('App Settings Error: ' + e.message); }
}

async function saveAppSettings() {
  if (!activeAppSettingsId) return;
  try {
    const body = {};
    for (const f of activeAppSettingsSchema) {
      const el = document.getElementById('appset_' + f.key);
      if (!el) continue;
      if (f.type === 'checkbox') body[f.key] = el.checked ? '1' : '0';
      else body[f.key] = el.value.trim();
    }
    const res = await fetch('/api/app-settings?id=' + encodeURIComponent(activeAppSettingsId), {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    });
    log(await res.text());
  } catch (e) { log('Error: ' + e.message); }
}

async function delApp(encId) {
  const id = decodeURIComponent(encId);
  if (!confirm(`Remove app ${id}?`)) return;
  log(`Removing ${id}...`);
  await fetch('/api/apps?id=' + encodeURIComponent(id), { method: 'DELETE' });
  log(`Removed ${id}.`);
  await refresh();
}

async function saveSettings() {
  try {
    const body = {
      font_size_preset: Number(document.getElementById('setFontSz').value),
      sleep_timeout_sec: Number(document.getElementById('setTimeout').value),
      sleep_wallpaper: Number(document.getElementById('setWallpaper').value),
      use_24h_clock: document.getElementById('setClk24h').value === '1',
      launcher_mode: Number(document.getElementById('setLauncherMode').value)
    };
    const res = await fetch('/api/settings', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    });
    log(await res.text());
  } catch (e) { log('Error: ' + e.message); }
}

async function syncBrowserTime() {
  try {
    const utc_epoch = Math.floor(Date.now() / 1000);
    const tz_offset_min = -new Date().getTimezoneOffset();
    const res = await fetch('/api/time', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ utc_epoch, tz_offset_min })
    });
    log(await res.text());
  } catch (e) { log('Error: ' + e.message); }
}

async function profileAct(action, id, name) {
  try {
    const res = await fetch('/api/profiles', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ action, id, name })
    });
    log(await res.text());
    await refresh();
  } catch (e) { log('Error: ' + e.message); }
}
async function addProfile() {
  const inp = document.getElementById('newProfName');
  const name = inp.value.trim();
  if (!name) return;
  inp.value = '';
  await profileAct('create', 0, name);
}
async function renameProfile(id, cur) {
  const n = prompt('New profile name:', cur);
  if (n && n.trim()) await profileAct('rename', id, n.trim());
}
async function deleteProfile(id, name) {
  if (!confirm(`Delete profile ${name}?`)) return;
  await profileAct('delete', id, '');
}

async function saveWifi() {
  const ssid = document.getElementById('ssid').value.trim();
  const pass = document.getElementById('pass').value;
  if (!ssid) return log('Enter an SSID first.');
  const res = await fetch('/api/wifi', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ ssid, pass })
  });
  log(await res.text());
  document.getElementById('ssid').value = '';
  document.getElementById('pass').value = '';
  await refresh();
}
async function delWifi(encSsid) {
  const ssid = decodeURIComponent(encSsid);
  if (!confirm(`Forget saved Wi-Fi "${ssid}"?`)) return;
  const res = await fetch('/api/wifi?ssid=' + encodeURIComponent(ssid), { method: 'DELETE' });
  log(await res.text());
  await refresh();
}

async function pushOta() {
  try {
    const f = document.getElementById('otaFile').files[0];
    if (!f) return log('Select a firmware .bin file first.');
    log(`Uploading ${f.name} (${fmtBytes(f.size)}) to inactive OTA slot...`);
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

const initHash = location.hash.replace('#', '');
if (['apps','files','settings','system'].includes(initHash)) switchTab(initHash);
let wasOnline = false;
function setConnState(online) {
  const b = document.getElementById('connBadge');
  if (!b) return;
  b.className = 'badge ' + (online ? 'on' : 'off');
  b.innerHTML = online
    ? '<span class="dot"></span>Connected'
    : '<span class="dot"></span>Disconnected';
  if (online && !wasOnline) {
    wasOnline = true;
    refresh().catch(() => {});
  } else if (!online && wasOnline) {
    wasOnline = false;
    log('Sticky disconnected (Connect Mode closed or unreachable).');
  }
}

async function pollConnection() {
  if (document.visibilityState !== 'visible') return;
  const ctrl = new AbortController();
  const tid = setTimeout(() => ctrl.abort(), 2500);
  try {
    const res = await fetch('/api/info', { signal: ctrl.signal, cache: 'no-store' });
    setConnState(res.ok);
  } catch (_) {
    setConnState(false);
  } finally {
    clearTimeout(tid);
  }
}

refresh().then(() => setConnState(true)).catch(() => setConnState(false));
setInterval(pollConnection, 4000);
document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') pollConnection(); });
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

  const bool land = (w > h);
  const int16_t fh = land ? 40 : 72;
  const int16_t footerY = h - fh;

  board.clearBuffer();

  // Header
  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print("Connect Mode (Wi-Fi)");

  gfx.setTextColor(kColorBlack);
  int16_t y = land ? 78 : 68;
  char buf[96];

  auto line = [&](const char* txt, uint8_t sz = 2) {
    gfx.setTextSize(sz);
    gfx.setCursor(20, y);
    gfx.print(txt);
    y += (sz * 8) + (land ? 16 : 10);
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

  // QR Code block (right column in landscape, centered below in portrait)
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

    const int16_t qrBox = land ? 228 : 240;
    const int16_t qrX   = land ? static_cast<int16_t>(w - qrBox - 44) : static_cast<int16_t>((w - qrBox) / 2);
    const int16_t qrY   = land ? static_cast<int16_t>(52 + ((footerY - 52) - (qrBox + 36)) / 2)
                               : static_cast<int16_t>(y + 6);
    gfx.drawRect(qrX - 4, qrY - 4, qrBox + 8, qrBox + 8, kColorBlack);
    QrRenderer::draw(gfx, qrX, qrY, qrBox, qrPayload, kColorBlack, kColorWhite);

    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.setTextSize(2);
    gfx.getTextBounds(qrLabel, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(qrX + (qrBox - static_cast<int16_t>(tw)) / 2, qrY + qrBox + 12);
    gfx.print(qrLabel);
  }

  if (statusLine != nullptr && statusLine[0] != '\0') {
    const int16_t bannerW = land ? static_cast<int16_t>(w - 228 - 84) : static_cast<int16_t>(w - 32);
    const int16_t bannerY = footerY - 50;
    gfx.fillRect(16, bannerY, bannerW, 40, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(26, bannerY + 12);
    gfx.print(statusLine);
    gfx.setTextColor(kColorBlack);
  }

  // Footer
  gfx.fillRect(0, footerY - 2, w, fh + 2, kColorWhite);
  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextSize(2);
  if (land) {
    char fline[112];
    std::snprintf(fline, sizeof(fline), "%s  |  OK / Swipe R: exit",
                  isApMode ? "UP/DN: toggle QR" : "http://pocket-buddy.local");
    gfx.setCursor(16, footerY + 12);
    gfx.print(fline);
  } else {
    gfx.setCursor(16, footerY + 12);
    gfx.print(isApMode ? "UP/DN: toggle Wi-Fi / URL QR" : "http://pocket-buddy.local");
    gfx.setCursor(16, footerY + 38);
    gfx.print("OK / Hold UP: exit & stop Wi-Fi");
  }
}

}  // namespace

void ConnectMode::run(BoardHal& board, SystemSettings& settings, AppRegistry& registry) {
  if (!board.isSdMounted()) {
    board.mountSd();
  }
  if (board.isSdMounted()) {
    board.prepareSdSpi();
    if (!SD.exists("/wallpapers")) {
      SD.mkdir("/wallpapers");
    }
  }

  bool   isApMode  = true;
  bool   showUrlQr = false;
  char   ssid[40]  = {};
  String ipStr;

  if (settings.saved_wifi_count > 0) {
    drawConnectScreen(board, false, true,
                      (settings.saved_wifi_count > 1) ? "Saved Wi-Fi" : settings.wifi_ssid,
                      nullptr, "connecting...", "Joining Wi-Fi...");
    board.refresh(true);

    if (SettingsStore::connectBestSavedWifi(settings, kStaTimeoutMs, ssid, sizeof(ssid))) {
      isApMode  = false;
      showUrlQr = true;
      ipStr = WiFi.localIP().toString();
      SettingsStore::syncTimeViaNtp(board, settings, 4000);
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

  // --- microSD File Explorer API (/api/fs*) ---

  server.on("/api/fs", HTTP_GET, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    String dirPath = normalizeSdPath(server.hasArg("path") ? server.arg("path") : "/");
    if (!isSafeSdPath(dirPath, true)) {
      server.send(400, "text/plain", "Invalid path");
      return;
    }

    board.prepareSdSpi();
    JsonDocument doc;
    doc["path"]        = dirPath;
    doc["total_bytes"] = SD.totalBytes();
    doc["used_bytes"]  = SD.usedBytes();

    File dir = SD.open(dirPath);
    if (!dir || !dir.isDirectory()) {
      if (dir) dir.close();
      doc["exists"] = false;
      doc["entries"].to<JsonArray>();
      String out;
      serializeJson(doc, out);
      server.send(200, "application/json", out);
      return;
    }

    doc["exists"] = true;
    std::vector<FsListItem> items;
    while (items.size() < kMaxFsEntries) {
      File f = dir.openNextFile();
      if (!f) break;
      const char* rawName = f.name();
      const char* slash   = rawName ? std::strrchr(rawName, '/') : nullptr;
      const char* base    = slash ? (slash + 1) : rawName;
      const bool  isDir   = f.isDirectory();
      const uint32_t sz   = static_cast<uint32_t>(f.size());
      f.close();
      if (base == nullptr || base[0] == '\0' || base[0] == '.') continue;
      items.push_back(FsListItem{String(base), sz, isDir});
    }
    dir.close();

    std::sort(items.begin(), items.end(), [](const FsListItem& a, const FsListItem& b) {
      if (a.is_dir != b.is_dir) return a.is_dir;
      return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });

    JsonArray arr = doc["entries"].to<JsonArray>();
    for (const auto& it : items) {
      JsonObject obj = arr.add<JsonObject>();
      obj["name"]   = it.name;
      obj["is_dir"] = it.is_dir;
      obj["size"]   = it.size;
    }

    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/fs/mkdir", HTTP_POST, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }
    const String dirPath = normalizeSdPath(doc["path"] | "");
    if (!isSafeSdPath(dirPath, false)) {
      server.send(400, "text/plain", "Invalid folder path");
      return;
    }
    if (!ensureDirRecursive(board, dirPath)) {
      server.send(500, "text/plain", "Failed to create folder");
      return;
    }
    std::snprintf(lastStatus, sizeof(lastStatus), "Mkdir: %.36s", dirPath.c_str());
    needsUiUpdate = true;
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/fs/move", HTTP_POST, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }
    const String fromPath = normalizeSdPath(doc["from"] | "");
    const String toPath   = normalizeSdPath(doc["to"] | "");
    if (!isSafeSdPath(fromPath, false) || !isSafeSdPath(toPath, false)) {
      server.send(400, "text/plain", "Invalid source or destination path");
      return;
    }
    if (fromPath == toPath) {
      server.send(200, "text/plain", "Unchanged");
      return;
    }
    if (toPath.startsWith(fromPath + "/")) {
      server.send(400, "text/plain", "Cannot move a folder inside itself");
      return;
    }

    board.prepareSdSpi();
    if (!SD.exists(fromPath)) {
      server.send(404, "text/plain", "Source not found");
      return;
    }
    if (SD.exists(toPath)) {
      server.send(409, "text/plain", "Destination already exists");
      return;
    }

    ensureParentDirs(board, toPath);
    board.prepareSdSpi();
    if (!SD.rename(fromPath, toPath)) {
      server.send(500, "text/plain", "Move/rename failed");
      return;
    }
    if (fromPath.startsWith("/apps") || toPath.startsWith("/apps")) {
      registry.scan(board);
    }
    std::snprintf(lastStatus, sizeof(lastStatus), "Moved -> %.34s", toPath.c_str());
    needsUiUpdate = true;
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/fs", HTTP_DELETE, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    const String target = normalizeSdPath(server.arg("path"));
    if (!isSafeSdPath(target, false)) {
      server.send(400, "text/plain", "Invalid path");
      return;
    }
    board.prepareSdSpi();
    if (!SD.exists(target)) {
      server.send(404, "text/plain", "Not found");
      return;
    }

    File f = SD.open(target);
    const bool isDir = f && f.isDirectory();
    if (f) f.close();

    bool ok = false;
    if (isDir) {
      ok = AppInstaller::removeRecursive(board, target.c_str());
    } else {
      board.prepareSdSpi();
      ok = SD.remove(target);
    }
    if (!ok) {
      server.send(500, "text/plain", "Delete failed");
      return;
    }
    if (target.startsWith("/apps")) {
      registry.scan(board);
    }
    std::snprintf(lastStatus, sizeof(lastStatus), "Deleted: %.34s", target.c_str());
    needsUiUpdate = true;
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/fs/download", HTTP_GET, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    const String target = normalizeSdPath(server.arg("path"));
    if (!isSafeSdPath(target, false)) {
      server.send(400, "text/plain", "Invalid path");
      return;
    }
    board.prepareSdSpi();
    File f = SD.open(target, FILE_READ);
    if (!f || f.isDirectory()) {
      if (f) f.close();
      server.send(404, "text/plain", "File not found");
      return;
    }
    const int slash = target.lastIndexOf('/');
    const String fname = (slash >= 0) ? target.substring(slash + 1) : target;
    server.sendHeader("Content-Disposition", "attachment; filename=\"" + fname + "\"");
    server.streamFile(f, "application/octet-stream");
    f.close();
  });

  // --- Base OS Settings API ---

  server.on("/api/settings", HTTP_GET, [&]() {
    JsonDocument doc;
    doc["font_size_preset"]  = settings.font_size_preset;
    doc["sleep_timeout_sec"] = settings.sleep_timeout_sec;
    doc["sleep_wallpaper"]   = static_cast<uint8_t>(settings.sleep_wallpaper);
    doc["sleep_wallpaper_file"] = settings.sleep_wallpaper_file;
    doc["tz_offset_min"]     = settings.tz_offset_min;
    doc["use_24h_clock"]     = settings.use_24h_clock;
    doc["launcher_mode"]     = static_cast<uint8_t>(settings.launcher_mode);
    doc["wifi_ssid"]         = settings.wifi_ssid;
    doc["wifi_configured"]   = (settings.saved_wifi_count > 0);
    JsonArray warr           = doc["saved_wifi"].to<JsonArray>();
    for (uint8_t i = 0; i < settings.saved_wifi_count; ++i) {
      warr.add(settings.saved_wifi[i].ssid);
    }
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
      if (v >= 0 && v <= 4) settings.sleep_wallpaper = static_cast<SleepWallpaperStyle>(v);
    }
    if (doc["sleep_wallpaper_file"].is<const char*>()) {
      const char* wf = doc["sleep_wallpaper_file"].as<const char*>();
      std::strncpy(settings.sleep_wallpaper_file, wf ? wf : "", sizeof(settings.sleep_wallpaper_file) - 1);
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
    std::snprintf(lastStatus, sizeof(lastStatus), "Settings saved");
    needsUiUpdate = true;
    server.send(200, "text/plain", "Settings saved!");
  });

  server.on("/api/time", HTTP_POST, [&]() {
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }
    if (!doc["utc_epoch"].is<long long>()) {
      server.send(400, "text/plain", "Missing utc_epoch");
      return;
    }
    const time_t utc = static_cast<time_t>(doc["utc_epoch"].as<long long>());
    if (doc["tz_offset_min"].is<int>()) {
      const int tz = doc["tz_offset_min"].as<int>();
      if (tz >= -720 && tz <= 840) {
        settings.tz_offset_min = static_cast<int16_t>(tz);
        SettingsStore::save(settings);
      }
    }
    board.writeRtcUtc(utc);
    char dt[32];
    SettingsStore::formatLocalDateTime(settings, dt, sizeof(dt));
    std::snprintf(lastStatus, sizeof(lastStatus), "Clock: %s", dt);
    needsUiUpdate = true;
    server.send(200, "text/plain", String("Clock synced: ") + dt);
  });

  // --- Generic App Settings Schema Loader & API ---

  auto loadAppSchema = [&](const String& appId, JsonDocument& schemaDoc, String& outFile) -> bool {
    outFile = "settings.txt";
    if (board.isSdMounted()) {
      const String mfPath = "/apps/" + appId + "/manifest.json";
      board.prepareSdSpi();
      if (File mf = SD.open(mfPath, FILE_READ)) {
        JsonDocument mdoc;
        if (!deserializeJson(mdoc, mf)) {
          if (mdoc["settings_file"].is<const char*>()) {
            const char* sf = mdoc["settings_file"].as<const char*>();
            if (sf != nullptr && sf[0] != '\0' && std::strchr(sf, '/') == nullptr) {
              outFile = sf;
            }
          }
          if (mdoc["settings_schema"].is<JsonArray>() &&
              mdoc["settings_schema"].as<JsonArray>().size() > 0) {
            schemaDoc.set(mdoc["settings_schema"]);
            mf.close();
            return true;
          }
        }
        mf.close();
      }
    }
    // Built-in fallback schema for com.pocketbuddy.reader (works before .pba manifest update).
    if (appId == "com.pocketbuddy.reader") {
      outFile = "sync.txt";
      static constexpr const char* kReaderSchemaJson =
          R"([{"key":"opds_url","label":"OPDS Catalog URL","type":"text","placeholder":"http://192.168.1.x:3000/api/v1/opds"},)"
          R"({"key":"opds_user","label":"OPDS Username","type":"text","placeholder":"OPDS username"},)"
          R"({"key":"opds_pass","label":"OPDS Password","type":"password","placeholder":"OPDS password"},)"
          R"({"key":"kosync_url","label":"KOSync Base URL","type":"text","placeholder":"http://192.168.1.x:3000/api/v1/koreader"},)"
          R"({"key":"kosync_user","label":"KOSync Username","type":"text","placeholder":"KOSync username"},)"
          R"({"key":"kosync_pass","label":"KOSync Password","type":"password","placeholder":"KOSync password"}])";
      return deserializeJson(schemaDoc, kReaderSchemaJson) == DeserializationError::Ok;
    }
    return false;
  };

  // --- Apps API ---

  server.on("/api/apps", HTTP_GET, [&]() {
    registry.scan(board);
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (size_t i = 0; i < registry.count(); ++i) {
      const AppEntry& a = registry.at(i);
      JsonDocument sdoc;
      String sf;
      JsonObject obj      = arr.add<JsonObject>();
      obj["id"]           = a.id;
      obj["name"]         = a.name;
      obj["version"]      = a.version;
      obj["compatible"]   = a.compatible;
      obj["has_settings"] = loadAppSchema(String(a.id), sdoc, sf);
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/app-settings", HTTP_GET, [&]() {
    const String id = server.arg("id");
    if (id.isEmpty() || id.indexOf('/') >= 0 || id.indexOf("..") >= 0) {
      server.send(400, "text/plain", "Invalid app id");
      return;
    }
    JsonDocument schemaDoc;
    String settingsFile;
    if (!loadAppSchema(id, schemaDoc, settingsFile)) {
      server.send(404, "text/plain", "App has no configurable settings");
      return;
    }

    char rawPath[128];
    std::snprintf(rawPath, sizeof(rawPath), "/data/%s/%s", id.c_str(), settingsFile.c_str());
    char mappedPath[160];
    ProfileStore::mapAppDataPath(settings.active_profile_id, rawPath, mappedPath, sizeof(mappedPath));

    JsonDocument outDoc;
    outDoc["id"] = id;
    char profName[24];
    ProfileStore::activeProfileName(settings.active_profile_id, profName, sizeof(profName));
    outDoc["profile"] = profName;
    outDoc["schema"]  = schemaDoc.as<JsonArray>();
    JsonObject vals   = outDoc["values"].to<JsonObject>();
    JsonObject setPw  = outDoc["set_passwords"].to<JsonObject>();

    auto isPasswordKey = [&](const String& key) -> bool {
      for (JsonObject f : schemaDoc.as<JsonArray>()) {
        if (key == (f["key"] | "") && String(f["type"] | "") == "password") {
          return true;
        }
      }
      return false;
    };

    if (board.isSdMounted()) {
      board.prepareSdSpi();
      if (File f = SD.open(mappedPath, FILE_READ)) {
        while (f.available()) {
          String line = f.readStringUntil('\n');
          line.trim();
          const int eq = line.indexOf('=');
          if (eq <= 0) continue;
          const String k = line.substring(0, eq);
          const String v = line.substring(eq + 1);
          if (isPasswordKey(k)) {
            if (!v.isEmpty()) setPw[k] = true;
          } else {
            vals[k] = v;
          }
        }
        f.close();
      }
    }

    String out;
    serializeJson(outDoc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/app-settings", HTTP_POST, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    const String id = server.arg("id");
    if (id.isEmpty() || id.indexOf('/') >= 0 || id.indexOf("..") >= 0) {
      server.send(400, "text/plain", "Invalid app id");
      return;
    }
    JsonDocument schemaDoc;
    String settingsFile;
    if (!loadAppSchema(id, schemaDoc, settingsFile)) {
      server.send(404, "text/plain", "App has no configurable settings");
      return;
    }
    JsonDocument bodyDoc;
    if (deserializeJson(bodyDoc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }

    char rawPath[128];
    std::snprintf(rawPath, sizeof(rawPath), "/data/%s/%s", id.c_str(), settingsFile.c_str());
    char mappedPath[160];
    ProfileStore::mapAppDataPath(settings.active_profile_id, rawPath, mappedPath, sizeof(mappedPath));

    // Read existing key=values so blank password fields preserve saved secrets.
    JsonDocument existingDoc;
    board.prepareSdSpi();
    if (File rf = SD.open(mappedPath, FILE_READ)) {
      while (rf.available()) {
        String line = rf.readStringUntil('\n');
        line.trim();
        const int eq = line.indexOf('=');
        if (eq <= 0) continue;
        existingDoc[line.substring(0, eq)] = line.substring(eq + 1);
      }
      rf.close();
    }

    ensureParentDirs(board, mappedPath);
    board.prepareSdSpi();
    if (SD.exists(mappedPath)) SD.remove(mappedPath);
    File wf = SD.open(mappedPath, FILE_WRITE);
    if (!wf) {
      server.send(500, "text/plain", "Failed to save app settings");
      return;
    }

    for (JsonObject f : schemaDoc.as<JsonArray>()) {
      const char* key = f["key"] | "";
      if (key[0] == '\0') continue;
      const bool isPw = (String(f["type"] | "") == "password");
      String val = bodyDoc[key] | "";
      if (isPw && val.isEmpty()) {
        val = existingDoc[key] | "";
      }
      wf.printf("%s=%s\n", key, val.c_str());
    }
    wf.close();

    std::snprintf(lastStatus, sizeof(lastStatus), "Saved app settings");
    needsUiUpdate = true;
    server.send(200, "text/plain", "App settings saved!");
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
          if (uploadPath.startsWith("/apps")) {
            registry.scan(board);
          }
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
          uploadPath  = normalizeSdPath(server.arg("path"));
          if (board.isSdMounted() && isSafeSdPath(uploadPath, false)) {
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

  // --- Dual-Slot OTA API ---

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

  server.on("/api/ota/pull", HTTP_POST, [&]() {
    if (isApMode || WiFi.status() != WL_CONNECTED) {
      server.send(400, "text/plain", "Online OTA requires Home Wi-Fi (save Wi-Fi in Settings & reconnect).");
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
    if (newSsid[0] != '\0') {
      SettingsStore::upsertSavedWifi(settings, newSsid, newPass);
      SettingsStore::save(settings);
      std::snprintf(lastStatus, sizeof(lastStatus), "Saved Wi-Fi: %.28s", settings.wifi_ssid);
    }
    needsUiUpdate = true;
    server.send(200, "text/plain", "Saved! Re-enter Connect Mode to join.");
  });

  server.on("/api/wifi", HTTP_DELETE, [&]() {
    const String ssid = server.arg("ssid");
    if (ssid.isEmpty()) {
      server.send(400, "text/plain", "Missing ssid");
      return;
    }
    if (!SettingsStore::removeSavedWifi(settings, ssid.c_str())) {
      server.send(404, "text/plain", "Wi-Fi not found");
      return;
    }
    SettingsStore::save(settings);
    std::snprintf(lastStatus, sizeof(lastStatus), "Forgot Wi-Fi: %.24s", ssid.c_str());
    needsUiUpdate = true;
    server.send(200, "text/plain", String("Forgot ") + ssid);
  });

  // --- User Profiles API ---

  server.on("/api/profiles", HTTP_GET, [&]() {
    ProfileRoster roster;
    ProfileStore::loadRoster(roster);
    JsonDocument doc;
    doc["active_id"] = roster.active_id;
    JsonArray arr = doc["profiles"].to<JsonArray>();
    for (size_t i = 0; i < kMaxProfiles; ++i) {
      if (!roster.slots[i].used) continue;
      JsonObject obj = arr.add<JsonObject>();
      obj["id"]     = roster.slots[i].id;
      obj["name"]   = roster.slots[i].name;
      obj["active"] = (roster.slots[i].id == roster.active_id);
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/profiles", HTTP_POST, [&]() {
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }
    const char* action = doc["action"] | "";
    const uint8_t id   = static_cast<uint8_t>(doc["id"] | 0);
    const char* name   = doc["name"] | "";

    if (std::strcmp(action, "switch") == 0) {
      if (!ProfileStore::switchProfile(id, settings)) {
        server.send(400, "text/plain", "Invalid profile");
        return;
      }
      AppRuntime::syncSettings(settings);
      std::snprintf(lastStatus, sizeof(lastStatus), "Switched profile");
      needsUiUpdate = true;
      server.send(200, "text/plain", "Switched profile!");
    } else if (std::strcmp(action, "create") == 0) {
      uint8_t newId = 0;
      if (!ProfileStore::createProfile(name, newId)) {
        server.send(400, "text/plain", "Max 4 profiles reached");
        return;
      }
      server.send(200, "text/plain", "Profile created!");
    } else if (std::strcmp(action, "rename") == 0) {
      if (!ProfileStore::renameProfile(id, name)) {
        server.send(400, "text/plain", "Rename failed");
        return;
      }
      server.send(200, "text/plain", "Profile renamed!");
    } else if (std::strcmp(action, "delete") == 0) {
      if (!ProfileStore::deleteProfile(id, settings)) {
        server.send(400, "text/plain", "Cannot delete profile");
        return;
      }
      AppRuntime::syncSettings(settings);
      server.send(200, "text/plain", "Profile deleted!");
    } else {
      server.send(400, "text/plain", "Unknown action");
    }
  });

  // --- E-Reader Sync Config (/data/com.pocketbuddy.reader/sync.txt, per active profile) ---
  static constexpr const char* kReaderSyncPath = "/data/com.pocketbuddy.reader/sync.txt";

  server.on("/api/reader-sync", HTTP_GET, [&]() {
    JsonDocument doc;
    doc["opds_url"]    = "";
    doc["opds_user"]   = "";
    doc["kosync_url"]  = "";
    doc["kosync_user"] = "";
    char syncPath[160];
    ProfileStore::mapAppDataPath(settings.active_profile_id, kReaderSyncPath,
                                 syncPath, sizeof(syncPath));
    if (board.isSdMounted()) {
      board.prepareSdSpi();
      File f = SD.open(syncPath, FILE_READ);
      if (f) {
        while (f.available()) {
          String line = f.readStringUntil('\n');
          line.trim();
          const int eq = line.indexOf('=');
          if (eq <= 0) continue;
          const String k = line.substring(0, eq);
          const String v = line.substring(eq + 1);
          if (k == "opds_url")         doc["opds_url"]    = v;
          else if (k == "opds_user")   doc["opds_user"]   = v;
          else if (k == "kosync_url")  doc["kosync_url"]  = v;
          else if (k == "kosync_user") doc["kosync_user"] = v;
        }
        f.close();
      }
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/api/reader-sync", HTTP_POST, [&]() {
    if (!board.isSdMounted()) {
      server.send(503, "text/plain", "microSD not mounted");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "text/plain", "Invalid JSON");
      return;
    }
    char syncPath[160];
    ProfileStore::mapAppDataPath(settings.active_profile_id, kReaderSyncPath,
                                 syncPath, sizeof(syncPath));
    // Preserve existing passwords if the browser left password fields blank.
    String curOpdsPass, curKoPass;
    board.prepareSdSpi();
    if (File rf = SD.open(syncPath, FILE_READ)) {
      while (rf.available()) {
        String line = rf.readStringUntil('\n');
        line.trim();
        if (line.startsWith("opds_pass="))   curOpdsPass = line.substring(10);
        if (line.startsWith("kosync_pass=")) curKoPass   = line.substring(12);
      }
      rf.close();
    }

    const String opdsUrl  = doc["opds_url"]    | "";
    const String opdsUser = doc["opds_user"]   | "";
    const String opdsPass = (doc["opds_pass"].is<const char*>() && std::strlen(doc["opds_pass"].as<const char*>()) > 0)
        ? String(doc["opds_pass"].as<const char*>()) : curOpdsPass;
    const String koUrl    = doc["kosync_url"]  | "";
    const String koUser   = doc["kosync_user"] | "";
    const String koPass   = (doc["kosync_pass"].is<const char*>() && std::strlen(doc["kosync_pass"].as<const char*>()) > 0)
        ? String(doc["kosync_pass"].as<const char*>()) : curKoPass;

    ensureParentDirs(board, syncPath);
    board.prepareSdSpi();
    if (SD.exists(syncPath)) SD.remove(syncPath);
    File wf = SD.open(syncPath, FILE_WRITE);
    if (!wf) {
      server.send(500, "text/plain", "Failed to save sync.txt");
      return;
    }
    wf.printf("opds_url=%s\nopds_user=%s\nopds_pass=%s\nkosync_url=%s\nkosync_user=%s\nkosync_pass=%s\n",
              opdsUrl.c_str(), opdsUser.c_str(), opdsPass.c_str(),
              koUrl.c_str(), koUser.c_str(), koPass.c_str());
    wf.close();
    std::snprintf(lastStatus, sizeof(lastStatus), "Saved E-Reader sync");
    needsUiUpdate = true;
    server.send(200, "text/plain", "E-Reader Sync settings saved!");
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

    if (board.updateAutoRotation()) {
      drawConnectScreen(board, isApMode, showUrlQr, ssid, isApMode ? kApPassword : nullptr,
                        ipStr.c_str(), lastStatus);
      board.refresh(true);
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

    TouchEvent tev{};
    if (board.pollTouch(tev)) {
      if (tev.gesture == TouchGesture::SwipeRight ||
          (tev.gesture == TouchGesture::Tap && tev.y >= static_cast<int16_t>(board.screenHeight()) - 96)) {
        break;
      } else if (isApMode && tev.gesture == TouchGesture::Tap) {
        showUrlQr = !showUrlQr;
        drawConnectScreen(board, isApMode, showUrlQr, ssid, kApPassword,
                          ipStr.c_str(), lastStatus);
        board.refresh(false);
      }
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
