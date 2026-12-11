#include "PowerMenu.h"

#include <Arduino.h>
#include <cstdio>
#include <esp_heap_caps.h>

namespace pocketbuddy {

namespace {

constexpr size_t  kPowerItemCount = 4;
constexpr int16_t kRowH           = 50;
constexpr int16_t kRowGap         = 10;

struct MenuEntry {
  int16_t     y;
  int16_t     h;
  PowerAction action;
  uint8_t     profileId;
};

void drawFullPowerMenu(BoardHal& board,
                       const SystemSettings& settings,
                       const ProfileRoster& roster,
                       size_t selected,
                       MenuEntry* entries,
                       size_t& entryCount) {
  static constexpr const char* kPowerLabels[kPowerItemCount]  = {"Sleep", "Power Off", "Restart", "Cancel"};
  static constexpr const char* kPowerDetails[kPowerItemCount] = {"Deep sleep", "Shut down", "Reboot", "Return"};
  static constexpr PowerAction kPowerActions[kPowerItemCount] = {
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

  auto drawItemRow = [&](int16_t ry, const char* left, const char* badge, bool sel) {
    gfx.drawRect(16, ry, w - 32, kRowH, kColorBlack);
    if (sel) {
      gfx.drawRect(18, ry + 2, w - 36, kRowH - 4, kColorBlack);
      gfx.fillRect(16, ry, 8, kRowH, kColorBlack);
    }
    const int16_t ty = ry + (kRowH - 16) / 2;
    gfx.setTextSize(2);
    gfx.setCursor(32, ty);
    if (sel) {
      gfx.print("> ");
    }
    gfx.print(left);
    if (badge != nullptr && badge[0] != '\0') {
      int16_t x1 = 0, y1 = 0;
      uint16_t tw = 0, th = 0;
      gfx.getTextBounds(badge, 0, 0, &x1, &y1, &tw, &th);
      gfx.setCursor(w - static_cast<int16_t>(tw) - 28, ty);
      gfx.print(badge);
    }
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
    entries[entryCount++] = MenuEntry{
        y, kRowH,
        isActive ? PowerAction::Cancel : PowerAction::SwitchProfile,
        roster.slots[i].id,
    };
    drawItemRow(y, roster.slots[i].name, isActive ? "Active" : "Switch", selected == idx);
    y += kRowH + kRowGap;
  }

  y += 12;

  // --- POWER section ---
  gfx.setTextSize(2);
  gfx.setCursor(16, y);
  gfx.print("POWER");
  y += 28;

  for (size_t i = 0; i < kPowerItemCount; ++i) {
    const size_t idx = entryCount;
    entries[entryCount++] = MenuEntry{y, kRowH, kPowerActions[i], 0};
    drawItemRow(y, kPowerLabels[i], kPowerDetails[i], selected == idx);
    y += kRowH + kRowGap;
  }

  // Footer
  const int16_t footerY = h - 72;
  gfx.drawFastHLine(16, footerY, w - 32, kColorBlack);
  gfx.setTextSize(2);
  gfx.setCursor(16, footerY + 12);
  gfx.print("Tap / OK: select");
  gfx.setCursor(16, footerY + 38);
  gfx.print("Swipe right / Hold UP: cancel");
}

}  // namespace

PowerMenuResult showPowerMenu(BoardHal& board, const SystemSettings& settings) {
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

  MenuEntry entries[kMaxProfiles + kPowerItemCount];
  size_t entryCount = 0;
  // Default selection to "Sleep" (first item after profiles)
  size_t selected = roster.activeCount();

  drawFullPowerMenu(board, settings, roster, selected, entries, entryCount);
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
      drawFullPowerMenu(board, settings, roster, selected, entries, entryCount);
      board.refresh(false);
    } else if (ev == LogicalEvent::Down) {
      selected = (selected + 1) % entryCount;
      drawFullPowerMenu(board, settings, roster, selected, entries, entryCount);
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
          if (tev.y >= entries[i].y && tev.y <= entries[i].y + entries[i].h) {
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
    delay(10);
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
