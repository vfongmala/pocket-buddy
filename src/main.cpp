#include <Arduino.h>
#include <WiFi.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <esp_sleep.h>

#include "board_hal.h"
#include "host_api.h"
#include "os/AppInstaller.h"
#include "os/AppRegistry.h"
#include "os/AppRuntime.h"
#include "os/BleService.h"
#include "os/ConnectMode.h"
#include "os/OtaUpdater.h"
#include "os/PowerMenu.h"
#include "os/SerialTransfer.h"
#include "os/SleepScreen.h"
#include "os/SystemSettings.h"
#include "os/TouchKeyboard.h"
#include "os/TtfFontEngine.h"
#include "version.h"

namespace {

using namespace pocketbuddy;

enum class OsScreen : uint8_t {
  Launcher = 0,
  Settings,
  DisplaySettings,
  SleepPowerSettings,
  ClockSettings,
  ProfileSettings,
  ProfileDetail,
  WifiSettings,
  WifiScan,
  WifiSaved,
  AppSettings,
  AppDetail,
  WallpaperSettings,
  WallpaperPreview,
  OptionPicker,
  DeviceInfo,
};

enum class PickerKind : uint8_t {
  LauncherMode = 0,
  DisplaySize,
  FontSize,
  Rotation,
  Timeout,
  WallpaperStyle,
  Timezone,
  ClockFormat,
};

struct RectHitBox {
  int16_t x0 = 0;
  int16_t y0 = 0;
  int16_t x1 = 0;
  int16_t y1 = 0;
  int     id = 0;
};

constexpr uint32_t kActivePollWindowMs = 2000;
constexpr size_t   kMaxHitBoxes        = 24;
constexpr size_t   kMaxWallpapers      = 8;
constexpr size_t   kMaxWifiNetworks    = 8;
constexpr int      kHitPickerPrev      = -201;
constexpr int      kHitPickerNext      = -202;
constexpr int      kHitPickerCancel    = -203;
constexpr int      kHitPickerSave      = -204;
constexpr int      kHitTestBuzzer      = -205;
constexpr int      kHitRefreshInfo     = -206;

struct ScannedWifi {
  char    ssid[33] = {};
  int32_t rssi     = -100;
  bool    is_open  = false;
};

SystemSettings g_settings;
AppRegistry    g_registry;
TtfFontEngine  g_font_engine;
OsScreen       g_screen        = OsScreen::Launcher;
size_t         g_selected_idx  = 0;
uint32_t       g_last_act_ms   = 0;
int            g_last_clk_min  = -1;
char           g_notice[72]    = {};
RectHitBox     g_hit_boxes[kMaxHitBoxes];
size_t         g_hit_box_count = 0;
WallpaperEntry g_wallpapers[kMaxWallpapers];
size_t         g_wallpaper_count = 0;
ScannedWifi    g_wifi_list[kMaxWifiNetworks];
size_t         g_wifi_count    = 0;
PickerKind     g_picker_kind   = PickerKind::LauncherMode;
OsScreen       g_picker_return_screen = OsScreen::Settings;
size_t         g_picker_return_idx    = 0;
uint8_t        g_profile_detail_id    = 0;
size_t         g_app_detail_idx       = 0;

void clearHitBoxes() {
  g_hit_box_count = 0;
}

void registerRectHitBox(int16_t x, int16_t y, int16_t w, int16_t h, int id) {
  if (g_hit_box_count < kMaxHitBoxes) {
    g_hit_boxes[g_hit_box_count++] =
        RectHitBox{x, y, static_cast<int16_t>(x + w), static_cast<int16_t>(y + h), id};
  }
}

void registerHitBox(int16_t y, int16_t h, size_t idx) {
  registerRectHitBox(0, y, 480, h, static_cast<int>(idx));
}

int findHitBox(int16_t x, int16_t y) {
  for (size_t i = 0; i < g_hit_box_count; ++i) {
    if (x >= g_hit_boxes[i].x0 && x <= g_hit_boxes[i].x1 &&
        y >= g_hit_boxes[i].y0 && y <= g_hit_boxes[i].y1) {
      return g_hit_boxes[i].id;
    }
  }
  return -1;
}

void setNotice(const char* msg) {
  if (msg == nullptr) {
    g_notice[0] = '\0';
    return;
  }
  std::strncpy(g_notice, msg, sizeof(g_notice) - 1);
  g_notice[sizeof(g_notice) - 1] = '\0';
}

uint8_t uiTextSize() {
  return (g_settings.font_size_preset >= 1 && g_settings.font_size_preset <= 3)
             ? g_settings.font_size_preset
             : 2;
}

uint8_t uiDisplaySize() {
  return (g_settings.display_size_preset >= 1 && g_settings.display_size_preset <= 3)
             ? g_settings.display_size_preset
             : 2;
}

int16_t uiRowHeight() {
  // Base height follows Display Size; expands if Font Size requires more room.
  int16_t h = (uiDisplaySize() == 1) ? 36 : ((uiDisplaySize() == 3) ? 58 : 46);
  const int16_t minFont = (uiTextSize() == 3) ? 48 : ((uiTextSize() == 2) ? 38 : 30);
  return (h < minFont) ? minFont : h;
}

constexpr int16_t kRowGap = 10;

size_t g_last_list_total   = 0;
size_t g_last_list_visible = 1;

bool isLandscape(BoardHal& board) {
  return board.screenWidth() > board.screenHeight();
}

int16_t footerHeight(BoardHal& board) {
  return isLandscape(board) ? 40 : 72;
}

int16_t contentBottomY(BoardHal& board) {
  // Reserve footer height plus 10 px bottom padding so content never overlaps footer.
  return static_cast<int16_t>(board.screenHeight()) - footerHeight(board) - 10;
}

size_t rowsPerPage(BoardHal& board, int16_t startY, int16_t reserveBottom = 0) {
  const int16_t avail = contentBottomY(board) - reserveBottom - startY + kRowGap;
  const int16_t step  = uiRowHeight() + kRowGap;
  if (avail <= step || step <= 0) {
    return 1;
  }
  return static_cast<size_t>(avail / step);
}

size_t scrollWindowStart(size_t selected, size_t total, size_t visible) {
  if (visible == 0 || total <= visible) {
    return 0;
  }
  if (selected >= total) {
    selected = total - 1;
  }
  const size_t page = selected / visible;
  size_t start = page * visible;
  if (start + visible > total) {
    start = total - visible;
  }
  return start;
}

void drawScrollbar(BoardHal& board, int16_t topY, int16_t botY,
                   size_t total, size_t start, size_t visible) {
  if (total <= visible || visible == 0 || botY <= topY + 12) {
    return;
  }
  Adafruit_GFX& gfx = board.gfx();
  const int16_t trackX = static_cast<int16_t>(board.screenWidth()) - 8;
  const int16_t trackH = botY - topY;
  gfx.drawRect(trackX, topY, 4, trackH, kColorBlack);
  int16_t thumbH = static_cast<int16_t>((static_cast<int32_t>(trackH) * static_cast<int32_t>(visible)) /
                                        static_cast<int32_t>(total));
  if (thumbH < 18) thumbH = 18;
  if (thumbH > trackH) thumbH = trackH;
  const size_t maxStart = total - visible;
  const int16_t thumbY = topY + static_cast<int16_t>(
      (static_cast<int32_t>(trackH - thumbH) * static_cast<int32_t>(start)) /
      static_cast<int32_t>(maxStart > 0 ? maxStart : 1));
  gfx.fillRect(trackX, thumbY, 4, thumbH, kColorBlack);
}

int16_t uiLineStep() {
  switch (uiTextSize()) {
    case 1:  return 20;
    case 3:  return 36;
    case 2:
    default: return 28;
  }
}

void drawWifiStatusIcon(Adafruit_GFX& gfx, int16_t cx, int16_t cy, uint16_t color) {
  gfx.fillCircle(cx, cy, 2, color);
  static constexpr int16_t kRadii[3] = {6, 10, 14};
  for (int16_t r : kRadii) {
    const int16_t halfSpan = static_cast<int16_t>((r * 72) / 100);
    for (int16_t dx = -halfSpan; dx <= halfSpan; ++dx) {
      const int32_t v = static_cast<int32_t>(r) * r - static_cast<int32_t>(dx) * dx;
      int16_t dy = r;
      while (dy > 0 && static_cast<int32_t>(dy) * dy > v) {
        --dy;
      }
      gfx.drawPixel(cx + dx, cy - dy, color);
      gfx.drawPixel(cx + dx, cy - dy - 1, color);
    }
  }
}

void drawHeader(BoardHal& board, const char* title) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const BatteryInfo batt = board.readBattery();

  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print(title);

  char right[48];
  char clk[16];
  const bool hasClk = SettingsStore::formatLocalTime(g_settings, clk, sizeof(clk));
  if (batt.valid) {
    if (hasClk) {
      std::snprintf(right, sizeof(right), "%s  %s %d%%%s",
                    clk,
                    board.isSdMounted() ? "SD" : "--",
                    static_cast<int>(batt.percent),
                    batt.charging ? "+" : "");
    } else {
      std::snprintf(right, sizeof(right), "%s %d%%%s",
                    board.isSdMounted() ? "SD" : "--",
                    static_cast<int>(batt.percent),
                    batt.charging ? "+" : "");
    }
  } else {
    if (hasClk) {
      std::snprintf(right, sizeof(right), "%s  %s BAT?", clk, board.isSdMounted() ? "SD" : "--");
    } else {
      std::snprintf(right, sizeof(right), "%s BAT?", board.isSdMounted() ? "SD" : "--");
    }
  }
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
  const int16_t rightX = w - static_cast<int16_t>(tw) - 16;
  int16_t iconX = rightX - 18;
  if (WiFi.status() == WL_CONNECTED) {
    drawWifiStatusIcon(gfx, iconX, 33, kColorWhite);
    iconX -= 28;
  }
  if (BleService::isConnected()) {
    gfx.setTextSize(2);
    gfx.setCursor(iconX - 14, 18);
    gfx.print("BT");
  }
  gfx.setCursor(rightX, 18);
  gfx.print(right);
  gfx.setTextColor(kColorBlack);
}

void drawFooter(BoardHal& board, const char* line1, const char* line2) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());
  const int16_t fh = footerHeight(board);
  const int16_t footerY = h - fh;

  // Always clear footer strip so scrolling/overflowing content can never bleed behind it.
  gfx.fillRect(0, footerY - 2, w, fh + 2, kColorWhite);
  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  if (isLandscape(board)) {
    char combined[120];
    if (line2 != nullptr && line2[0] != '\0') {
      std::snprintf(combined, sizeof(combined), "%s  |  %s", line1 ? line1 : "", line2);
    } else {
      std::snprintf(combined, sizeof(combined), "%s", line1 ? line1 : "");
    }
    gfx.setCursor(16, footerY + 12);
    gfx.print(combined);
  } else {
    gfx.setCursor(16, footerY + 12);
    gfx.print(line1 ? line1 : "");
    if (line2 != nullptr) {
      gfx.setCursor(16, footerY + 38);
      gfx.print(line2);
    }
  }
}

int16_t drawRow(BoardHal& board, int16_t y, const char* left, const char* right, bool selected,
                size_t hitIdx = SIZE_MAX, int16_t rightReserve = 0) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const uint8_t sz = uiTextSize();
  const int16_t baseH = uiRowHeight();
  const int16_t charW = static_cast<int16_t>(sz * 6);
  const int16_t lineH = static_cast<int16_t>(sz * 8);
  const int16_t lineGap = (sz == 1) ? 4 : 6;

  gfx.setTextWrap(false);
  gfx.setTextSize(sz);

  int16_t rightW = 0;
  if (right != nullptr && right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    rightW = static_cast<int16_t>(tw);
  }

  int16_t rightLimit = w - 28;
  if (rightW > 0) {
    rightLimit = w - rightW - 38;
  }
  if (rightReserve > 0) {
    const int16_t reserveLimit = w - 16 - rightReserve - 10;
    if (reserveLimit < rightLimit) rightLimit = reserveLimit;
  }

  const int16_t availW = rightLimit - 32;
  const size_t maxChars = (availW > charW * 4) ? static_cast<size_t>(availW / charW) : 4;

  constexpr size_t kMaxLines = 3;
  char lines[kMaxLines][64] = {};
  size_t lineCount = 0;
  const char* p = (left != nullptr) ? left : "";
  while (*p != '\0' && lineCount < kMaxLines) {
    while (*p == ' ' && lineCount > 0) ++p;
    if (*p == '\0') break;
    const size_t rem = std::strlen(p);
    size_t take = rem;
    if (take > maxChars) {
      take = maxChars;
      size_t brk = take;
      while (brk > 0 && p[brk] != ' ' && p[brk - 1] != '-' && p[brk - 1] != '_' &&
             p[brk - 1] != '/') {
        --brk;
      }
      if (brk > 0) take = brk;
    }
    if (take >= sizeof(lines[0])) take = sizeof(lines[0]) - 1;
    std::memcpy(lines[lineCount], p, take);
    lines[lineCount][take] = '\0';
    while (take > 0 && lines[lineCount][take - 1] == ' ') {
      lines[lineCount][--take] = '\0';
    }
    p += take;
    while (*p == ' ') ++p;
    ++lineCount;
  }
  if (lineCount == 0) {
    lines[0][0] = '\0';
    lineCount = 1;
  } else if (*p != '\0') {
    size_t len = std::strlen(lines[lineCount - 1]);
    if (maxChars >= 2) {
      if (len > maxChars - 2) len = maxChars - 2;
      lines[lineCount - 1][len]     = '.';
      lines[lineCount - 1][len + 1] = '.';
      lines[lineCount - 1][len + 2] = '\0';
    }
  }

  const int16_t textBlockH = static_cast<int16_t>(lineCount * lineH + (lineCount - 1) * lineGap);
  const int16_t padY = (sz == 1) ? 8 : 10;
  const int16_t rowH = (lineCount <= 1 || (textBlockH + padY * 2) <= baseH)
                           ? baseH
                           : static_cast<int16_t>(textBlockH + padY * 2);

  if (hitIdx != SIZE_MAX) {
    registerHitBox(y, rowH, hitIdx);
  }

  gfx.setTextColor(kColorBlack);
  if (selected) {
    // Double border + left accent bar avoids solid-fill ghosting on partial refresh.
    gfx.drawRect(16, y, w - 32, rowH, kColorBlack);
    gfx.drawRect(18, y + 2, w - 36, rowH - 4, kColorBlack);
    gfx.fillRect(16, y, 8, rowH, kColorBlack);
  } else {
    gfx.drawRect(16, y, w - 32, rowH, kColorBlack);
  }

  int16_t ly = y + (rowH - textBlockH) / 2;
  for (size_t li = 0; li < lineCount; ++li) {
    gfx.setCursor(32, ly);
    gfx.print(lines[li]);
    ly += lineH + lineGap;
  }

  if (rightW > 0) {
    gfx.setCursor(w - rightW - 28, y + (rowH - lineH) / 2);
    gfx.print(right);
  }
  return rowH;
}

struct MenuRow {
  const char* left  = "";
  const char* right = "";
  size_t      idx   = 0;
};

void drawScrollableRows(BoardHal& board, int16_t startY, const MenuRow* rows, size_t count,
                        int16_t reserveBottom = 0) {
  const int16_t botY = contentBottomY(board) - reserveBottom;
  const size_t visible = rowsPerPage(board, startY, reserveBottom);
  const size_t start = scrollWindowStart(g_selected_idx, count, visible);
  const size_t end = (start + visible < count) ? (start + visible) : count;
  g_last_list_total = count;
  g_last_list_visible = visible;

  int16_t y = startY;
  for (size_t i = start; i < end; ++i) {
    if (y + uiRowHeight() > botY) {
      break;
    }
    const int16_t rh = drawRow(board, y, rows[i].left, rows[i].right,
                               g_selected_idx == rows[i].idx, rows[i].idx);
    y += rh + kRowGap;
  }
  drawScrollbar(board, startY, botY, count, start, visible);
}

// --- Launcher Screen (List / Card / Thumbnail Grid) ---

enum class LauncherIcon : uint8_t {
  GenericApp = 0,
  Book,
  Thermometer,
  Wifi,
  Settings,
  Info,
};

struct LauncherItem {
  const char*  title;
  const char*  subtitle;
  const char*  badge;
  LauncherIcon icon;
};

size_t launcherItemCount() {
  // All discovered SD apps + 1 built-in Base OS item ("Settings").
  return g_registry.count() + 1;
}

LauncherItem getLauncherItem(size_t idx) {
  if (idx < g_registry.count()) {
    const AppEntry& app = g_registry.at(idx);
    LauncherIcon ic = LauncherIcon::GenericApp;
    if (std::strstr(app.id, "reader") != nullptr) {
      ic = LauncherIcon::Book;
    } else if (std::strstr(app.id, "room") != nullptr) {
      ic = LauncherIcon::Thermometer;
    }
    return LauncherItem{
        app.name,
        app.compatible ? "App" : app.incompat_msg,
        app.compatible ? "" : "!",
        ic,
    };
  }
  return LauncherItem{"Settings", "Display, Sleep, Wi-Fi, Info", ">", LauncherIcon::Settings};
}

void drawLauncherIcon(Adafruit_GFX& gfx, int16_t x, int16_t y, int16_t sz,
                      LauncherIcon icon, char initial) {
  const int16_t cx = x + sz / 2;
  const int16_t cy = y + sz / 2;
  gfx.drawRect(x, y, sz, sz, kColorBlack);
  gfx.drawRect(x + 1, y + 1, sz - 2, sz - 2, kColorBlack);

  switch (icon) {
    case LauncherIcon::Book: {
      const int16_t bw = (sz * 64) / 100;
      const int16_t bh = (sz * 52) / 100;
      const int16_t bx = cx - bw / 2;
      const int16_t by = cy - bh / 2;
      gfx.drawRect(bx, by, bw, bh, kColorBlack);
      gfx.drawFastVLine(cx, by, bh, kColorBlack);
      gfx.drawFastVLine(cx - 1, by, bh, kColorBlack);
      for (int16_t ly = by + 7; ly < by + bh - 5; ly += 6) {
        gfx.drawFastHLine(bx + 4, ly, bw / 2 - 8, kColorBlack);
        gfx.drawFastHLine(cx + 4, ly, bw / 2 - 8, kColorBlack);
      }
      break;
    }
    case LauncherIcon::Thermometer: {
      const int16_t stemW = 8;
      const int16_t stemH = (sz * 46) / 100;
      const int16_t topY  = cy - stemH / 2 - 4;
      gfx.drawRect(cx - stemW / 2, topY, stemW, stemH, kColorBlack);
      gfx.fillCircle(cx, topY + stemH + 4, 8, kColorBlack);
      gfx.fillRect(cx - 2, topY + stemH / 2, 4, stemH / 2 + 2, kColorBlack);
      for (int16_t ty = topY + 4; ty < topY + stemH - 2; ty += 6) {
        gfx.drawFastHLine(cx + stemW / 2 + 2, ty, 5, kColorBlack);
      }
      break;
    }
    case LauncherIcon::Wifi: {
      gfx.fillCircle(cx, cy + sz / 5, 4, kColorBlack);
      for (int r = 10; r <= (sz * 34) / 100; r += 7) {
        // Upper arc approximated with clean pixel steps.
        for (int deg = -50; deg <= 50; deg += 4) {
          const float rad = static_cast<float>(deg) * 0.0174533f;
          const int16_t px = cx + static_cast<int16_t>(sinf(rad) * r);
          const int16_t py = cy + sz / 5 - static_cast<int16_t>(cosf(rad) * r);
          gfx.fillRect(px, py, 2, 2, kColorBlack);
        }
      }
      break;
    }
    case LauncherIcon::Settings: {
      const int16_t barW = (sz * 62) / 100;
      const int16_t bx   = cx - barW / 2;
      const int16_t offsets[3] = {
          static_cast<int16_t>(barW / 4),
          static_cast<int16_t>((barW * 3) / 4),
          static_cast<int16_t>(barW / 2),
      };
      for (int i = 0; i < 3; ++i) {
        const int16_t ly = cy - 12 + i * 12;
        gfx.fillRect(bx, ly, barW, 2, kColorBlack);
        gfx.fillRect(bx + offsets[i] - 4, ly - 3, 8, 8, kColorBlack);
      }
      break;
    }
    case LauncherIcon::Info: {
      const int16_t r = (sz * 34) / 100;
      gfx.drawCircle(cx, cy, r, kColorBlack);
      gfx.drawCircle(cx, cy, r - 1, kColorBlack);
      gfx.fillCircle(cx, cy - r / 2 + 2, 3, kColorBlack);
      gfx.fillRect(cx - 2, cy - 3, 5, r / 2 + 4, kColorBlack);
      break;
    }
    case LauncherIcon::GenericApp:
    default: {
      char s[2] = {initial ? initial : 'A', '\0'};
      const uint8_t tsz = (sz >= 64) ? 4 : 3;
      gfx.setTextSize(tsz);
      gfx.setTextColor(kColorBlack);
      int16_t x1 = 0, y1 = 0;
      uint16_t tw = 0, th = 0;
      gfx.getTextBounds(s, 0, 0, &x1, &y1, &tw, &th);
      gfx.setCursor(cx - static_cast<int16_t>(tw) / 2, cy - static_cast<int16_t>(th) / 2);
      gfx.print(s);
      break;
    }
  }
}

void drawTruncatedCentered(Adafruit_GFX& gfx, int16_t cx, int16_t y, int16_t maxW,
                           const char* text, uint8_t sz) {
  char buf[36];
  std::strncpy(buf, text ? text : "", sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  gfx.setTextSize(sz);
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.getTextBounds(buf, 0, 0, &x1, &y1, &tw, &th);
  while (static_cast<int16_t>(tw) > maxW && std::strlen(buf) > 3) {
    const size_t n = std::strlen(buf);
    buf[n - 1] = '\0';
    buf[n - 2] = '.';
    buf[n - 3] = '.';
    gfx.getTextBounds(buf, 0, 0, &x1, &y1, &tw, &th);
  }
  gfx.setCursor(cx - static_cast<int16_t>(tw) / 2, y);
  gfx.print(buf);
}

size_t launcherPerPage(BoardHal& board, int16_t startY) {
  const int16_t botY = contentBottomY(board);
  const int16_t avail = botY - startY;
  const bool land = isLandscape(board);
  if (g_settings.launcher_mode == LauncherViewMode::Card) {
    const int16_t cols = land ? 2 : 1;
    const uint8_t ds = uiDisplaySize();
    const int16_t cardH = (ds == 1) ? (land ? 66 : 72) : ((ds == 3) ? (land ? 92 : 104) : (land ? 78 : 86));
    const int16_t gap = 12;
    int16_t rows = (avail + gap) / (cardH + gap);
    if (rows < 1) rows = 1;
    return static_cast<size_t>(cols * rows);
  }
  if (g_settings.launcher_mode == LauncherViewMode::Thumbnail) {
    return land ? 8u : 6u;  // 4x2 in landscape, 2x3 in portrait
  }
  return rowsPerPage(board, startY);
}

void drawLauncher(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const bool land = isLandscape(board);
  const size_t total = launcherItemCount();
  if (g_selected_idx >= total) {
    g_selected_idx = 0;
  }

  clearHitBoxes();
  g_last_list_total = 0;
  g_last_list_visible = 1;
  board.clearBuffer();
  {
    ProfileRoster roster;
    ProfileStore::loadRoster(roster);
    if (roster.activeCount() > 1) {
      char hdr[32];
      ProfileStore::activeProfileName(g_settings.active_profile_id, hdr, sizeof(hdr));
      drawHeader(board, hdr);
    } else {
      drawHeader(board, "pocket-buddy");
    }
  }

  int16_t y = 66;

  if (g_notice[0] != '\0') {
    gfx.fillRect(16, y, w - 32, 36, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(26, y + 10);
    gfx.print(g_notice);
    gfx.setTextColor(kColorBlack);
    y += 46;
  }

  if (g_settings.launcher_mode == LauncherViewMode::List) {
    MenuRow rows[20];
    size_t count = 0;
    for (size_t i = 0; i < g_registry.count() && count < 19; ++i) {
      const AppEntry& app = g_registry.at(i);
      rows[count++] = MenuRow{app.name, app.compatible ? "" : app.incompat_msg, i};
    }
    rows[count++] = MenuRow{"Settings", ">", g_registry.count()};
    drawScrollableRows(board, y, rows, count);

    drawFooter(board,
               (count > g_last_list_visible) ? "Tap item | Swipe U/D: scroll"
                                             : (board.isTouchReady() ? "Tap item or UP/DN + OK" : "UP/DN: select   OK: open"),
               "Hold UP: clear  OK: power menu");
    return;
  }

  // --- Card & Thumbnail modes (dynamically paginated for portrait/landscape) ---
  size_t perPage = launcherPerPage(board, y + 6);
  size_t pageCount = (total + perPage - 1) / perPage;
  if (pageCount > 1) {
    perPage = launcherPerPage(board, y + 32);
    pageCount = (total + perPage - 1) / perPage;
  }
  const size_t curPage   = g_selected_idx / perPage;
  const size_t pageStart = curPage * perPage;
  const size_t pageEnd   = (pageStart + perPage < total) ? (pageStart + perPage) : total;

  if (pageCount > 1) {
    char topLeft[32];
    std::snprintf(topLeft, sizeof(topLeft), "HOME (%u/%u)",
                  static_cast<unsigned>(curPage + 1), static_cast<unsigned>(pageCount));
    gfx.setTextColor(kColorBlack);
    gfx.setTextSize(2);
    gfx.setCursor(16, y + 3);
    gfx.print(topLeft);
    y += 32;
  } else {
    y += 6;
  }

  const int16_t botY = contentBottomY(board);
  const int16_t availH = botY - y;

  if (g_settings.launcher_mode == LauncherViewMode::Card) {
    const uint8_t ds = uiDisplaySize();
    const int16_t cols  = land ? 2 : 1;
    const int16_t gapX  = 14;
    const int16_t gapY  = 12;
    const int16_t cardW = (w - 34 - (cols - 1) * gapX) / cols;
    const int16_t cardH = (ds == 1) ? (land ? 66 : 72) : ((ds == 3) ? (land ? 92 : 104) : (land ? 78 : 86));

    for (size_t i = pageStart; i < pageEnd; ++i) {
      const size_t slot = i - pageStart;
      const int16_t col = static_cast<int16_t>(slot % static_cast<size_t>(cols));
      const int16_t row = static_cast<int16_t>(slot / static_cast<size_t>(cols));
      const int16_t cardX = 16 + col * (cardW + gapX);
      const int16_t cardY = y + row * (cardH + gapY);
      if (cardY + cardH > botY) break;
      const LauncherItem item = getLauncherItem(i);
      const bool sel = (i == g_selected_idx);

      gfx.fillRect(cardX + 3, cardY + 3, cardW, cardH, kColorBlack);
      gfx.fillRect(cardX, cardY, cardW, cardH, kColorWhite);
      if (sel) {
        gfx.drawRect(cardX, cardY, cardW, cardH, kColorBlack);
        gfx.drawRect(cardX + 2, cardY + 2, cardW - 4, cardH - 4, kColorBlack);
        gfx.fillRect(cardX, cardY, 8, cardH, kColorBlack);
      } else {
        gfx.drawRect(cardX, cardY, cardW, cardH, kColorBlack);
      }

      const int16_t iconSz = land ? 50 : 56;
      drawLauncherIcon(gfx, cardX + 16, cardY + (cardH - iconSz) / 2, iconSz, item.icon, item.title[0]);

      const int16_t tx = cardX + 28 + iconSz;
      const int16_t ty = cardY + (cardH - 16) / 2;
      gfx.setTextColor(kColorBlack);
      gfx.setTextSize(2);
      gfx.setCursor(tx, ty);
      gfx.print(item.title);

      if (item.badge != nullptr && item.badge[0] != '\0') {
        int16_t x1 = 0, y1 = 0;
        uint16_t tw = 0, th = 0;
        gfx.setTextSize(2);
        gfx.getTextBounds(item.badge, 0, 0, &x1, &y1, &tw, &th);
        gfx.setCursor(cardX + cardW - static_cast<int16_t>(tw) - 14, ty);
        gfx.print(item.badge);
      }

      registerRectHitBox(cardX, cardY, cardW, cardH, static_cast<int>(i));
    }
  } else {
    // Thumbnail Grid (4x2 in landscape, 2x3 in portrait; height fits availH dynamically)
    const int16_t cols  = land ? 4 : 2;
    const int16_t rows  = land ? 2 : 3;
    const int16_t gapX  = land ? 14 : 16;
    const int16_t gapY  = land ? 12 : 14;
    const int16_t tileW = (w - 36 - (cols - 1) * gapX) / cols;
    int16_t tileH = (availH - (rows - 1) * gapY) / rows;
    if (tileH > (land ? 168 : 186)) tileH = land ? 168 : 186;
    if (tileH < 96) tileH = 96;

    for (size_t i = pageStart; i < pageEnd; ++i) {
      const size_t slot = i - pageStart;
      const int16_t col = static_cast<int16_t>(slot % static_cast<size_t>(cols));
      const int16_t row = static_cast<int16_t>(slot / static_cast<size_t>(cols));
      const int16_t tx  = 16 + col * (tileW + gapX);
      const int16_t ty  = y + row * (tileH + gapY);
      const LauncherItem item = getLauncherItem(i);
      const bool sel = (i == g_selected_idx);

      gfx.fillRect(tx + 3, ty + 3, tileW, tileH, kColorBlack);
      gfx.fillRect(tx, ty, tileW, tileH, kColorWhite);
      if (sel) {
        gfx.drawRect(tx, ty, tileW, tileH, kColorBlack);
        gfx.drawRect(tx + 1, ty + 1, tileW - 2, tileH - 2, kColorBlack);
        gfx.drawRect(tx + 2, ty + 2, tileW - 4, tileH - 4, kColorBlack);
        gfx.fillRect(tx, ty, tileW, 8, kColorBlack);
      } else {
        gfx.drawRect(tx, ty, tileW, tileH, kColorBlack);
      }

      const int16_t iconSz = land ? 64 : 80;
      const int16_t topPad = (tileH - (iconSz + 14 + 16)) / 2;
      drawLauncherIcon(gfx, tx + (tileW - iconSz) / 2, ty + topPad, iconSz,
                       item.icon, item.title[0]);

      gfx.setTextColor(kColorBlack);
      drawTruncatedCentered(gfx, tx + tileW / 2, ty + topPad + iconSz + 14, tileW - 12,
                            item.title, 2);

      registerRectHitBox(tx, ty, tileW, tileH, static_cast<int>(i));
    }
  }

  drawFooter(board,
             (pageCount > 1) ? "Tap item | Swipe U/D: page" : "Tap item or UP/DN + OK",
             "Hold UP: clear  OK: power menu");
}

// --- Settings Screen (Grouped) ---

constexpr size_t kSettingsItemCount      = 9;
constexpr size_t kDisplayItemCount       = 5;
constexpr size_t kSleepPowerItemCount    = 3;

void drawSettings(BoardHal& board) {
  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Settings");

  const MenuRow rows[] = {
      {"Display & UI",  ">", 0},
      {"Sleep & Power", ">", 1},
      {"Date & Time",   ">", 2},
      {"Profiles",      ">", 3},
      {"Wi-Fi",         ">", 4},
      {"Apps",          ">", 5},
      {"Rescan SD",     board.isSdMounted() ? "OK" : "Mount", 6},
      {"Device Info",   ">", 7},
      {"Back",          "<", 8},
  };
  drawScrollableRows(board, 72, rows, 9);

  drawFooter(board,
             (9 > g_last_list_visible) ? "Tap: open | Swipe U/D: scroll" : "Tap / OK: open",
             "Swipe right / Hold UP: back");
}

void drawDisplaySettings(BoardHal& board) {
  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Display & UI");

  int16_t y = 84;

  const MenuRow rows[] = {
      {"Launcher UI",  SettingsStore::launcherModeLabel(g_settings.launcher_mode), 0},
      {"Display Size", SettingsStore::displaySizeLabel(g_settings.display_size_preset), 1},
      {"Font Size",    SettingsStore::fontSizeLabel(g_settings.font_size_preset), 2},
      {"Rotation",     SettingsStore::rotationModeLabel(g_settings.rotation_mode), 3},
      {"Back",         "<", 4},
  };
  drawScrollableRows(board, 72, rows, 5);

  drawFooter(board, "Tap / OK: change", "Swipe right / Hold UP: back");
}

void drawSleepPowerSettings(BoardHal& board) {
  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Sleep & Power");

  int16_t y = 84;
  char val[32];

  if (g_settings.sleep_timeout_sec == 0) {
    std::strncpy(val, "Never", sizeof(val));
  } else {
    std::snprintf(val, sizeof(val), "%u min",
                  static_cast<unsigned>(g_settings.sleep_timeout_sec / 60));
  }
  y += drawRow(board, y, "Timeout", val, g_selected_idx == 0, 0) + kRowGap;
  y += drawRow(board, y, "Wallpaper", SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper),
               g_selected_idx == 1, 1) + kRowGap;
  drawRow(board, y, "Back", "<", g_selected_idx == 2, 2);

  drawFooter(board, "Tap / OK: change", "Swipe right / Hold UP: back");
}

// --- Clock & Timezone Screen ---

constexpr size_t kClockItemCount = 8;

void drawClockSettings(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Date & Time");

  int16_t y = 68;
  char dtBuf[32];
  char tzBuf[24];
  SettingsStore::formatLocalDateTime(g_settings, dtBuf, sizeof(dtBuf));
  SettingsStore::formatTimezoneLabel(g_settings.tz_offset_min, tzBuf, sizeof(tzBuf));

  gfx.drawRect(16, y, w - 32, 60, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(28, y + 12);
  gfx.print(dtBuf);
  gfx.setCursor(28, y + 36);
  gfx.print(tzBuf);
  if (g_notice[0] != '\0') {
    gfx.print("  |  ");
    gfx.print(g_notice);
  }
  y += 74;

  const MenuRow rows[] = {
      {"Timezone",         tzBuf, 0},
      {"Clock Format",     g_settings.use_24h_clock ? "24-hour" : "12-hour", 1},
      {"Sync NTP (Wi-Fi)", g_settings.wifi_ssid[0] ? "Sync" : "No Wi-Fi", 2},
      {"Adjust +1 Hour",   "+1h", 3},
      {"Adjust -1 Hour",   "-1h", 4},
      {"Adjust +1 Min",    "+1m", 5},
      {"Adjust -1 Min",    "-1m", 6},
      {"Back",             "<",   7},
  };
  drawScrollableRows(board, y, rows, 8);

  drawFooter(board,
             (8 > g_last_list_visible) ? "Tap: select | Swipe U/D: scroll" : "Tap / OK: select",
             "Swipe right / Hold UP: back");
}

void syncClockFromWifi(BoardHal& board) {
  if (g_settings.saved_wifi_count == 0) {
    setNotice("Add Wi-Fi in Settings");
    return;
  }
  setNotice("Syncing NTP...");
  drawClockSettings(board);
  board.refresh(false);

  bool ok = false;
  if (WiFi.status() == WL_CONNECTED || SettingsStore::connectBestSavedWifi(g_settings, 10000u)) {
    ok = SettingsStore::syncTimeViaNtp(board, g_settings, 6000);
  }
  if (!g_settings.keep_wifi_on) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }

  setNotice(ok ? "Synced!" : "Sync failed");
}

void adjustRtcSeconds(BoardHal& board, int32_t deltaSec) {
  time_t now = time(nullptr);
  if (!SettingsStore::isClockValid()) {
    // Seed a sensible baseline (2026-01-01 00:00:00 UTC) if unset.
    now = 1767225600;
  }
  board.writeRtcUtc(now + deltaSec);
}

// --- Sleep Wallpaper Screen ---

size_t wallpaperItemCount() {
  return 2 + g_wallpaper_count + 1;  // Style, Preview, N files, Back
}

void drawWallpaperSettings(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Sleep Wallpaper");

  MenuRow rows[2 + kMaxWallpapers + 1];
  size_t count = 0;
  rows[count++] = MenuRow{"Style", SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper), 0};
  rows[count++] = MenuRow{"Preview", "View", 1};
  for (size_t i = 0; i < g_wallpaper_count; ++i) {
    const bool isActive =
        (g_settings.sleep_wallpaper == SleepWallpaperStyle::Custom) &&
        (std::strcmp(g_settings.sleep_wallpaper_file, g_wallpapers[i].name) == 0);
    rows[count++] = MenuRow{g_wallpapers[i].name, isActive ? "*" : "", 2 + i};
  }
  rows[count++] = MenuRow{"Back", "<", 2 + g_wallpaper_count};
  drawScrollableRows(board, 72, rows, count);

  drawFooter(board,
             (count > g_last_list_visible) ? "Tap: select | Swipe U/D: scroll" : "Tap / OK: select",
             "Swipe right / Hold UP: back");
}

// --- Device Info Screen ---

void drawDeviceInfo(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const BatteryInfo batt = board.readBattery();
  const TempHumidityInfo env = board.readTempHumidity();

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Device Info");

  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const bool land = isLandscape(board);
  const uint8_t sz = land ? 2 : uiTextSize();
  const int16_t step = land ? 30 : uiLineStep();
  int16_t y = 72;
  size_t lineIdx = 0;
  char buf[80];
  auto line = [&](const char* txt) {
    gfx.setTextSize(sz);
    if (land) {
      const int16_t colX = (lineIdx < 7) ? 20 : (w / 2 + 12);
      const int16_t colY = 72 + static_cast<int16_t>((lineIdx % 7) * step);
      gfx.setCursor(colX, colY);
    } else {
      gfx.setCursor(20, y);
      y += step;
    }
    gfx.print(txt);
    ++lineIdx;
  };

  std::snprintf(buf, sizeof(buf), "FW:      %s (%s)",
                PB_FIRMWARE_VERSION, OtaUpdater::runningSlotLabel());
  line(buf);
  std::snprintf(buf, sizeof(buf), "Board:   %s", board.boardName());
  line(buf);
  std::snprintf(buf, sizeof(buf), "Arch:    %s  HostApi: v%u",
                board.chipArch(), static_cast<unsigned>(PB_HOST_API_VERSION));
  line(buf);
  std::snprintf(buf, sizeof(buf), "Screen:  %ux%u",
                static_cast<unsigned>(board.screenWidth()),
                static_cast<unsigned>(board.screenHeight()));
  line(buf);
  std::snprintf(buf, sizeof(buf), "Flash:   %u MB",
                static_cast<unsigned>(ESP.getFlashChipSize() / (1024 * 1024)));
  line(buf);
  std::snprintf(buf, sizeof(buf), "PSRAM:   %u KB free",
                static_cast<unsigned>(ESP.getFreePsram() / 1024));
  line(buf);
  std::snprintf(buf, sizeof(buf), "Heap:    %u KB free",
                static_cast<unsigned>(ESP.getFreeHeap() / 1024));
  line(buf);

  if (batt.valid) {
    std::snprintf(buf, sizeof(buf), "Battery: %d%%  %u mV  %d mA",
                  static_cast<int>(batt.percent),
                  static_cast<unsigned>(batt.voltage_mv),
                  static_cast<int>(batt.current_ma));
  } else {
    std::snprintf(buf, sizeof(buf), "Battery: unavailable");
  }
  line(buf);

  if (env.valid) {
    std::snprintf(buf, sizeof(buf), "Room:    %.1f C  %.0f%% RH",
                  static_cast<double>(env.temperature_c),
                  static_cast<double>(env.humidity_rh));
  } else {
    std::snprintf(buf, sizeof(buf), "Room:    SHT40 unavailable");
  }
  line(buf);

  std::snprintf(buf, sizeof(buf), "microSD: %s (%u apps)",
                board.isSdMounted() ? "Mounted" : "No card",
                static_cast<unsigned>(g_registry.count()));
  line(buf);

  std::snprintf(buf, sizeof(buf), "Touch:   %s",
                board.isTouchReady() ? "GT911 ready" : "Unavailable");
  line(buf);

  if (board.isImuReady()) {
    const bool keepImu = (g_settings.rotation_mode == RotationMode::Auto);
    if (!keepImu) {
      board.setImuEnabled(true);
      delay(15);  // Wait for first 104 Hz sample after wake from standby
    }
    ImuSample imu{};
    const bool ok = board.readImu(imu);
    if (!keepImu) {
      board.setImuEnabled(false);
    }
    if (ok && imu.valid) {
      std::snprintf(buf, sizeof(buf), "IMU:     %.2f, %.2f, %.2f g",
                    static_cast<double>(imu.ax),
                    static_cast<double>(imu.ay),
                    static_cast<double>(imu.az));
    } else {
      std::snprintf(buf, sizeof(buf), "IMU:     LSM6DS3TR-C read err");
    }
  } else {
    std::snprintf(buf, sizeof(buf), "IMU:     Unavailable");
  }
  line(buf);

  char dtBuf[32];
  char tzBuf[16];
  SettingsStore::formatLocalDateTime(g_settings, dtBuf, sizeof(dtBuf));
  SettingsStore::formatTimezoneLabel(g_settings.tz_offset_min, tzBuf, sizeof(tzBuf));
  std::snprintf(buf, sizeof(buf), "Clock:   %s (%s)", dtBuf, tzBuf);
  line(buf);

  const int16_t btnH = 44;
  const int16_t btnY = contentBottomY(board) - btnH - 4;
  const int16_t btnW = (w - 32 - 12) / 2;
  auto drawInfoBtn = [&](int16_t bx, const char* label, int hitId) {
    gfx.drawRect(bx, btnY, btnW, btnH, kColorBlack);
    gfx.setTextSize(2);
    gfx.setTextColor(kColorBlack);
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(label, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(bx + (btnW - static_cast<int16_t>(tw)) / 2, btnY + (btnH - 16) / 2);
    gfx.print(label);
    registerRectHitBox(bx, btnY, btnW, btnH, hitId);
  };
  drawInfoBtn(16, "Refresh IMU", kHitRefreshInfo);
  drawInfoBtn(16 + btnW + 12, "Test Buzzer", kHitTestBuzzer);

  drawFooter(board, "Tap / OK / Hold UP: back", "Hold OK: sleep / power off");
}

// --- Reusable Full-List Option Picker ---

size_t pickerPerPage(BoardHal& board) {
  const size_t n = rowsPerPage(board, 70, 56);
  return (n > 8) ? 8 : n;
}
constexpr int16_t  kTzPresets[]   = {
    -720, -660, -600, -540, -480, -420, -360, -300, -240, -180, -120, -60,
    0, 60, 120, 180, 240, 300, 330, 360, 420, 480, 540, 570, 600, 630, 660, 720, 780, 840};
constexpr uint16_t kTimeoutPresets[] = {60, 180, 300, 600, 0};

size_t pickerOptionCount(PickerKind kind) {
  switch (kind) {
    case PickerKind::LauncherMode:   return 3;
    case PickerKind::DisplaySize:    return 3;
    case PickerKind::FontSize:       return 3;
    case PickerKind::Rotation:       return 5;
    case PickerKind::Timeout:        return sizeof(kTimeoutPresets) / sizeof(kTimeoutPresets[0]);
    case PickerKind::WallpaperStyle: return 5;
    case PickerKind::Timezone:       return sizeof(kTzPresets) / sizeof(kTzPresets[0]);
    case PickerKind::ClockFormat:    return 2;
    default:                         return 0;
  }
}

const char* pickerTitle(PickerKind kind) {
  switch (kind) {
    case PickerKind::LauncherMode:   return "Launcher UI";
    case PickerKind::DisplaySize:    return "Display Size";
    case PickerKind::FontSize:       return "Font Size";
    case PickerKind::Rotation:       return "Screen Rotation";
    case PickerKind::Timeout:        return "Sleep Timeout";
    case PickerKind::WallpaperStyle: return "Wallpaper Style";
    case PickerKind::Timezone:       return "Timezone";
    case PickerKind::ClockFormat:    return "Clock Format";
    default:                         return "Select";
  }
}

size_t pickerCurrentIndex(PickerKind kind) {
  switch (kind) {
    case PickerKind::LauncherMode:
      return static_cast<size_t>(g_settings.launcher_mode);
    case PickerKind::DisplaySize:
      return (g_settings.display_size_preset >= 1 && g_settings.display_size_preset <= 3)
                 ? static_cast<size_t>(g_settings.display_size_preset - 1)
                 : 1;
    case PickerKind::FontSize:
      return (g_settings.font_size_preset >= 1 && g_settings.font_size_preset <= 3)
                 ? static_cast<size_t>(g_settings.font_size_preset - 1)
                 : 1;
    case PickerKind::Rotation:
      return static_cast<size_t>(g_settings.rotation_mode);
    case PickerKind::Timeout:
      for (size_t i = 0; i < pickerOptionCount(kind); ++i) {
        if (kTimeoutPresets[i] == g_settings.sleep_timeout_sec) return i;
      }
      return 2;
    case PickerKind::WallpaperStyle:
      return static_cast<size_t>(g_settings.sleep_wallpaper);
    case PickerKind::Timezone:
      for (size_t i = 0; i < pickerOptionCount(kind); ++i) {
        if (kTzPresets[i] == g_settings.tz_offset_min) return i;
      }
      return 12;  // UTC+00:00
    case PickerKind::ClockFormat:
      return g_settings.use_24h_clock ? 0 : 1;
    default:
      return 0;
  }
}

void pickerOptionLabel(PickerKind kind, size_t idx, char* buf, size_t len) {
  switch (kind) {
    case PickerKind::LauncherMode:
      std::snprintf(buf, len, "%s",
                    SettingsStore::launcherModeLabel(static_cast<LauncherViewMode>(idx)));
      break;
    case PickerKind::DisplaySize:
      std::snprintf(buf, len, "%s",
                    SettingsStore::displaySizeLabel(static_cast<uint8_t>(idx + 1)));
      break;
    case PickerKind::FontSize:
      std::snprintf(buf, len, "%s",
                    SettingsStore::fontSizeLabel(static_cast<uint8_t>(idx + 1)));
      break;
    case PickerKind::Rotation:
      std::snprintf(buf, len, "%s",
                    SettingsStore::rotationModeLabel(static_cast<RotationMode>(idx)));
      break;
    case PickerKind::Timeout: {
      const uint16_t s = kTimeoutPresets[idx];
      if (s == 0) {
        std::snprintf(buf, len, "Never");
      } else {
        std::snprintf(buf, len, "%u min", static_cast<unsigned>(s / 60));
      }
      break;
    }
    case PickerKind::WallpaperStyle:
      std::snprintf(buf, len, "%s",
                    SettingsStore::wallpaperLabel(static_cast<SleepWallpaperStyle>(idx)));
      break;
    case PickerKind::Timezone:
      SettingsStore::formatTimezoneLabel(kTzPresets[idx], buf, len);
      break;
    case PickerKind::ClockFormat:
      std::snprintf(buf, len, "%s", (idx == 0) ? "24-hour (17:30)" : "12-hour (5:30p)");
      break;
    default:
      buf[0] = '\0';
      break;
  }
}

void applyPickerSelection(PickerKind kind, size_t idx) {
  switch (kind) {
    case PickerKind::LauncherMode:
      g_settings.launcher_mode = static_cast<LauncherViewMode>(idx);
      SettingsStore::save(g_settings);
      break;
    case PickerKind::DisplaySize:
      g_settings.display_size_preset = static_cast<uint8_t>(idx + 1);
      SettingsStore::save(g_settings);
      AppRuntime::syncSettings(g_settings);
      break;
    case PickerKind::FontSize:
      g_settings.font_size_preset = static_cast<uint8_t>(idx + 1);
      SettingsStore::save(g_settings);
      AppRuntime::syncSettings(g_settings);
      break;
    case PickerKind::Rotation:
      g_settings.rotation_mode = static_cast<RotationMode>(idx);
      SettingsStore::save(g_settings);
      if (g_settings.rotation_mode == RotationMode::Auto) {
        getBoard().setAutoRotation(true);
        getBoard().setImuEnabled(true);
      } else {
        getBoard().setAutoRotation(false);
        getBoard().setImuEnabled(false);
        getBoard().setRotation(static_cast<uint8_t>(g_settings.rotation_mode));
      }
      break;
    case PickerKind::Timeout:
      g_settings.sleep_timeout_sec = kTimeoutPresets[idx];
      SettingsStore::save(g_settings);
      break;
    case PickerKind::WallpaperStyle:
      g_settings.sleep_wallpaper = static_cast<SleepWallpaperStyle>(idx);
      SettingsStore::save(g_settings);
      break;
    case PickerKind::Timezone:
      g_settings.tz_offset_min = kTzPresets[idx];
      SettingsStore::save(g_settings);
      break;
    case PickerKind::ClockFormat:
      g_settings.use_24h_clock = (idx == 0);
      SettingsStore::save(g_settings);
      break;
  }
}

void openOptionPicker(PickerKind kind, OsScreen returnScreen, size_t returnIdx) {
  g_picker_kind          = kind;
  g_picker_return_screen = returnScreen;
  g_picker_return_idx    = returnIdx;
  g_screen               = OsScreen::OptionPicker;
  g_selected_idx         = pickerCurrentIndex(kind);
}

bool pickerHasPreview(PickerKind kind) {
  return kind == PickerKind::LauncherMode || kind == PickerKind::FontSize;
}

void drawPickerPreviewBox(BoardHal& board, PickerKind kind, size_t previewIdx, int16_t y, int16_t h) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t bx = 16;
  const int16_t bw = w - 32;

  gfx.drawRect(bx, y, bw, h, kColorBlack);
  gfx.fillRect(bx, y, bw, 28, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextSize(2);
  gfx.setCursor(bx + 12, y + 6);
  gfx.print("PREVIEW");
  gfx.setTextColor(kColorBlack);

  const int16_t ix = bx + 16;
  const int16_t iy = y + 40;
  const int16_t iw = bw - 32;
  const int16_t ih = h - 52;

  if (kind == PickerKind::FontSize) {
    const uint8_t sz = static_cast<uint8_t>(previewIdx + 1);
    const int16_t rowH = (sz == 1) ? 34 : ((sz == 3) ? 54 : 44);
    const int16_t textY = iy + (rowH - static_cast<int16_t>(sz * 8)) / 2;

    gfx.drawRect(ix, iy, iw, rowH, kColorBlack);
    gfx.drawRect(ix + 2, iy + 2, iw - 4, rowH - 4, kColorBlack);
    gfx.fillRect(ix, iy, 8, rowH, kColorBlack);
    gfx.setTextSize(sz);
    gfx.setCursor(ix + 18, textY);
    gfx.print("E-Reader");

    const int16_t lineY = iy + rowH + 18;
    gfx.setCursor(ix, lineY);
    gfx.print("Aa Bb Cc 123");
    if (lineY + static_cast<int16_t>(sz * 10) + 12 < iy + ih) {
      gfx.setCursor(ix, lineY + static_cast<int16_t>(sz * 10) + 8);
      gfx.print("Sample menu text");
    }
    return;
  }

  // LauncherMode live preview using the device's real installed apps + Settings
  const auto mode = static_cast<LauncherViewMode>(previewIdx);
  const size_t totalItems = launcherItemCount();
  if (mode == LauncherViewMode::List) {
    const int16_t rh = 34;
    int16_t ry = iy;
    for (size_t i = 0; i < totalItems && (ry + rh) <= (iy + ih); ++i) {
      const LauncherItem item = getLauncherItem(i);
      gfx.drawRect(ix, ry, iw, rh, kColorBlack);
      if (i == 0) {
        gfx.fillRect(ix, ry, 6, rh, kColorBlack);
      }
      gfx.setTextSize(2);
      gfx.setCursor(ix + 14, ry + 9);
      gfx.print(item.title);
      ry += rh + 8;
    }
  } else if (mode == LauncherViewMode::Card) {
    const int16_t ch = (ih >= 270) ? 78 : 54;
    const int16_t isz = (ch >= 70) ? 52 : 36;
    int16_t cy = iy;
    for (size_t i = 0; i < totalItems && (cy + ch) <= (iy + ih); ++i) {
      const LauncherItem item = getLauncherItem(i);
      gfx.fillRect(ix + 2, cy + 2, iw - 2, ch, kColorBlack);
      gfx.fillRect(ix, cy, iw - 2, ch, kColorWhite);
      gfx.drawRect(ix, cy, iw - 2, ch, kColorBlack);
      if (i == 0) {
        gfx.fillRect(ix, cy, 6, ch, kColorBlack);
      }
      drawLauncherIcon(gfx, ix + 14, cy + (ch - isz) / 2, isz, item.icon, item.title[0]);
      const int16_t tx = ix + 14 + isz + 14;
      gfx.setTextSize(2);
      gfx.setCursor(tx, cy + (ch - 16) / 2);
      gfx.print(item.title);
      cy += ch + 12;
    }
  } else {
    // Thumbnail Grid (2x2 proportional preview using real installed apps)
    const int16_t gap = 14;
    const int16_t tw = (iw - gap) / 2;
    const int16_t th = (ih - gap) / 2;
    const uint8_t titleSz = (th >= 120) ? 2 : 1;
    int16_t isz = static_cast<int16_t>((th * 44) / 100);
    if (isz > 72) isz = 72;
    if (isz < 34) isz = 34;
    const int16_t textH = static_cast<int16_t>(titleSz * 8);
    const int16_t blockH = isz + 14 + textH;
    const int16_t topPad = (th > blockH) ? static_cast<int16_t>((th - blockH) / 2) : 8;
    const size_t maxTiles = (totalItems < 4) ? totalItems : 4;

    for (size_t i = 0; i < maxTiles; ++i) {
      const LauncherItem item = getLauncherItem(i);
      const int16_t tx = ix + static_cast<int16_t>(i % 2) * (tw + gap);
      const int16_t ty = iy + static_cast<int16_t>(i / 2) * (th + gap);
      gfx.fillRect(tx + 3, ty + 3, tw, th, kColorBlack);
      gfx.fillRect(tx, ty, tw, th, kColorWhite);
      gfx.drawRect(tx, ty, tw, th, kColorBlack);
      if (i == 0) {
        gfx.fillRect(tx, ty, tw, 6, kColorBlack);
      }
      drawLauncherIcon(gfx, tx + (tw - isz) / 2, ty + topPad, isz, item.icon, item.title[0]);
      drawTruncatedCentered(gfx, tx + tw / 2, ty + topPad + isz + 14, tw - 14, item.title, titleSz);
    }
  }
}

void drawOptionPicker(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const size_t total = pickerOptionCount(g_picker_kind);
  const size_t activeIdx = pickerCurrentIndex(g_picker_kind);
  const bool hasPreview = pickerHasPreview(g_picker_kind);
  if (g_selected_idx >= total) {
    g_selected_idx = 0;
  }

  const size_t perPage   = pickerPerPage(board);
  const size_t pageCount = (total + perPage - 1) / perPage;
  const size_t curPage   = g_selected_idx / perPage;
  const size_t pageStart = curPage * perPage;
  const size_t pageEnd   = (pageStart + perPage < total) ? (pageStart + perPage) : total;

  clearHitBoxes();
  board.clearBuffer();

  char title[40];
  if (pageCount > 1) {
    std::snprintf(title, sizeof(title), "%s (%u/%u)", pickerTitle(g_picker_kind),
                  static_cast<unsigned>(curPage + 1), static_cast<unsigned>(pageCount));
  } else {
    std::snprintf(title, sizeof(title), "%s", pickerTitle(g_picker_kind));
  }
  drawHeader(board, title);

  int16_t y = 70;
  char label[40];
  for (size_t i = pageStart; i < pageEnd; ++i) {
    pickerOptionLabel(g_picker_kind, i, label, sizeof(label));
    y += drawRow(board, y, label, (i == activeIdx) ? "*" : "", g_selected_idx == i, i) + kRowGap;
  }

  const int16_t btnH = 44;
  const int16_t barY = contentBottomY(board) - btnH - 4;

  if (hasPreview) {
    const int16_t previewY = y + 8;
    const int16_t previewH = barY - previewY - 14;
    if (previewH >= 120) {
      drawPickerPreviewBox(board, g_picker_kind, g_selected_idx, previewY, previewH);
    }
  }

  gfx.setTextSize(2);
  auto drawBtn = [&](int16_t bx, int16_t bw, const char* txt, int hitId, bool primary) {
    if (primary) {
      gfx.fillRect(bx, barY, bw, btnH, kColorBlack);
      gfx.setTextColor(kColorWhite);
    } else {
      gfx.fillRect(bx, barY, bw, btnH, kColorWhite);
      gfx.drawRect(bx, barY, bw, btnH, kColorBlack);
      gfx.setTextColor(kColorBlack);
    }
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(txt, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(bx + (bw - static_cast<int16_t>(tw)) / 2, barY + 14);
    gfx.print(txt);
    gfx.setTextColor(kColorBlack);
    registerRectHitBox(bx, barY, bw, btnH, hitId);
  };

  if (hasPreview) {
    const int16_t bw = (w - 32 - 12) / 2;
    drawBtn(16, bw, "Cancel", kHitPickerCancel, false);
    drawBtn(16 + bw + 12, bw, "Save", kHitPickerSave, true);
    drawFooter(board, "Tap option to preview", "Tap Save / OK to apply");
  } else if (pageCount > 1) {
    const int16_t bw = (w - 32 - 20) / 3;
    drawBtn(16, bw, "< Prev", kHitPickerPrev, false);
    drawBtn(16 + bw + 10, bw, "Cancel", kHitPickerCancel, false);
    drawBtn(16 + (bw + 10) * 2, bw, "Next >", kHitPickerNext, false);
    drawFooter(board, "Tap option to apply", "Swipe L/R: page  Hold UP: back");
  } else {
    drawBtn(16, w - 32, "Cancel", kHitPickerCancel, false);
    drawFooter(board, "Tap / OK: apply", "Swipe right / Hold UP: cancel");
  }
}

// --- Profiles Screens ---

size_t profileListSlotIds(uint8_t outIds[kMaxProfiles]) {
  ProfileRoster r;
  ProfileStore::loadRoster(r);
  size_t n = 0;
  for (size_t i = 0; i < kMaxProfiles; ++i) {
    if (r.slots[i].used) {
      outIds[n++] = r.slots[i].id;
    }
  }
  return n;
}

size_t profileSettingsItemCount() {
  uint8_t ids[kMaxProfiles];
  const size_t n = profileListSlotIds(ids);
  const size_t addRow = (n < kMaxProfiles) ? 1 : 0;
  return n + addRow + 1;  // profiles + optional "+ Add Profile" + Back
}

void drawProfileSettings(BoardHal& board) {
  ProfileRoster r;
  ProfileStore::loadRoster(r);
  uint8_t ids[kMaxProfiles];
  const size_t n = profileListSlotIds(ids);
  const bool canAdd = (n < kMaxProfiles);

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Profiles");

  int16_t y = 80;

  for (size_t i = 0; i < n; ++i) {
    const UserProfile& p = r.slots[ids[i]];
    const bool isActive = (p.id == r.active_id);
    y += drawRow(board, y, p.name, isActive ? "Active" : ">", g_selected_idx == i, i) + kRowGap;
  }

  size_t curIdx = n;
  if (canAdd) {
    y += 8;
    y += drawRow(board, y, "+ Add Profile", "", g_selected_idx == curIdx, curIdx) + kRowGap;
    ++curIdx;
  }

  y += 8;
  drawRow(board, y, "Back", "<", g_selected_idx == curIdx, curIdx);

  drawFooter(board, "Tap profile to switch/edit", "Swipe right / Hold UP: back");
}

size_t profileDetailItemCount() {
  // Slot 0 cannot be deleted: Switch, Rename, Back (3); others: Switch, Rename, Delete, Back (4).
  return (g_profile_detail_id == 0) ? 3 : 4;
}

void drawProfileDetail(BoardHal& board) {
  ProfileRoster r;
  ProfileStore::loadRoster(r);
  const UserProfile& p = r.slots[g_profile_detail_id % kMaxProfiles];
  const bool isActive = (p.id == r.active_id);

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, p.name);

  int16_t y = 84;

  y += drawRow(board, y, isActive ? "Active Profile" : "Switch to Profile",
               isActive ? "*" : ">", g_selected_idx == 0, 0) + kRowGap;
  y += drawRow(board, y, "Rename", ">", g_selected_idx == 1, 1) + kRowGap;

  size_t backIdx = 2;
  if (g_profile_detail_id > 0) {
    y += drawRow(board, y, "Delete Profile", "!", g_selected_idx == 2, 2) + kRowGap;
    backIdx = 3;
  }

  drawRow(board, y, "Back", "<", g_selected_idx == backIdx, backIdx);

  drawFooter(board, "Tap / OK: select", "Swipe right / Hold UP: back");
}

// --- Wi-Fi Screens ---

constexpr size_t kWifiSettingsItemCount = 6;

void drawWifiSettings(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Wi-Fi");

  int16_t y = 70;
  gfx.drawRect(16, y, w - 32, 62, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(28, y + 12);
  if (WiFi.status() == WL_CONNECTED) {
    char cbuf[48];
    std::snprintf(cbuf, sizeof(cbuf), "Connected: %.24s", WiFi.SSID().c_str());
    gfx.print(cbuf);
  } else if (g_settings.saved_wifi_count == 0) {
    gfx.print("Saved: (none)");
  } else if (g_settings.saved_wifi_count == 1) {
    gfx.print("Saved: ");
    gfx.print(g_settings.saved_wifi[0].ssid);
  } else {
    char sbuf[40];
    std::snprintf(sbuf, sizeof(sbuf), "Saved: %u networks",
                  static_cast<unsigned>(g_settings.saved_wifi_count));
    gfx.print(sbuf);
  }
  if (g_notice[0] != '\0') {
    gfx.setCursor(28, y + 38);
    gfx.print(g_notice);
  }
  y += 78;

  const MenuRow rows[] = {
      {"Scan Networks",         ">", 0},
      {"Saved Networks",        ">", 1},
      {"Keep Wi-Fi On",         g_settings.keep_wifi_on ? "ON" : "OFF", 2},
      {"Bluetooth (BLE)",       !g_settings.ble_enabled ? "OFF" : (BleService::isConnected() ? "Connected" : "ON"), 3},
      {"Connect Mode (Web UI)", ">", 4},
      {"Back",                  "<", 5},
  };
  drawScrollableRows(board, y, rows, 6);

  drawFooter(board,
             (6 > g_last_list_visible) ? "Tap: select | Swipe U/D: scroll" : "Tap / OK: select",
             "Swipe right / Hold UP: back");
}

size_t wifiSavedItemCount() {
  return static_cast<size_t>(g_settings.saved_wifi_count) + 1;  // saved SSIDs + Back
}

void drawWifiSaved(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Saved Networks");

  int16_t y = 76;

  if (g_settings.saved_wifi_count == 0) {
    gfx.drawRect(16, y, w - 32, 52, kColorBlack);
    gfx.setTextColor(kColorBlack);
    gfx.setTextSize(2);
    gfx.setCursor(28, y + 18);
    gfx.print("No saved Wi-Fi networks.");
    y += 66;
  } else {
    for (uint8_t i = 0; i < g_settings.saved_wifi_count; ++i) {
      y += drawRow(board, y, g_settings.saved_wifi[i].ssid, "Forget", g_selected_idx == i, i) + kRowGap;
    }
    y += 8;
  }

  const size_t backIdx = static_cast<size_t>(g_settings.saved_wifi_count);
  drawRow(board, y, "Back", "<", g_selected_idx == backIdx, backIdx);

  drawFooter(board, "Tap network to forget", "Swipe right / Hold UP: back");
}

void scanWifiNetworks(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  board.clearBuffer();
  drawHeader(board, "Wi-Fi Scan");
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(24, 120);
  gfx.print("Scanning 2.4 GHz Wi-Fi...");
  board.refresh(false);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(80);
  const int found = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/false);

  g_wifi_count = 0;
  for (int i = 0; i < found; ++i) {
    const String ssid = WiFi.SSID(i);
    if (ssid.isEmpty()) continue;
    const int32_t rssi = WiFi.RSSI(i);
    const bool isOpen = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);

    // Deduplicate by SSID keeping strongest signal.
    bool dup = false;
    for (size_t j = 0; j < g_wifi_count; ++j) {
      if (std::strcmp(g_wifi_list[j].ssid, ssid.c_str()) == 0) {
        if (rssi > g_wifi_list[j].rssi) {
          g_wifi_list[j].rssi = rssi;
        }
        dup = true;
        break;
      }
    }
    if (!dup && g_wifi_count < kMaxWifiNetworks) {
      std::strncpy(g_wifi_list[g_wifi_count].ssid, ssid.c_str(),
                   sizeof(g_wifi_list[g_wifi_count].ssid) - 1);
      g_wifi_list[g_wifi_count].ssid[sizeof(g_wifi_list[g_wifi_count].ssid) - 1] = '\0';
      g_wifi_list[g_wifi_count].rssi    = rssi;
      g_wifi_list[g_wifi_count].is_open = isOpen;
      ++g_wifi_count;
    }
  }
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
}

size_t wifiScanItemCount() {
  return g_wifi_count + 2;  // networks + Rescan + Back
}

void drawKeyIcon(Adafruit_GFX& gfx, int16_t x, int16_t cy) {
  // Key bow (ring) on left + horizontal shaft + two teeth
  gfx.drawCircle(x + 5, cy, 5, kColorBlack);
  gfx.drawCircle(x + 5, cy, 4, kColorBlack);
  gfx.fillRect(x + 10, cy - 1, 13, 3, kColorBlack);
  gfx.fillRect(x + 16, cy + 2, 2, 4, kColorBlack);
  gfx.fillRect(x + 20, cy + 2, 2, 5, kColorBlack);
}

void drawWifiSignalBars(Adafruit_GFX& gfx, int16_t x, int16_t bottomY, int32_t rssi) {
  int bars = 1;
  if (rssi >= -55)      bars = 4;
  else if (rssi >= -67) bars = 3;
  else if (rssi >= -78) bars = 2;
  for (int b = 0; b < 4; ++b) {
    const int16_t bh = 5 + b * 4;
    const int16_t bx = x + b * 6;
    const int16_t by = bottomY - bh;
    if (b < bars) {
      gfx.fillRect(bx, by, 4, bh, kColorBlack);
    } else {
      gfx.drawRect(bx, by, 4, bh, kColorBlack);
    }
  }
}

void drawWifiScan(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Select Wi-Fi");

  int16_t y = 72;

  MenuRow rows[kMaxWifiNetworks + 2];
  size_t count = 0;
  for (size_t i = 0; i < g_wifi_count; ++i) {
    rows[count++] = MenuRow{g_wifi_list[i].ssid, "", i};
  }
  rows[count++] = MenuRow{"Rescan", ">", g_wifi_count};
  rows[count++] = MenuRow{"Back", "<", g_wifi_count + 1};

  const int16_t botY = contentBottomY(board);
  const size_t visible = rowsPerPage(board, y);
  const size_t start = scrollWindowStart(g_selected_idx, count, visible);
  const size_t end = (start + visible < count) ? (start + visible) : count;
  g_last_list_total = count;
  g_last_list_visible = visible;

  if (g_wifi_count == 0) {
    gfx.drawRect(16, y, w - 32, 52, kColorBlack);
    gfx.setTextColor(kColorBlack);
    gfx.setTextSize(2);
    gfx.setCursor(28, y + 18);
    gfx.print("No 2.4 GHz networks found.");
    y += 62;
  }

  for (size_t i = start; i < end; ++i) {
    if (y + uiRowHeight() > botY) break;
    if (rows[i].idx < g_wifi_count) {
      const int16_t rh = drawRow(board, y, rows[i].left, "", g_selected_idx == rows[i].idx, rows[i].idx, 76);
      const int16_t cy = y + rh / 2;
      drawWifiSignalBars(gfx, w - 50, cy + 8, g_wifi_list[rows[i].idx].rssi);
      if (!g_wifi_list[rows[i].idx].is_open) {
        drawKeyIcon(gfx, w - 84, cy);
      }
      y += rh + kRowGap;
    } else {
      y += drawRow(board, y, rows[i].left, rows[i].right, g_selected_idx == rows[i].idx, rows[i].idx) + kRowGap;
    }
  }
  drawScrollbar(board, 72, botY, count, start, visible);

  drawFooter(board,
             (count > visible) ? "Tap: connect | Swipe U/D: scroll" : "Tap network to connect",
             "Swipe right / Hold UP: back");
}

// --- Apps Settings & Uninstall Screens ---

size_t appSettingsItemCount() {
  return g_registry.count() + 1;  // installed apps + Back
}

void formatAppVersion(const char* ver, char* out, size_t len) {
  if (ver == nullptr || ver[0] == '\0') {
    std::snprintf(out, len, "v?");
  } else if (ver[0] == 'v' || ver[0] == 'V') {
    std::snprintf(out, len, "%s", ver);
  } else {
    std::snprintf(out, len, "v%s", ver);
  }
}

void drawAppSettings(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Apps");

  static char verBufs[20][24];
  MenuRow rows[21];
  size_t count = 0;
  for (size_t i = 0; i < g_registry.count() && count < 20; ++i) {
    const AppEntry& app = g_registry.at(i);
    formatAppVersion(app.version, verBufs[count], sizeof(verBufs[count]));
    rows[count] = MenuRow{app.name, app.compatible ? verBufs[count] : "!", i};
    ++count;
  }
  rows[count++] = MenuRow{"Back", "<", g_registry.count()};
  drawScrollableRows(board, 72, rows, count);

  drawFooter(board,
             (count > g_last_list_visible) ? "Tap: info | Swipe U/D: scroll" : "Tap app for info / remove",
             "Swipe right / Hold UP: back");
}

constexpr size_t kAppDetailItemCount = 2;  // Remove App, Back

void drawAppDetail(BoardHal& board) {
  if (g_app_detail_idx >= g_registry.count()) {
    g_screen = OsScreen::AppSettings;
    g_selected_idx = 0;
    drawAppSettings(board);
    return;
  }
  const AppEntry& app = g_registry.at(g_app_detail_idx);
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, app.name);

  char verBuf[24];
  formatAppVersion(app.version, verBuf, sizeof(verBuf));

  int16_t y = 72;
  const int16_t cardH = 112;
  gfx.drawRect(16, y, w - 32, cardH, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);

  char line[80];
  std::snprintf(line, sizeof(line), "Version: %s", verBuf);
  gfx.setCursor(28, y + 14);
  gfx.print(line);

  std::snprintf(line, sizeof(line), "ID: %.32s", app.id);
  gfx.setCursor(28, y + 46);
  gfx.print(line);

  std::snprintf(line, sizeof(line), "Status: %s",
                app.compatible ? "Compatible" : app.incompat_msg);
  gfx.setCursor(28, y + 78);
  gfx.print(line);

  y += cardH + 20;

  y += drawRow(board, y, "Remove App", "!", g_selected_idx == 0, 0) + kRowGap;
  drawRow(board, y, "Back", "<", g_selected_idx == 1, 1);

  drawFooter(board, "Tap / OK: select", "Swipe right / Hold UP: back");
}

void connectAndSaveWifi(BoardHal& board, const char* ssid, const char* pass) {
  Adafruit_GFX& gfx = board.gfx();
  board.clearBuffer();
  drawHeader(board, "Wi-Fi");
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(24, 120);
  gfx.print("Connecting to ");
  gfx.print(ssid);
  gfx.print("...");
  board.refresh(false);

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < 10000u) {
    delay(100);
  }

  if (WiFi.status() == WL_CONNECTED) {
    const String ip = WiFi.localIP().toString();
    SettingsStore::upsertSavedWifi(g_settings, ssid, pass);
    SettingsStore::save(g_settings);
    SettingsStore::syncTimeViaNtp(board, g_settings, 3500);
    char msg[64];
    std::snprintf(msg, sizeof(msg), "Connected: %s", ip.c_str());
    setNotice(msg);
  } else {
    setNotice("Connect failed (check password)");
  }

  if (!g_settings.keep_wifi_on) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

bool showConfirmDialog(BoardHal& board, const char* title,
                       const char* line1, const char* line2,
                       const char* confirmLabel) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t sw = static_cast<int16_t>(board.screenWidth());
  const int16_t sh = static_cast<int16_t>(board.screenHeight());
  const int16_t mw = sw - 64;
  const int16_t mh = 240;
  const int16_t mx = 32;
  const int16_t my = (sh - mh) / 2;
  const int16_t btnY = my + mh - 66;
  const int16_t btnH = 48;
  const int16_t btnW = (mw - 44) / 2;
  const int16_t cancelX = mx + 16;
  const int16_t okX = cancelX + btnW + 12;

  bool confirmSel = false;  // Default to Cancel for safety

  auto drawDlg = [&]() {
    gfx.fillRect(mx - 4, my - 4, mw + 8, mh + 8, kColorWhite);
    gfx.drawRect(mx, my, mw, mh, kColorBlack);
    gfx.drawRect(mx + 1, my + 1, mw - 2, mh - 2, kColorBlack);
    gfx.drawRect(mx + 2, my + 2, mw - 4, mh - 4, kColorBlack);

    gfx.fillRect(mx, my, mw, 46, kColorBlack);
    gfx.setTextColor(kColorWhite);
    gfx.setTextSize(2);
    gfx.setCursor(mx + 16, my + 15);
    gfx.print(title ? title : "Confirm");
    gfx.setTextColor(kColorBlack);

    if (line1 != nullptr && line1[0] != '\0') {
      gfx.setCursor(mx + 18, my + 68);
      gfx.print(line1);
    }
    if (line2 != nullptr && line2[0] != '\0') {
      gfx.setCursor(mx + 18, my + 100);
      gfx.print(line2);
    }

    auto drawBtn = [&](int16_t bx, const char* lbl, bool sel, bool primary) {
      if (primary) {
        gfx.fillRect(bx, btnY, btnW, btnH, kColorBlack);
        gfx.setTextColor(kColorWhite);
      } else {
        gfx.fillRect(bx, btnY, btnW, btnH, kColorWhite);
        gfx.drawRect(bx, btnY, btnW, btnH, kColorBlack);
        gfx.setTextColor(kColorBlack);
      }
      if (sel) {
        gfx.drawRect(bx - 2, btnY - 2, btnW + 4, btnH + 4, kColorBlack);
      }
      gfx.setTextSize(2);
      int16_t x1 = 0, y1 = 0;
      uint16_t tw = 0, th = 0;
      gfx.getTextBounds(lbl, 0, 0, &x1, &y1, &tw, &th);
      gfx.setCursor(bx + (btnW - static_cast<int16_t>(tw)) / 2, btnY + 16);
      gfx.print(lbl);
      gfx.setTextColor(kColorBlack);
    };

    drawBtn(cancelX, "Cancel", !confirmSel, false);
    drawBtn(okX, confirmLabel ? confirmLabel : "Confirm", confirmSel, true);
  };

  drawDlg();
  board.refresh(false);

  while (true) {
    const LogicalEvent ev = board.pollEvent();
    if (ev == LogicalEvent::Back) {
      return false;
    }
    if (ev == LogicalEvent::Up || ev == LogicalEvent::Down) {
      confirmSel = !confirmSel;
      drawDlg();
      board.refresh(false);
    } else if (ev == LogicalEvent::Confirm) {
      return confirmSel;
    }

    TouchEvent tev{};
    if (board.pollTouch(tev)) {
      if (tev.gesture == TouchGesture::SwipeRight) {
        return false;
      }
      if (tev.gesture == TouchGesture::Tap) {
        if (tev.y >= btnY && tev.y <= btnY + btnH) {
          if (tev.x >= cancelX && tev.x <= cancelX + btnW) {
            return false;
          }
          if (tev.x >= okX && tev.x <= okX + btnW) {
            return true;
          }
        }
        if (tev.x < mx || tev.x > mx + mw || tev.y < my || tev.y > my + mh) {
          return false;
        }
      }
    }
    board.waitForActivity(50);
  }
}

void renderCurrentScreen(BoardHal& board, bool forceFull = false) {
  g_last_list_total = 0;
  g_last_list_visible = 1;
  switch (g_screen) {
    case OsScreen::Settings:           drawSettings(board);           break;
    case OsScreen::DisplaySettings:    drawDisplaySettings(board);    break;
    case OsScreen::SleepPowerSettings: drawSleepPowerSettings(board); break;
    case OsScreen::ClockSettings:      drawClockSettings(board);      break;
    case OsScreen::ProfileSettings:    drawProfileSettings(board);    break;
    case OsScreen::ProfileDetail:      drawProfileDetail(board);      break;
    case OsScreen::WifiSettings:       drawWifiSettings(board);       break;
    case OsScreen::WifiScan:           drawWifiScan(board);           break;
    case OsScreen::WifiSaved:          drawWifiSaved(board);          break;
    case OsScreen::AppSettings:        drawAppSettings(board);        break;
    case OsScreen::AppDetail:          drawAppDetail(board);          break;
    case OsScreen::WallpaperSettings:  drawWallpaperSettings(board);  break;
    case OsScreen::OptionPicker:       drawOptionPicker(board);       break;
    case OsScreen::WallpaperPreview:
      clearHitBoxes();
      drawSleepWallpaper(board, g_settings.sleep_wallpaper,
                         nullptr, g_settings.sleep_wallpaper_file,
                         g_notice, sizeof(g_notice));
      break;
    case OsScreen::DeviceInfo:         drawDeviceInfo(board);         break;
    case OsScreen::Launcher:
    default:                           drawLauncher(board);           break;
  }
  board.refresh(forceFull);
}

void enterBaseOsSleep(BoardHal& board) {
  BootGuard::clearLastApp();
  BleService::stop();
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
  drawSleepWallpaper(board, g_settings.sleep_wallpaper,
                     nullptr, g_settings.sleep_wallpaper_file);
  board.refresh(true);
  Serial.println("[os] Entering deep sleep");
  Serial.flush();
  board.enterDeepSleep();
}

void enterBaseOsPowerOff(BoardHal& board) {
  BootGuard::clearLastApp();
  BleService::stop();
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
  drawSleepWallpaper(board, SleepWallpaperStyle::Minimal, "Powered Off - Hold OK to boot");
  board.refresh(true);
  Serial.println("[os] Powering off");
  Serial.flush();
  board.powerOff();
}

void enterBaseOsRestart(BoardHal& board) {
  BootGuard::clearLastApp();
  BleService::stop();
  drawSleepWallpaper(board, SleepWallpaperStyle::Minimal, "Restarting...");
  board.refresh(true);
  Serial.println("[os] Restarting");
  Serial.flush();
  delay(200);
  ESP.restart();
}

void showLoadingPopup(BoardHal& board, const char* title, const char* subtitle) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());
  const int16_t boxW = (w >= 400) ? 300 : static_cast<int16_t>(w - 64);
  const int16_t boxH = 98;
  const int16_t bx = (w - boxW) / 2;
  const int16_t by = (h - boxH) / 2;

  gfx.fillRect(bx + 4, by + 4, boxW, boxH, kColorBlack);
  gfx.fillRect(bx, by, boxW, boxH, kColorWhite);
  gfx.drawRect(bx, by, boxW, boxH, kColorBlack);
  gfx.drawRect(bx + 2, by + 2, boxW - 4, boxH - 4, kColorBlack);

  gfx.setTextColor(kColorBlack);
  gfx.setTextWrap(false);
  drawTruncatedCentered(gfx, bx + boxW / 2, by + 22, boxW - 24, title ? title : "Loading...", 3);
  if (subtitle != nullptr && subtitle[0] != '\0') {
    drawTruncatedCentered(gfx, bx + boxW / 2, by + 58, boxW - 24, subtitle, 2);
  }
  board.refresh(false);
}

void launchAppAndReturn(BoardHal& board, const AppEntry& app, PbWakeReason wakeReason) {
  if (wakeReason == PB_WAKE_LAUNCH) {
    showLoadingPopup(board, "Loading...", app.name);
  }
  BleService::stop();
  const AppRunResult res = AppRuntime::runApp(app, wakeReason);
  if (!res.launched && res.error_msg[0] != '\0') {
    setNotice(res.error_msg);
  } else {
    setNotice(nullptr);
  }
  if (g_settings.ble_enabled) {
    BleService::begin(board, g_settings, g_registry);
  }
  // Refresh Launcher cleanly when returning from an app.
  g_screen = OsScreen::Launcher;
  g_last_act_ms = millis();
  renderCurrentScreen(board, true);
}

void handleEvent(BoardHal& board, LogicalEvent ev) {
  if (ev == LogicalEvent::PowerSleep) {
    const PowerMenuResult res =
        showPowerMenu(board, g_settings, g_screen != OsScreen::Launcher);
    if (res.action == PowerAction::GoToLauncher) {
      g_screen = OsScreen::Launcher;
      g_selected_idx = 0;
      renderCurrentScreen(board, true);
    } else if (res.action == PowerAction::Sleep) {
      enterBaseOsSleep(board);
    } else if (res.action == PowerAction::PowerOff) {
      enterBaseOsPowerOff(board);
    } else if (res.action == PowerAction::Restart) {
      enterBaseOsRestart(board);
    } else if (res.action == PowerAction::SwitchProfile) {
      if (ProfileStore::switchProfile(res.profile_id, g_settings)) {
        AppRuntime::syncSettings(g_settings);
        g_screen = OsScreen::Launcher;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }
  if (ev == LogicalEvent::PowerOff) {
    enterBaseOsPowerOff(board);
    return;
  }

  // Clear one-shot notice banners on the next user interaction.
  setNotice(nullptr);

  if (g_screen == OsScreen::Launcher) {
    const size_t total = launcherItemCount();
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      renderCurrentScreen(board, true);  // Force full clear on Launcher
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx < g_registry.count()) {
        launchAppAndReturn(board, g_registry.at(g_selected_idx), PB_WAKE_LAUNCH);
      } else {
        g_screen = OsScreen::Settings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::Settings) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kSettingsItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kSettingsItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Launcher;
      g_selected_idx = g_registry.count();
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          g_screen = OsScreen::DisplaySettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 1:
          g_screen = OsScreen::SleepPowerSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 2:
          g_screen = OsScreen::ClockSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 3:
          g_screen = OsScreen::ProfileSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 4:
          g_screen = OsScreen::WifiSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 5:
          g_screen = OsScreen::AppSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 6:
          if (!board.isSdMounted()) {
            board.mountSd();
          }
          g_registry.scan(board);
          break;
        case 7:
          g_screen = OsScreen::DeviceInfo;
          forceFull = true;
          break;
        case 8:
          g_screen = OsScreen::Launcher;
          g_selected_idx = g_registry.count();
          forceFull = true;
          break;
      }
      renderCurrentScreen(board, forceFull);
    }
    return;
  }

  if (g_screen == OsScreen::DisplaySettings) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kDisplayItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kDisplayItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 0;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          openOptionPicker(PickerKind::LauncherMode, OsScreen::DisplaySettings, 0);
          forceFull = true;
          break;
        case 1:
          openOptionPicker(PickerKind::DisplaySize, OsScreen::DisplaySettings, 1);
          forceFull = true;
          break;
        case 2:
          openOptionPicker(PickerKind::FontSize, OsScreen::DisplaySettings, 2);
          forceFull = true;
          break;
        case 3:
          openOptionPicker(PickerKind::Rotation, OsScreen::DisplaySettings, 3);
          forceFull = true;
          break;
        case 4:
          g_screen = OsScreen::Settings;
          g_selected_idx = 0;
          forceFull = true;
          break;
      }
      renderCurrentScreen(board, forceFull);
    }
    return;
  }

  if (g_screen == OsScreen::SleepPowerSettings) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kSleepPowerItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kSleepPowerItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 1;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          openOptionPicker(PickerKind::Timeout, OsScreen::SleepPowerSettings, 0);
          forceFull = true;
          break;
        case 1:
          g_wallpaper_count = listCustomWallpapers(board, g_wallpapers, kMaxWallpapers);
          g_screen = OsScreen::WallpaperSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 2:
          g_screen = OsScreen::Settings;
          g_selected_idx = 1;
          forceFull = true;
          break;
      }
      renderCurrentScreen(board, forceFull);
    }
    return;
  }

  if (g_screen == OsScreen::ClockSettings) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kClockItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kClockItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 2;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          openOptionPicker(PickerKind::Timezone, OsScreen::ClockSettings, 0);
          forceFull = true;
          break;
        case 1:
          openOptionPicker(PickerKind::ClockFormat, OsScreen::ClockSettings, 1);
          forceFull = true;
          break;
        case 2:
          syncClockFromWifi(board);
          forceFull = true;
          break;
        case 3:
          adjustRtcSeconds(board, 3600);
          break;
        case 4:
          adjustRtcSeconds(board, -3600);
          break;
        case 5:
          adjustRtcSeconds(board, 60);
          break;
        case 6:
          adjustRtcSeconds(board, -60);
          break;
        case 7:
          g_screen = OsScreen::Settings;
          g_selected_idx = 2;
          forceFull = true;
          break;
      }
      renderCurrentScreen(board, forceFull);
    }
    return;
  }

  if (g_screen == OsScreen::WallpaperSettings) {
    const size_t total = wallpaperItemCount();
    const size_t backIdx = 2 + g_wallpaper_count;
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::SleepPowerSettings;
      g_selected_idx = 1;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx == 0) {
        openOptionPicker(PickerKind::WallpaperStyle, OsScreen::WallpaperSettings, 0);
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == 1) {
        g_screen = OsScreen::WallpaperPreview;
        renderCurrentScreen(board, true);
      } else if (g_selected_idx >= 2 && g_selected_idx < backIdx) {
        const size_t wpIdx = g_selected_idx - 2;
        std::strncpy(g_settings.sleep_wallpaper_file, g_wallpapers[wpIdx].name,
                     sizeof(g_settings.sleep_wallpaper_file) - 1);
        g_settings.sleep_wallpaper_file[sizeof(g_settings.sleep_wallpaper_file) - 1] = '\0';
        g_settings.sleep_wallpaper = SleepWallpaperStyle::Custom;
        SettingsStore::save(g_settings);
        renderCurrentScreen(board, false);
      } else {
        g_screen = OsScreen::SleepPowerSettings;
        g_selected_idx = 1;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::WallpaperPreview) {
    g_screen = OsScreen::WallpaperSettings;
    g_selected_idx = 1;
    renderCurrentScreen(board, true);
    return;
  }

  if (g_screen == OsScreen::OptionPicker) {
    const size_t total = pickerOptionCount(g_picker_kind);
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = g_picker_return_screen;
      g_selected_idx = g_picker_return_idx;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      applyPickerSelection(g_picker_kind, g_selected_idx);
      g_screen = g_picker_return_screen;
      g_selected_idx = g_picker_return_idx;
      renderCurrentScreen(board, true);
    }
    return;
  }

  if (g_screen == OsScreen::ProfileSettings) {
    uint8_t ids[kMaxProfiles];
    const size_t n = profileListSlotIds(ids);
    const bool canAdd = (n < kMaxProfiles);
    const size_t total = profileSettingsItemCount();
    const size_t addIdx = canAdd ? n : SIZE_MAX;
    const size_t backIdx = total - 1;

    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 3;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx < n) {
        g_profile_detail_id = ids[g_selected_idx];
        g_screen = OsScreen::ProfileDetail;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == addIdx) {
        char nameBuf[21] = {};
        if (showTouchKeyboard(board, "New Profile Name", "", nameBuf, sizeof(nameBuf))) {
          uint8_t newId = 0;
          if (ProfileStore::createProfile(nameBuf, newId)) {
            ProfileStore::switchProfile(newId, g_settings);
            AppRuntime::syncSettings(g_settings);
          }
        }
        g_screen = OsScreen::ProfileSettings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == backIdx) {
        g_screen = OsScreen::Settings;
        g_selected_idx = 3;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::ProfileDetail) {
    const size_t total = profileDetailItemCount();
    const size_t backIdx = total - 1;
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::ProfileSettings;
      g_selected_idx = 0;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx == 0) {
        if (ProfileStore::switchProfile(g_profile_detail_id, g_settings)) {
          AppRuntime::syncSettings(g_settings);
        }
        g_screen = OsScreen::ProfileSettings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == 1) {
        char curName[21] = {};
        ProfileStore::activeProfileName(g_profile_detail_id, curName, sizeof(curName));
        char newName[21] = {};
        if (showTouchKeyboard(board, "Rename Profile", curName, newName, sizeof(newName))) {
          ProfileStore::renameProfile(g_profile_detail_id, newName);
        }
        renderCurrentScreen(board, true);
      } else if (g_profile_detail_id > 0 && g_selected_idx == 2) {
        char curName[21] = {};
        ProfileStore::activeProfileName(g_profile_detail_id, curName, sizeof(curName));
        if (showConfirmDialog(board, "Delete Profile?", "Remove profile:", curName, "Delete")) {
          ProfileStore::deleteProfile(g_profile_detail_id, g_settings);
          AppRuntime::syncSettings(g_settings);
          g_screen = OsScreen::ProfileSettings;
          g_selected_idx = 0;
        }
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == backIdx) {
        g_screen = OsScreen::ProfileSettings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::WifiSettings) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kWifiSettingsItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kWifiSettingsItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 4;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      switch (g_selected_idx) {
        case 0:
          scanWifiNetworks(board);
          g_screen = OsScreen::WifiScan;
          g_selected_idx = 0;
          renderCurrentScreen(board, true);
          break;
        case 1:
          g_screen = OsScreen::WifiSaved;
          g_selected_idx = 0;
          renderCurrentScreen(board, true);
          break;
        case 2:
          g_settings.keep_wifi_on = !g_settings.keep_wifi_on;
          SettingsStore::save(g_settings);
          AppRuntime::syncSettings(g_settings);
          if (g_settings.keep_wifi_on) {
            if (g_settings.saved_wifi_count > 0 && WiFi.status() != WL_CONNECTED) {
              setNotice("Connecting Wi-Fi...");
              renderCurrentScreen(board, false);
              if (SettingsStore::connectBestSavedWifi(g_settings, 10000u)) {
                char msg[64];
                std::snprintf(msg, sizeof(msg), "Connected: %s", WiFi.localIP().toString().c_str());
                setNotice(msg);
              } else {
                WiFi.mode(WIFI_OFF);
                setNotice("Will connect when in range");
              }
            }
          } else if (WiFi.getMode() != WIFI_OFF) {
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            setNotice("Wi-Fi disconnected");
          }
          renderCurrentScreen(board, true);
          break;
        case 3:
          g_settings.ble_enabled = !g_settings.ble_enabled;
          SettingsStore::save(g_settings);
          if (g_settings.ble_enabled) {
            BleService::begin(board, g_settings, g_registry);
            setNotice("Bluetooth enabled");
          } else {
            BleService::stop();
            setNotice("Bluetooth disabled");
          }
          renderCurrentScreen(board, true);
          break;
        case 4:
          BleService::stop();
          ConnectMode::run(board, g_settings, g_registry);
          if (g_settings.ble_enabled) {
            BleService::begin(board, g_settings, g_registry);
          }
          g_screen = OsScreen::WifiSettings;
          g_selected_idx = 4;
          g_last_act_ms = millis();
          renderCurrentScreen(board, true);
          break;
        case 5:
          g_screen = OsScreen::Settings;
          g_selected_idx = 4;
          renderCurrentScreen(board, true);
          break;
      }
    }
    return;
  }

  if (g_screen == OsScreen::WifiSaved) {
    const size_t total = wifiSavedItemCount();
    const size_t backIdx = static_cast<size_t>(g_settings.saved_wifi_count);
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::WifiSettings;
      g_selected_idx = 1;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx < backIdx) {
        char ssidCopy[33] = {};
        std::strncpy(ssidCopy, g_settings.saved_wifi[g_selected_idx].ssid, sizeof(ssidCopy) - 1);
        if (showConfirmDialog(board, "Forget Wi-Fi?",
                              "Remove saved network:", ssidCopy, "Forget")) {
          SettingsStore::removeSavedWifi(g_settings, ssidCopy);
          SettingsStore::save(g_settings);
          if (g_selected_idx >= wifiSavedItemCount()) {
            g_selected_idx = 0;
          }
        }
        renderCurrentScreen(board, true);
      } else {
        g_screen = OsScreen::WifiSettings;
        g_selected_idx = 1;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::WifiScan) {
    const size_t total = wifiScanItemCount();
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::WifiSettings;
      g_selected_idx = 0;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx < g_wifi_count) {
        const ScannedWifi& net = g_wifi_list[g_selected_idx];
        char passBuf[65] = {};
        bool proceed = true;
        const char* savedPass = SettingsStore::findSavedWifiPass(g_settings, net.ssid);
        if (savedPass != nullptr) {
          std::strncpy(passBuf, savedPass, sizeof(passBuf) - 1);
        } else if (!net.is_open) {
          char kbTitle[48];
          std::snprintf(kbTitle, sizeof(kbTitle), "Pass: %s", net.ssid);
          proceed = showTouchKeyboard(board, kbTitle, "", passBuf, sizeof(passBuf), false);
        }
        if (proceed) {
          connectAndSaveWifi(board, net.ssid, passBuf);
          g_screen = OsScreen::WifiSettings;
          g_selected_idx = 0;
        }
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == g_wifi_count) {
        scanWifiNetworks(board);
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else {
        g_screen = OsScreen::WifiSettings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::AppSettings) {
    const size_t total = appSettingsItemCount();
    const size_t backIdx = g_registry.count();
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (total - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % total;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 5;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx < backIdx) {
        g_app_detail_idx = g_selected_idx;
        g_screen = OsScreen::AppDetail;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else {
        g_screen = OsScreen::Settings;
        g_selected_idx = 5;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::AppDetail) {
    if (ev == LogicalEvent::Up) {
      g_selected_idx = (g_selected_idx == 0) ? (kAppDetailItemCount - 1) : (g_selected_idx - 1);
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Down) {
      g_selected_idx = (g_selected_idx + 1) % kAppDetailItemCount;
      renderCurrentScreen(board);
    } else if (ev == LogicalEvent::Back) {
      g_screen = OsScreen::AppSettings;
      g_selected_idx = (g_app_detail_idx < g_registry.count()) ? g_app_detail_idx : 0;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx == 0 && g_app_detail_idx < g_registry.count()) {
        const AppEntry appCopy = g_registry.at(g_app_detail_idx);
        if (showConfirmDialog(board, "Remove App?", "Uninstall from Sticky:",
                              appCopy.name, "Remove")) {
          char appDir[96];
          std::snprintf(appDir, sizeof(appDir), "/apps/%s", appCopy.id);
          bool removed = AppInstaller::removeRecursive(board, appDir);
          if (!removed && appCopy.elf_path[0] != '\0') {
            removed = AppInstaller::removeRecursive(board, appCopy.elf_path);
          }
          g_registry.scan(board);
          g_screen = OsScreen::AppSettings;
          g_selected_idx = 0;
        }
        renderCurrentScreen(board, true);
      } else {
        g_screen = OsScreen::AppSettings;
        g_selected_idx = (g_app_detail_idx < g_registry.count()) ? g_app_detail_idx : 0;
        renderCurrentScreen(board, true);
      }
    }
    return;
  }

  if (g_screen == OsScreen::DeviceInfo) {
    if (ev == LogicalEvent::Confirm || ev == LogicalEvent::Back) {
      g_screen = OsScreen::Settings;
      g_selected_idx = 7;
      renderCurrentScreen(board, true);
    }
  }
}

void handleTouch(BoardHal& board, const TouchEvent& tev) {
  if (g_screen == OsScreen::OptionPicker &&
      (tev.gesture == TouchGesture::SwipeLeft || tev.gesture == TouchGesture::SwipeRight)) {
    const size_t total = pickerOptionCount(g_picker_kind);
    const size_t perPage = pickerPerPage(board);
    const size_t pageCount = (total + perPage - 1) / perPage;
    if (pageCount > 1) {
      const size_t curPage = g_selected_idx / perPage;
      const size_t nextPage = (tev.gesture == TouchGesture::SwipeLeft)
                                  ? ((curPage + 1) % pageCount)
                                  : ((curPage == 0) ? (pageCount - 1) : (curPage - 1));
      g_selected_idx = nextPage * perPage;
      renderCurrentScreen(board, false);
      return;
    }
  }

  if ((tev.gesture == TouchGesture::SwipeUp || tev.gesture == TouchGesture::SwipeDown) &&
      g_last_list_total > g_last_list_visible && g_last_list_visible > 0) {
    if (tev.gesture == TouchGesture::SwipeUp) {
      const size_t next = g_selected_idx + g_last_list_visible;
      g_selected_idx = (next < g_last_list_total) ? next : (g_last_list_total - 1);
    } else {
      g_selected_idx = (g_selected_idx > g_last_list_visible)
                           ? (g_selected_idx - g_last_list_visible)
                           : 0;
    }
    renderCurrentScreen(board, false);
    return;
  }

  if (g_screen == OsScreen::Launcher &&
      g_settings.launcher_mode != LauncherViewMode::List &&
      (tev.gesture == TouchGesture::SwipeUp || tev.gesture == TouchGesture::SwipeDown)) {
    const size_t total = launcherItemCount();
    const size_t perPage = launcherPerPage(board, 72);
    const size_t pageCount = (total + perPage - 1) / perPage;
    if (pageCount > 1) {
      const size_t curPage = g_selected_idx / perPage;
      const size_t nextPage = (tev.gesture == TouchGesture::SwipeUp)
                                  ? ((curPage + 1) % pageCount)
                                  : ((curPage == 0) ? (pageCount - 1) : (curPage - 1));
      g_selected_idx = nextPage * perPage;
      renderCurrentScreen(board, false);
    }
    return;
  }

  if (tev.gesture == TouchGesture::SwipeRight) {
    if (g_screen != OsScreen::Launcher) {
      handleEvent(board, LogicalEvent::Back);
    }
    return;
  }

  if (tev.gesture == TouchGesture::Tap) {
    if (g_screen == OsScreen::WallpaperPreview) {
      handleEvent(board, LogicalEvent::Back);
      return;
    }
    const int hitIdx = findHitBox(tev.x, tev.y);
    if (g_screen == OsScreen::DeviceInfo) {
      if (hitIdx == kHitTestBuzzer) {
        board.buzzerTone(2600, 120, 60);
        return;
      }
      if (hitIdx == kHitRefreshInfo) {
        renderCurrentScreen(board, false);
        return;
      }
      handleEvent(board, LogicalEvent::Back);
      return;
    }
    if (hitIdx == kHitPickerCancel) {
      handleEvent(board, LogicalEvent::Back);
      return;
    }
    if (hitIdx == kHitPickerSave) {
      handleEvent(board, LogicalEvent::Confirm);
      return;
    }
    if (hitIdx == kHitPickerPrev || hitIdx == kHitPickerNext) {
      const size_t total = pickerOptionCount(g_picker_kind);
      const size_t perPage = pickerPerPage(board);
      const size_t pageCount = (total + perPage - 1) / perPage;
      const size_t curPage = g_selected_idx / perPage;
      const size_t nextPage = (hitIdx == kHitPickerNext)
                                  ? ((curPage + 1) % pageCount)
                                  : ((curPage == 0) ? (pageCount - 1) : (curPage - 1));
      g_selected_idx = nextPage * perPage;
      renderCurrentScreen(board, false);
      return;
    }
    if (hitIdx >= 0) {
      g_selected_idx = static_cast<size_t>(hitIdx);
      if (g_screen == OsScreen::OptionPicker && pickerHasPreview(g_picker_kind)) {
        // Preview the selected option without saving until the user taps Save / OK.
        renderCurrentScreen(board, false);
      } else {
        handleEvent(board, LogicalEvent::Confirm);
      }
    }
  }
}

}  // namespace

void setup() {
  Serial.setRxBufferSize(4608);
  Serial.begin(115200);
  BoardHal& board = getBoard();
  board.init();

  const uint32_t start = millis();
  while (!Serial && (millis() - start) < 800) {
    delay(10);
  }

  Serial.println();
  Serial.printf("=== pocket-buddy Base OS v%s (%s) ===\n",
                PB_FIRMWARE_VERSION, OtaUpdater::runningSlotLabel());

  // Hardware & display are up; commit any pending OTA image so bootloader won't roll back.
  OtaUpdater::markBootValidIfPending();

  SettingsStore::load(g_settings);
  if (g_settings.rotation_mode == RotationMode::Auto) {
    board.setAutoRotation(true);
    board.setImuEnabled(true);
  } else {
    board.setAutoRotation(false);
    board.setRotation(static_cast<uint8_t>(g_settings.rotation_mode));
  }
  const bool hadCrashLoop = BootGuard::checkCrashLoop();

  if (board.mountSd()) {
    g_registry.scan(board);
  }
  Serial.printf("[os] SD=%s, apps=%u, timeout=%us, ui_font=%s, wallpaper=%s\n",
                board.isSdMounted() ? "mounted" : "none",
                static_cast<unsigned>(g_registry.count()),
                static_cast<unsigned>(g_settings.sleep_timeout_sec),
                SettingsStore::fontSizeLabel(g_settings.font_size_preset),
                SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper));

  AppRuntime::init(board, g_settings, g_font_engine);

  // If Keep Wi-Fi On is enabled, kick off a non-blocking reconnect to the last saved network.
  if (g_settings.keep_wifi_on && g_settings.saved_wifi_count > 0) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(g_settings.saved_wifi[0].ssid, g_settings.saved_wifi[0].pass);
  }

  // Auto-resume the last active app after deep sleep (protected by BootGuard).
  if (!hadCrashLoop && board.wakeReason() == WakeReason::ButtonWake) {
    const AppEntry* resumeApp = g_registry.findById(BootGuard::lastAppId());
    if (resumeApp != nullptr && resumeApp->compatible) {
      Serial.printf("[os] Auto-resuming '%s'\n", resumeApp->id);
      launchAppAndReturn(board, *resumeApp, PB_WAKE_RESUME);
      return;
    }
  }

  if (hadCrashLoop) {
    setNotice("App crashed -> returned to Launcher");
  }

  g_screen       = OsScreen::Launcher;
  g_selected_idx = 0;
  if (g_settings.ble_enabled) {
    BleService::begin(board, g_settings, g_registry);
  }
  renderCurrentScreen(board, true);
  g_last_act_ms  = millis();
}

void loop() {
  BoardHal& board = getBoard();

  BlePollResult bleRes;
  BleService::poll(board, g_settings, g_registry, bleRes);
  if (bleRes.activity) {
    g_last_act_ms = millis();
  }
  if (bleRes.startConnectMode) {
    BleService::stop();
    ConnectMode::run(board, g_settings, g_registry);
    if (g_settings.ble_enabled) {
      BleService::begin(board, g_settings, g_registry);
    }
    g_last_act_ms = millis();
    renderCurrentScreen(board, true);
    return;
  }
  if (bleRes.needsRefresh) {
    renderCurrentScreen(board, false);
  }

  static bool s_lastWifiConnected = false;
  const bool nowWifiConnected = (WiFi.status() == WL_CONNECTED);
  if (nowWifiConnected != s_lastWifiConnected) {
    s_lastWifiConnected = nowWifiConnected;
    BleService::refreshInfo(board, g_registry);
    renderCurrentScreen(board, false);
  }

  bool xferRefresh = false;
  if (SerialTransfer::poll(board, g_registry, xferRefresh)) {
    if (xferRefresh && (g_screen == OsScreen::Launcher || g_screen == OsScreen::AppSettings)) {
      renderCurrentScreen(board, true);
    }
    g_last_act_ms = millis();
    return;
  }

  const LogicalEvent ev = board.pollEvent();

  if (ev != LogicalEvent::None) {
    board.setPowerSaving(false);
    handleEvent(board, ev);
    // Start active polling window AFTER screen refresh completes.
    g_last_act_ms = millis();
    return;
  }

  TouchEvent tev{};
  if (board.pollTouch(tev)) {
    board.setPowerSaving(false);
    handleTouch(board, tev);
    g_last_act_ms = millis();
    return;
  }

  if (board.isTouchPressed()) {
    board.setPowerSaving(false);
    g_last_act_ms = millis();
  }

  // Check IMU auto-rotation when enabled.
  if (g_settings.rotation_mode == RotationMode::Auto && board.updateAutoRotation(true)) {
    board.setPowerSaving(false);
    renderCurrentScreen(board, true);
    g_last_act_ms = millis();
    return;
  }

  // Keep the header clock fresh when the minute rolls over on Launcher.
  if (g_screen == OsScreen::Launcher && SettingsStore::isClockValid()) {
    const time_t now = time(nullptr);
    struct tm t{};
    localtime_r(&now, &t);
    if (g_last_clk_min != -1 && t.tm_min != g_last_clk_min) {
      g_last_clk_min = t.tm_min;
      board.setPowerSaving(false);
      renderCurrentScreen(board, false);
    } else if (g_last_clk_min == -1) {
      g_last_clk_min = t.tm_min;
    }
  }

  // Enforce configured screen sleep timeout.
  if (g_settings.sleep_timeout_sec > 0) {
    const uint32_t limitMs = static_cast<uint32_t>(g_settings.sleep_timeout_sec) * 1000u;
    if ((millis() - g_last_act_ms) >= limitMs) {
      board.setPowerSaving(false);
      enterBaseOsSleep(board);
      return;
    }
  }

  // Drop CPU to low-power frequency when idle (Wi-Fi/BLE off) while keeping TOUCH_INT
  // and button ISRs live for sub-millisecond wakeup via waitForActivity().
  const bool idle = (millis() - g_last_act_ms) >= 300u;
  board.setPowerSaving(idle && WiFi.getMode() == WIFI_OFF && !BleService::isActive());
  const uint32_t waitMs = (Serial || BleService::isActive()) ? 50u : 250u;
  board.waitForActivity(waitMs);
}
