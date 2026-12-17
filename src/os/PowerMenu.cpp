#include "PowerMenu.h"

#include <Arduino.h>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>

namespace pocketbuddy {

namespace {

constexpr size_t  kMaxPowerItems  = 5;
constexpr int16_t kRowH           = 46;
constexpr int16_t kRowGap         = 8;

struct MenuEntry {
  int16_t     x;
  int16_t     y;
  int16_t     w;
  int16_t     h;
  PowerAction action;
  uint8_t     profileId;
};

void drawHomeIcon(Adafruit_GFX& gfx, int16_t x, int16_t y, uint16_t color) {
  // 18x18 house icon: peaked roof + walls + door
  gfx.drawTriangle(x + 9, y, x, y + 8, x + 18, y + 8, color);
  gfx.drawTriangle(x + 9, y + 1, x + 1, y + 8, x + 17, y + 8, color);
  gfx.drawRect(x + 3, y + 8, 13, 10, color);
  gfx.drawRect(x + 4, y + 9, 11, 8, color);
  gfx.fillRect(x + 8, y + 12, 3, 6, color);
}

void drawFullPowerMenu(BoardHal& board,
                       const SystemSettings& settings,
                       const ProfileRoster& roster,
                       bool showGoToLauncher,
                       size_t selected,
                       MenuEntry* entries,
                       size_t& entryCount) {
  static constexpr const char* kPowerLabels[4]  = {"Sleep", "Power Off", "Restart", "Cancel"};
  static constexpr const char* kPowerDetails[4] = {"Deep sleep", "Shut down", "Reboot", "Return"};
  static constexpr PowerAction kPowerActions[4] = {
      PowerAction::Sleep, PowerAction::PowerOff, PowerAction::Restart, PowerAction::Cancel};

  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());
  const BatteryInfo batt = board.readBattery();

  board.clearBuffer();
  entryCount = 0;

  // Header bar
  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print("Power Menu");

  char right[40];
  char clk[16];
  const bool hasClk = SettingsStore::formatLocalTime(settings, clk, sizeof(clk));
  if (batt.valid && hasClk) {
    std::snprintf(right, sizeof(right), "%s  %d%%%s", clk, static_cast<int>(batt.percent),
                  batt.charging ? "+" : "");
  } else if (batt.valid) {
    std::snprintf(right, sizeof(right), "%d%%%s", static_cast<int>(batt.percent),
                  batt.charging ? "+" : "");
  } else if (hasClk) {
    std::snprintf(right, sizeof(right), "%s", clk);
  } else {
    right[0] = '\0';
  }
  if (right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(w - static_cast<int16_t>(tw) - 16, 18);
    gfx.print(right);
  }
  gfx.setTextColor(kColorBlack);

  auto drawItemRow = [&](int16_t ry, const char* left, const char* badge, bool sel) -> int16_t {
    const uint8_t sz = 2;
    const int16_t charW = static_cast<int16_t>(sz * 6);
    const int16_t lineH = static_cast<int16_t>(sz * 8);
    const int16_t lineGap = 4;

    int16_t badgeW = 0;
    if (badge != nullptr && badge[0] != '\0') {
      int16_t x1 = 0, y1 = 0;
      uint16_t tw = 0, th = 0;
      gfx.setTextSize(sz);
      gfx.getTextBounds(badge, 0, 0, &x1, &y1, &tw, &th);
      badgeW = static_cast<int16_t>(tw);
    }

    const int16_t rightLimit = (badgeW > 0) ? (w - badgeW - 38) : (w - 28);
    const int16_t availW = rightLimit - 32;
    const size_t maxChars = (availW > charW * 4) ? static_cast<size_t>(availW / charW) : 4;

    char lines[2][48] = {};
    size_t lineCount = 0;
    const char* p = (left != nullptr) ? left : "";
    while (*p != '\0' && lineCount < 2) {
      while (*p == ' ' && lineCount > 0) ++p;
      if (*p == '\0') break;
      const size_t rem = std::strlen(p);
      size_t take = rem;
      if (take > maxChars) {
        take = maxChars;
        size_t brk = take;
        while (brk > 0 && p[brk] != ' ' && p[brk - 1] != '-' && p[brk - 1] != '_') --brk;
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
      // Ellipsize second line if text still remains.
      size_t len = std::strlen(lines[lineCount - 1]);
      if (len >= 2) {
        if (len > maxChars - 2 && maxChars >= 2) len = maxChars - 2;
        lines[lineCount - 1][len]     = '.';
        lines[lineCount - 1][len + 1] = '.';
        lines[lineCount - 1][len + 2] = '\0';
      }
    }

    const int16_t blockH = static_cast<int16_t>(lineCount * lineH + (lineCount - 1) * lineGap);
    const int16_t rowH   = (blockH + 16 > kRowH) ? static_cast<int16_t>(blockH + 16) : kRowH;

    gfx.drawRect(16, ry, w - 32, rowH, kColorBlack);
    if (sel) {
      gfx.drawRect(18, ry + 2, w - 36, rowH - 4, kColorBlack);
      gfx.fillRect(16, ry, 8, rowH, kColorBlack);
    }
    gfx.setTextSize(sz);
    int16_t ly = ry + (rowH - blockH) / 2;
    for (size_t li = 0; li < lineCount; ++li) {
      gfx.setCursor(32, ly);
      gfx.print(lines[li]);
      ly += lineH + lineGap;
    }
    if (badgeW > 0) {
      gfx.setCursor(w - badgeW - 28, ry + (rowH - lineH) / 2);
      gfx.print(badge);
    }
    return rowH;
  };

  int16_t y = 68;

  // --- PROFILES section (quick profile switcher) ---
  gfx.setTextSize(2);
  gfx.setCursor(16, y);
  gfx.print("SWITCH PROFILE");
  y += 28;

  for (size_t i = 0; i < kMaxProfiles; ++i) {
    if (!roster.slots[i].used) continue;
    const bool isActive = (roster.slots[i].id == roster.active_id);
    const size_t idx = entryCount;
    const int16_t rh =
        drawItemRow(y, roster.slots[i].name, isActive ? "Active" : "Switch", selected == idx);
    entries[entryCount++] = MenuEntry{
        16, y, static_cast<int16_t>(w - 32), rh,
        isActive ? PowerAction::Cancel : PowerAction::SwitchProfile,
        roster.slots[i].id,
    };
    y += rh + kRowGap;
  }

  y += 12;

  // --- POWER section ---
  gfx.setTextSize(2);
  gfx.setCursor(16, y);
  gfx.print("POWER");
  y += 28;

  for (size_t i = 0; i < 4; ++i) {
    const size_t idx = entryCount;
    const int16_t rh = drawItemRow(y, kPowerLabels[i], kPowerDetails[i], selected == idx);
    entries[entryCount++] = MenuEntry{
        16, y, static_cast<int16_t>(w - 32), rh, kPowerActions[i], 0};
    y += rh + kRowGap;
  }

  // Footer
  const int16_t footerY = h - 72;

  // Dedicated Home button separated at the bottom of the power screen.
  if (showGoToLauncher) {
    const size_t idx = entryCount;
    const bool sel = (selected == idx);
    const int16_t btnW = 220;
    const int16_t btnH = 50;
    const int16_t btnX = (w - btnW) / 2;
    const int16_t btnY = footerY - btnH - 16;

    gfx.drawRect(btnX, btnY, btnW, btnH, kColorBlack);
    if (sel) {
      gfx.drawRect(btnX + 2, btnY + 2, btnW - 4, btnH - 4, kColorBlack);
      gfx.drawRect(btnX + 3, btnY + 3, btnW - 6, btnH - 6, kColorBlack);
    }

    const int16_t contentW = 18 + 12 + 48;  // icon + gap + "Home" (4 chars * 12px)
    const int16_t contentX = btnX + (btnW - contentW) / 2;
    drawHomeIcon(gfx, contentX, btnY + (btnH - 18) / 2, kColorBlack);
    gfx.setTextSize(2);
    gfx.setTextColor(kColorBlack);
    gfx.setCursor(contentX + 30, btnY + (btnH - 16) / 2);
    gfx.print("Home");

    entries[entryCount++] = MenuEntry{btnX, btnY, btnW, btnH, PowerAction::GoToLauncher, 0};
  }

  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, footerY + 12);
  gfx.print("Tap / OK: select");
  gfx.setCursor(16, footerY + 38);
  gfx.print("Swipe right / Hold UP: cancel");
}

}  // namespace

PowerMenuResult showPowerMenu(BoardHal& board, const SystemSettings& settings,
                              bool showGoToLauncher) {
  // Snapshot the underlying framebuffer so Cancel restores any screen/app cleanly.
  const size_t fbSize = board.framebufferSize();
  uint8_t* snapshot = nullptr;
  if (fbSize > 0) {
    snapshot = static_cast<uint8_t*>(
        heap_caps_malloc(fbSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (snapshot != nullptr && !board.copyFramebufferOut(snapshot, fbSize)) {
      heap_caps_free(snapshot);
      snapshot = nullptr;
    }
  }

  ProfileRoster roster;
  ProfileStore::loadRoster(roster);

  MenuEntry entries[kMaxProfiles + kMaxPowerItems];
  size_t entryCount = 0;
  // Default selection to first POWER action ("Go to Launcher" if shown, else "Sleep").
  size_t selected = roster.activeCount();

  drawFullPowerMenu(board, settings, roster, showGoToLauncher, selected, entries, entryCount);
  board.refresh(true);

  PowerMenuResult result{};
  const uint32_t openMs = millis();

  while (true) {
    const LogicalEvent ev = board.pollEvent();
    if (ev == LogicalEvent::PowerOff) {
      result.action = PowerAction::PowerOff;
      break;
    } else if (ev == LogicalEvent::Up) {
      selected = (selected == 0) ? (entryCount - 1) : (selected - 1);
      drawFullPowerMenu(board, settings, roster, showGoToLauncher, selected, entries, entryCount);
      board.refresh(false);
    } else if (ev == LogicalEvent::Down) {
      selected = (selected + 1) % entryCount;
      drawFullPowerMenu(board, settings, roster, showGoToLauncher, selected, entries, entryCount);
      board.refresh(false);
    } else if (ev == LogicalEvent::Back) {
      result.action = PowerAction::Cancel;
      break;
    } else if (ev == LogicalEvent::Confirm) {
      result.action     = entries[selected].action;
      result.profile_id = entries[selected].profileId;
      break;
    }

    TouchEvent tev{};
    if (board.pollTouch(tev)) {
      if (tev.gesture == TouchGesture::SwipeRight) {
        result.action = PowerAction::Cancel;
        break;
      }
      if (tev.gesture == TouchGesture::Tap) {
        bool matched = false;
        for (size_t i = 0; i < entryCount; ++i) {
          if (tev.x >= entries[i].x && tev.x <= entries[i].x + entries[i].w &&
              tev.y >= entries[i].y && tev.y <= entries[i].y + entries[i].h) {
            result.action     = entries[i].action;
            result.profile_id = entries[i].profileId;
            matched = true;
            break;
          }
        }
        if (matched) {
          break;
        }
      }
    }

    if ((millis() - openMs) >= 30000u) {
      result.action = PowerAction::Cancel;
      break;
    }
    board.waitForActivity(50);
  }

  if (result.action == PowerAction::Cancel && snapshot != nullptr) {
    board.copyFramebufferIn(snapshot, fbSize);
    board.refresh(true);
  }
  if (snapshot != nullptr) {
    heap_caps_free(snapshot);
  }
  return result;
}

}  // namespace pocketbuddy
