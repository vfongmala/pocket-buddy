#include <Arduino.h>
#include <WiFi.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <esp_sleep.h>

#include "board_hal.h"
#include "host_api.h"
#include "os/AppRegistry.h"
#include "os/AppRuntime.h"
#include "os/ConnectMode.h"
#include "os/OtaUpdater.h"
#include "os/PowerMenu.h"
#include "os/SleepScreen.h"
#include "os/SystemSettings.h"
#include "os/TtfFontEngine.h"
#include "version.h"

namespace {

using namespace pocketbuddy;

enum class OsScreen : uint8_t {
  Launcher = 0,
  Settings,
  ClockSettings,
  WallpaperSettings,
  WallpaperPreview,
  DeviceInfo,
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
constexpr int      kHitToggleLauncher  = -100;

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

int16_t uiRowHeight() {
  switch (uiTextSize()) {
    case 1:  return 34;
    case 3:  return 54;
    case 2:
    default: return 44;
  }
}

int16_t uiRowStep() {
  return uiRowHeight() + 10;
}

int16_t uiLineStep() {
  switch (uiTextSize()) {
    case 1:  return 20;
    case 3:  return 36;
    case 2:
    default: return 28;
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
  gfx.setCursor(w - static_cast<int16_t>(tw) - 16, 18);
  gfx.print(right);
  gfx.setTextColor(kColorBlack);
}

void drawFooter(BoardHal& board, const char* line1, const char* line2) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());
  const int16_t footerY = h - 72;

  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, footerY + 12);
  gfx.print(line1);
  if (line2 != nullptr) {
    gfx.setCursor(16, footerY + 38);
    gfx.print(line2);
  }
}

void drawRow(BoardHal& board, int16_t y, const char* left, const char* right, bool selected,
             size_t hitIdx = SIZE_MAX) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const uint8_t sz = uiTextSize();
  const int16_t rowH = uiRowHeight();
  const int16_t textY = y + (rowH - static_cast<int16_t>(sz * 8)) / 2;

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

  gfx.setTextSize(sz);
  gfx.setCursor(32, textY);
  if (selected) {
    gfx.print("> ");
  }
  gfx.print(left);

  if (right != nullptr && right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(w - static_cast<int16_t>(tw) - 28, textY);
    gfx.print(right);
  }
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
  // All discovered SD apps + 3 built-in Base OS items ("Connect (Wi-Fi)", "Settings", "Device Info").
  return g_registry.count() + 3;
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
        app.compatible ? app.version : "!",
        ic,
    };
  }
  const size_t sysIdx = idx - g_registry.count();
  if (sysIdx == 0) {
    return LauncherItem{"Connect (Wi-Fi)", "Web UI, Files & OTA", ">", LauncherIcon::Wifi};
  }
  if (sysIdx == 1) {
    return LauncherItem{"Settings", "Display, Clock, Sleep", ">", LauncherIcon::Settings};
  }
  return LauncherItem{"Device Info", "Hardware & Battery", ">", LauncherIcon::Info};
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
      const int16_t offsets[3] = {barW / 4, (barW * 3) / 4, barW / 2};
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

void drawModeTogglePill(BoardHal& board, int16_t y) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  char label[24];
  std::snprintf(label, sizeof(label), "[%s]",
                SettingsStore::launcherModeLabel(g_settings.launcher_mode));
  gfx.setTextSize(2);
  gfx.setTextColor(kColorBlack);
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.getTextBounds(label, 0, 0, &x1, &y1, &tw, &th);
  const int16_t pillW = static_cast<int16_t>(tw) + 18;
  const int16_t pillH = 30;
  const int16_t pillX = w - pillW - 16;
  gfx.drawRect(pillX, y - 4, pillW, pillH, kColorBlack);
  gfx.setCursor(pillX + 9, y + 3);
  gfx.print(label);
  registerRectHitBox(pillX - 6, y - 8, pillW + 12, pillH + 8, kHitToggleLauncher);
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

void drawLauncher(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const size_t total = launcherItemCount();
  if (g_selected_idx >= total) {
    g_selected_idx = 0;
  }

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "pocket-buddy");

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
    const uint8_t sz = uiTextSize();
    const int16_t rowStep = uiRowStep();
    const int16_t lineStep = uiLineStep();

    gfx.setTextSize(sz);
    gfx.setCursor(16, y);
    gfx.print("APPS");
    drawModeTogglePill(board, y);
    y += lineStep + 6;

    if (g_registry.count() == 0) {
      const int16_t boxH = lineStep * 2 + 24;
      gfx.drawRect(16, y, w - 32, boxH, kColorBlack);
      gfx.setCursor(28, y + 12);
      gfx.print(board.isSdMounted() ? "No apps installed yet." : "No microSD card.");
      gfx.setCursor(28, y + 12 + lineStep);
      gfx.print("Drop .elf in /apps/");
      y += boxH + 16;
    } else {
      for (size_t i = 0; i < g_registry.count(); ++i) {
        const AppEntry& app = g_registry.at(i);
        const char* badge = app.compatible ? app.version : app.incompat_msg;
        drawRow(board, y, app.name, badge, g_selected_idx == i, i);
        y += rowStep;
      }
      y += 8;
    }

    gfx.setTextSize(sz);
    gfx.setCursor(16, y);
    gfx.print("SYSTEM");
    y += lineStep;

    const size_t connectIdx  = g_registry.count();
    const size_t settingsIdx = g_registry.count() + 1;
    const size_t infoIdx     = g_registry.count() + 2;

    drawRow(board, y, "Connect (Wi-Fi)", ">", g_selected_idx == connectIdx, connectIdx);
    y += rowStep;
    drawRow(board, y, "Settings", ">", g_selected_idx == settingsIdx, settingsIdx);
    y += rowStep;
    drawRow(board, y, "Device Info", ">", g_selected_idx == infoIdx, infoIdx);

    drawFooter(board,
               board.isTouchReady() ? "Tap row or [List] to switch" : "UP/DN: select   OK: open",
               "Hold UP: clear  OK: power menu");
    return;
  }

  // --- Card & Thumbnail modes (paginated, 6 items per page) ---
  constexpr size_t kPerPage = 6;
  const size_t pageCount = (total + kPerPage - 1) / kPerPage;
  const size_t curPage   = g_selected_idx / kPerPage;
  const size_t pageStart = curPage * kPerPage;
  const size_t pageEnd   = (pageStart + kPerPage < total) ? (pageStart + kPerPage) : total;

  char topLeft[32];
  if (pageCount > 1) {
    std::snprintf(topLeft, sizeof(topLeft), "HOME (%u/%u)",
                  static_cast<unsigned>(curPage + 1), static_cast<unsigned>(pageCount));
  } else {
    std::snprintf(topLeft, sizeof(topLeft), "HOME");
  }
  gfx.setTextColor(kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, y + 3);
  gfx.print(topLeft);
  drawModeTogglePill(board, y);
  y += 38;

  if (g_settings.launcher_mode == LauncherViewMode::Card) {
    const int16_t cardX = 16;
    const int16_t cardW = w - 34;
    const int16_t cardH = 86;
    const int16_t gap   = 12;

    for (size_t i = pageStart; i < pageEnd; ++i) {
      const LauncherItem item = getLauncherItem(i);
      const bool sel = (i == g_selected_idx);

      // Subtle e-ink drop shadow
      gfx.fillRect(cardX + 3, y + 3, cardW, cardH, kColorBlack);
      gfx.fillRect(cardX, y, cardW, cardH, kColorWhite);
      if (sel) {
        gfx.drawRect(cardX, y, cardW, cardH, kColorBlack);
        gfx.drawRect(cardX + 2, y + 2, cardW - 4, cardH - 4, kColorBlack);
        gfx.fillRect(cardX, y, 8, cardH, kColorBlack);
      } else {
        gfx.drawRect(cardX, y, cardW, cardH, kColorBlack);
      }

      drawLauncherIcon(gfx, cardX + 18, y + 15, 56, item.icon, item.title[0]);

      const int16_t tx = cardX + 88;
      gfx.setTextColor(kColorBlack);
      gfx.setTextSize(2);
      gfx.setCursor(tx, y + 20);
      gfx.print(item.title);

      gfx.setTextSize(2);
      gfx.setCursor(tx, y + 48);
      gfx.print(item.subtitle);

      if (item.badge != nullptr && item.badge[0] != '\0') {
        int16_t x1 = 0, y1 = 0;
        uint16_t tw = 0, th = 0;
        gfx.setTextSize(2);
        gfx.getTextBounds(item.badge, 0, 0, &x1, &y1, &tw, &th);
        gfx.setCursor(cardX + cardW - static_cast<int16_t>(tw) - 14, y + 20);
        gfx.print(item.badge);
      }

      registerRectHitBox(cardX, y, cardW, cardH, static_cast<int>(i));
      y += cardH + gap;
    }
  } else {
    // Thumbnail Grid (2 columns x 3 rows)
    const int16_t gapX  = 16;
    const int16_t gapY  = 14;
    const int16_t tileW = (w - 36 - gapX) / 2;
    const int16_t tileH = 186;

    for (size_t i = pageStart; i < pageEnd; ++i) {
      const size_t slot = i - pageStart;
      const int16_t col = static_cast<int16_t>(slot % 2);
      const int16_t row = static_cast<int16_t>(slot / 2);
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

      const int16_t iconSz = 76;
      drawLauncherIcon(gfx, tx + (tileW - iconSz) / 2, ty + 22, iconSz,
                       item.icon, item.title[0]);

      gfx.setTextColor(kColorBlack);
      drawTruncatedCentered(gfx, tx + tileW / 2, ty + 114, tileW - 16, item.title, 2);
      drawTruncatedCentered(gfx, tx + tileW / 2, ty + 144, tileW - 16,
                            (item.badge && item.badge[0] != '>') ? item.badge : item.subtitle, 1);

      registerRectHitBox(tx, ty, tileW, tileH, static_cast<int>(i));
    }
  }

  drawFooter(board,
             (pageCount > 1) ? "Tap item | Swipe L/R: page" : "Tap item or mode pill",
             "Hold UP: clear  OK: power menu");
}

// --- Settings Screen ---

constexpr size_t kSettingsItemCount = 7;

void drawSettings(BoardHal& board) {
  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Settings");

  int16_t y = 80;
  const int16_t step = uiRowStep();
  char val[32];

  drawRow(board, y, "Font Size", SettingsStore::fontSizeLabel(g_settings.font_size_preset),
          g_selected_idx == 0, 0);
  y += step;

  drawRow(board, y, "Launcher UI", SettingsStore::launcherModeLabel(g_settings.launcher_mode),
          g_selected_idx == 1, 1);
  y += step;

  if (g_settings.sleep_timeout_sec == 0) {
    std::strncpy(val, "Never", sizeof(val));
  } else {
    std::snprintf(val, sizeof(val), "%u min",
                  static_cast<unsigned>(g_settings.sleep_timeout_sec / 60));
  }
  drawRow(board, y, "Timeout", val, g_selected_idx == 2, 2);
  y += step;

  drawRow(board, y, "Sleep", SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper),
          g_selected_idx == 3, 3);
  y += step;

  SettingsStore::formatTimezoneLabel(g_settings.tz_offset_min, val, sizeof(val));
  drawRow(board, y, "Clock & TZ", val, g_selected_idx == 4, 4);
  y += step;

  drawRow(board, y, "Rescan SD", board.isSdMounted() ? "OK" : "Mount",
          g_selected_idx == 5, 5);
  y += step;

  drawRow(board, y, "Back", "<", g_selected_idx == 6, 6);

  drawFooter(board, "Tap / OK: change", "Swipe right / Hold UP: back");
}

// --- Clock & Timezone Screen ---

constexpr size_t kClockItemCount = 8;

void drawClockSettings(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  clearHitBoxes();
  board.clearBuffer();
  drawHeader(board, "Clock & Timezone");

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

  const int16_t step = uiRowStep();
  drawRow(board, y, "Timezone", tzBuf, g_selected_idx == 0, 0);
  y += step;
  drawRow(board, y, "Clock Format", g_settings.use_24h_clock ? "24-hour" : "12-hour",
          g_selected_idx == 1, 1);
  y += step;
  drawRow(board, y, "Sync NTP (Wi-Fi)", g_settings.wifi_ssid[0] ? "Sync" : "No Wi-Fi",
          g_selected_idx == 2, 2);
  y += step;
  drawRow(board, y, "Adjust +1 Hour", "+1h", g_selected_idx == 3, 3);
  y += step;
  drawRow(board, y, "Adjust -1 Hour", "-1h", g_selected_idx == 4, 4);
  y += step;
  drawRow(board, y, "Adjust +1 Min", "+1m", g_selected_idx == 5, 5);
  y += step;
  drawRow(board, y, "Adjust -1 Min", "-1m", g_selected_idx == 6, 6);
  y += step;
  drawRow(board, y, "Back", "<", g_selected_idx == 7, 7);

  drawFooter(board, "Tap / OK: select", "Swipe right / Hold UP: back");
}

void syncClockFromWifi(BoardHal& board) {
  if (g_settings.wifi_ssid[0] == '\0') {
    setNotice("Set Wi-Fi in Connect");
    return;
  }
  setNotice("Syncing NTP...");
  drawClockSettings(board);
  board.refresh(false);

  WiFi.mode(WIFI_STA);
  WiFi.begin(g_settings.wifi_ssid, g_settings.wifi_pass);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < 10000u) {
    delay(100);
  }
  bool ok = false;
  if (WiFi.status() == WL_CONNECTED) {
    ok = SettingsStore::syncTimeViaNtp(board, g_settings, 6000);
  }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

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

  int16_t y = 76;
  const int16_t step = uiRowStep();
  const int16_t lineStep = uiLineStep();

  drawRow(board, y, "Style", SettingsStore::wallpaperLabel(g_settings.sleep_wallpaper),
          g_selected_idx == 0, 0);
  y += step;

  drawRow(board, y, "Preview", "View", g_selected_idx == 1, 1);
  y += step + 6;

  gfx.setTextSize(uiTextSize());
  gfx.setCursor(16, y);
  gfx.print("SD /wallpapers/");
  y += lineStep;

  if (g_wallpaper_count == 0) {
    const int16_t boxH = lineStep + 22;
    gfx.drawRect(16, y, w - 32, boxH, kColorBlack);
    gfx.setCursor(28, y + 11);
    gfx.print(board.isSdMounted() ? "No images in /wallpapers/" : "No microSD card");
    y += boxH + 12;
  } else {
    for (size_t i = 0; i < g_wallpaper_count; ++i) {
      const size_t idx = 2 + i;
      const bool isActive =
          (g_settings.sleep_wallpaper == SleepWallpaperStyle::Custom) &&
          (std::strcmp(g_settings.sleep_wallpaper_file, g_wallpapers[i].name) == 0);
      drawRow(board, y, g_wallpapers[i].name, isActive ? "*" : "",
              g_selected_idx == idx, idx);
      y += step;
    }
    y += 4;
  }

  const size_t backIdx = 2 + g_wallpaper_count;
  drawRow(board, y, "Back", "<", g_selected_idx == backIdx, backIdx);

  drawFooter(board, "Tap / OK: select", "Swipe right / Hold UP: back");
}

// --- Device Info Screen ---

void drawDeviceInfo(BoardHal& board) {
  Adafruit_GFX& gfx = board.gfx();
  const BatteryInfo batt = board.readBattery();
  const TempHumidityInfo env = board.readTempHumidity();

  board.clearBuffer();
  drawHeader(board, "Device Info");

  int16_t y = 76;
  const uint8_t sz = uiTextSize();
  const int16_t step = uiLineStep();
  char buf[80];
  auto line = [&](const char* txt) {
    gfx.setTextSize(sz);
    gfx.setCursor(20, y);
    gfx.print(txt);
    y += step;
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

  char dtBuf[32];
  char tzBuf[16];
  SettingsStore::formatLocalDateTime(g_settings, dtBuf, sizeof(dtBuf));
  SettingsStore::formatTimezoneLabel(g_settings.tz_offset_min, tzBuf, sizeof(tzBuf));
  std::snprintf(buf, sizeof(buf), "Clock:   %s (%s)", dtBuf, tzBuf);
  line(buf);

  drawFooter(board, "Tap / OK / Hold UP: back", "Hold OK: sleep / power off");
}

void renderCurrentScreen(BoardHal& board, bool forceFull = false) {
  switch (g_screen) {
    case OsScreen::Settings:          drawSettings(board);          break;
    case OsScreen::ClockSettings:     drawClockSettings(board);     break;
    case OsScreen::WallpaperSettings: drawWallpaperSettings(board); break;
    case OsScreen::WallpaperPreview:
      clearHitBoxes();
      drawSleepWallpaper(board, g_settings.sleep_wallpaper,
                         nullptr, g_settings.sleep_wallpaper_file,
                         g_notice, sizeof(g_notice));
      break;
    case OsScreen::DeviceInfo:        drawDeviceInfo(board);        break;
    case OsScreen::Launcher:
    default:                          drawLauncher(board);          break;
  }
  board.refresh(forceFull);
}

void enterBaseOsSleep(BoardHal& board) {
  BootGuard::clearLastApp();
  drawSleepWallpaper(board, g_settings.sleep_wallpaper,
                     nullptr, g_settings.sleep_wallpaper_file);
  board.refresh(true);
  Serial.println("[os] Entering deep sleep");
  Serial.flush();
  board.enterDeepSleep();
}

void enterBaseOsPowerOff(BoardHal& board) {
  BootGuard::clearLastApp();
  drawSleepWallpaper(board, SleepWallpaperStyle::Minimal, "Powered Off - Hold OK to boot");
  board.refresh(true);
  Serial.println("[os] Powering off");
  Serial.flush();
  board.powerOff();
}

void enterBaseOsRestart(BoardHal& board) {
  BootGuard::clearLastApp();
  drawSleepWallpaper(board, SleepWallpaperStyle::Minimal, "Restarting...");
  board.refresh(true);
  Serial.println("[os] Restarting");
  Serial.flush();
  delay(200);
  ESP.restart();
}

void launchAppAndReturn(BoardHal& board, const AppEntry& app, PbWakeReason wakeReason) {
  const AppRunResult res = AppRuntime::runApp(app, wakeReason);
  if (!res.launched && res.error_msg[0] != '\0') {
    setNotice(res.error_msg);
  } else {
    setNotice(nullptr);
  }
  // Refresh Launcher cleanly when returning from an app.
  g_screen = OsScreen::Launcher;
  g_last_act_ms = millis();
  renderCurrentScreen(board, true);
}

void handleEvent(BoardHal& board, LogicalEvent ev) {
  if (ev == LogicalEvent::PowerSleep) {
    const PowerAction act = showPowerMenu(board, g_settings);
    if (act == PowerAction::Sleep) {
      enterBaseOsSleep(board);
    } else if (act == PowerAction::PowerOff) {
      enterBaseOsPowerOff(board);
    } else if (act == PowerAction::Restart) {
      enterBaseOsRestart(board);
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
      } else if (g_selected_idx == g_registry.count()) {
        ConnectMode::run(board, g_settings, g_registry);
        g_screen = OsScreen::Launcher;
        g_selected_idx = 0;
        g_last_act_ms = millis();
        renderCurrentScreen(board, true);
      } else if (g_selected_idx == g_registry.count() + 1) {
        g_screen = OsScreen::Settings;
        g_selected_idx = 0;
        renderCurrentScreen(board, true);
      } else {
        g_screen = OsScreen::DeviceInfo;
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
      g_selected_idx = g_registry.count() + 1;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          g_settings.font_size_preset = SettingsStore::nextFontSizePreset(g_settings.font_size_preset);
          SettingsStore::save(g_settings);
          AppRuntime::syncSettings(g_settings);
          forceFull = true;
          break;
        case 1:
          g_settings.launcher_mode = SettingsStore::nextLauncherMode(g_settings.launcher_mode);
          SettingsStore::save(g_settings);
          break;
        case 2:
          g_settings.sleep_timeout_sec = SettingsStore::nextTimeoutPreset(g_settings.sleep_timeout_sec);
          SettingsStore::save(g_settings);
          break;
        case 3:
          g_wallpaper_count = listCustomWallpapers(board, g_wallpapers, kMaxWallpapers);
          g_screen = OsScreen::WallpaperSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 4:
          g_screen = OsScreen::ClockSettings;
          g_selected_idx = 0;
          forceFull = true;
          break;
        case 5:
          if (!board.isSdMounted()) {
            board.mountSd();
          }
          g_registry.scan(board);
          break;
        case 6:
          g_screen = OsScreen::Launcher;
          g_selected_idx = g_registry.count() + 1;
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
      g_selected_idx = 4;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      bool forceFull = false;
      switch (g_selected_idx) {
        case 0:
          g_settings.tz_offset_min = SettingsStore::nextTimezonePreset(g_settings.tz_offset_min);
          SettingsStore::save(g_settings);
          break;
        case 1:
          g_settings.use_24h_clock = !g_settings.use_24h_clock;
          SettingsStore::save(g_settings);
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
          g_selected_idx = 4;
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
      g_screen = OsScreen::Settings;
      g_selected_idx = 3;
      renderCurrentScreen(board, true);
    } else if (ev == LogicalEvent::Confirm) {
      if (g_selected_idx == 0) {
        g_settings.sleep_wallpaper = SettingsStore::nextWallpaperStyle(g_settings.sleep_wallpaper);
        SettingsStore::save(g_settings);
        renderCurrentScreen(board, false);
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
        g_screen = OsScreen::Settings;
        g_selected_idx = 3;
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

  if (g_screen == OsScreen::DeviceInfo) {
    if (ev == LogicalEvent::Confirm || ev == LogicalEvent::Back) {
      g_screen = OsScreen::Launcher;
      g_selected_idx = g_registry.count() + 2;
      renderCurrentScreen(board, true);
    }
  }
}

void handleTouch(BoardHal& board, const TouchEvent& tev) {
  if (g_screen == OsScreen::Launcher &&
      g_settings.launcher_mode != LauncherViewMode::List &&
      (tev.gesture == TouchGesture::SwipeLeft || tev.gesture == TouchGesture::SwipeRight)) {
    constexpr size_t kPerPage = 6;
    const size_t total = launcherItemCount();
    const size_t pageCount = (total + kPerPage - 1) / kPerPage;
    if (pageCount > 1) {
      const size_t curPage = g_selected_idx / kPerPage;
      const size_t nextPage = (tev.gesture == TouchGesture::SwipeLeft)
                                  ? ((curPage + 1) % pageCount)
                                  : ((curPage == 0) ? (pageCount - 1) : (curPage - 1));
      g_selected_idx = nextPage * kPerPage;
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
    if (g_screen == OsScreen::DeviceInfo || g_screen == OsScreen::WallpaperPreview) {
      handleEvent(board, LogicalEvent::Back);
      return;
    }
    const int hitIdx = findHitBox(tev.x, tev.y);
    if (hitIdx == kHitToggleLauncher) {
      g_settings.launcher_mode = SettingsStore::nextLauncherMode(g_settings.launcher_mode);
      SettingsStore::save(g_settings);
      renderCurrentScreen(board, true);
      return;
    }
    if (hitIdx >= 0) {
      g_selected_idx = static_cast<size_t>(hitIdx);
      handleEvent(board, LogicalEvent::Confirm);
    }
  }
}

}  // namespace

void setup() {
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
  renderCurrentScreen(board, true);
  g_last_act_ms  = millis();
}

void loop() {
  BoardHal& board = getBoard();
  const LogicalEvent ev = board.pollEvent();

  if (ev != LogicalEvent::None) {
    handleEvent(board, ev);
    // Start active polling window AFTER screen refresh completes.
    g_last_act_ms = millis();
    return;
  }

  TouchEvent tev{};
  if (board.pollTouch(tev)) {
    handleTouch(board, tev);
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
      renderCurrentScreen(board, false);
    } else if (g_last_clk_min == -1) {
      g_last_clk_min = t.tm_min;
    }
  }

  // Enforce configured screen sleep timeout.
  if (g_settings.sleep_timeout_sec > 0) {
    const uint32_t limitMs = static_cast<uint32_t>(g_settings.sleep_timeout_sec) * 1000u;
    if ((millis() - g_last_act_ms) >= limitMs) {
      enterBaseOsSleep(board);
      return;
    }
  }

  if ((millis() - g_last_act_ms) >= kActivePollWindowMs) {
    board.enterLightSleep(500);
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO) {
      // Stay in fast active polling so debounce captures the full press + release.
      g_last_act_ms = millis();
    }
  } else {
    delay(10);
  }
}
