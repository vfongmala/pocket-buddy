#include "PowerMenu.h"

#include <Arduino.h>
#include <cstdio>
#include <esp_heap_caps.h>

namespace pocketbuddy {

namespace {

constexpr size_t  kItemCount = 4;
constexpr int16_t kModalPadX = 36;
constexpr int16_t kHeaderH   = 48;
constexpr int16_t kRowH      = 56;
constexpr int16_t kRowGap    = 12;
constexpr int16_t kFooterH   = 38;

struct MenuLayout {
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
  int16_t rowY[kItemCount];
};

MenuLayout computeLayout(const BoardHal& board) {
  const int16_t sw = static_cast<int16_t>(board.screenWidth());
  const int16_t sh = static_cast<int16_t>(board.screenHeight());
  MenuLayout lay{};
  lay.w = sw - kModalPadX * 2;
  lay.h = kHeaderH + 18 + static_cast<int16_t>(kItemCount) * kRowH +
          static_cast<int16_t>(kItemCount - 1) * kRowGap + 14 + kFooterH;
  lay.x = kModalPadX;
  lay.y = (sh - lay.h) / 2;

  int16_t ry = lay.y + kHeaderH + 18;
  for (size_t i = 0; i < kItemCount; ++i) {
    lay.rowY[i] = ry;
    ry += kRowH + kRowGap;
  }
  return lay;
}

void drawModal(BoardHal& board, const SystemSettings& settings, const MenuLayout& lay, size_t selected) {
  static constexpr const char* kLabels[kItemCount]  = {"Sleep", "Power Off", "Restart", "Cancel"};
  static constexpr const char* kDetails[kItemCount] = {"Deep sleep", "Shut down", "Reboot", "Return"};

  Adafruit_GFX& gfx = board.gfx();
  const BatteryInfo batt = board.readBattery();

  // Solid white modal card with crisp triple-line black border.
  gfx.fillRect(lay.x - 4, lay.y - 4, lay.w + 8, lay.h + 8, kColorWhite);
  gfx.drawRect(lay.x, lay.y, lay.w, lay.h, kColorBlack);
  gfx.drawRect(lay.x + 1, lay.y + 1, lay.w - 2, lay.h - 2, kColorBlack);
  gfx.drawRect(lay.x + 2, lay.y + 2, lay.w - 4, lay.h - 4, kColorBlack);

  // Header bar
  gfx.fillRect(lay.x, lay.y, lay.w, kHeaderH, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(lay.x + 16, lay.y + 16);
  gfx.print("Power Menu");

  char right[32];
  char clk[16];
  const bool hasClk = SettingsStore::formatLocalTime(settings, clk, sizeof(clk));
  if (batt.valid && hasClk) {
    std::snprintf(right, sizeof(right), "%s  %d%%", clk, static_cast<int>(batt.percent));
  } else if (batt.valid) {
    std::snprintf(right, sizeof(right), "%d%%", static_cast<int>(batt.percent));
  } else if (hasClk) {
    std::snprintf(right, sizeof(right), "%s", clk);
  } else {
    right[0] = '\0';
  }
  if (right[0] != '\0') {
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(right, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(lay.x + lay.w - static_cast<int16_t>(tw) - 16, lay.y + 16);
    gfx.print(right);
  }

  // Action rows
  gfx.setTextColor(kColorBlack);
  const int16_t rx = lay.x + 16;
  const int16_t rw = lay.w - 32;
  for (size_t i = 0; i < kItemCount; ++i) {
    const int16_t ry = lay.rowY[i];
    const bool isSel = (i == selected);
    gfx.fillRect(rx, ry, rw, kRowH, kColorWhite);
    if (isSel) {
      gfx.drawRect(rx, ry, rw, kRowH, kColorBlack);
      gfx.drawRect(rx + 2, ry + 2, rw - 4, kRowH - 4, kColorBlack);
      gfx.fillRect(rx, ry, 8, kRowH, kColorBlack);
    } else {
      gfx.drawRect(rx, ry, rw, kRowH, kColorBlack);
    }

    const int16_t textY = ry + (kRowH - 16) / 2;
    gfx.setTextSize(2);
    gfx.setCursor(rx + 18, textY);
    if (isSel) {
      gfx.print("> ");
    }
    gfx.print(kLabels[i]);

    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(kDetails[i], 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(rx + rw - static_cast<int16_t>(tw) - 14, textY);
    gfx.print(kDetails[i]);
  }

  // Footer hint
  const int16_t fy = lay.y + lay.h - kFooterH;
  gfx.drawFastHLine(lay.x + 16, fy, lay.w - 32, kColorBlack);
  gfx.setTextSize(2);
  const char* hint = "Tap / OK: select  Back: cancel";
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.getTextBounds(hint, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor(lay.x + (lay.w - static_cast<int16_t>(tw)) / 2, fy + 11);
  gfx.print(hint);
}

PowerAction actionForIndex(size_t idx) {
  switch (idx) {
    case 0:  return PowerAction::Sleep;
    case 1:  return PowerAction::PowerOff;
    case 2:  return PowerAction::Restart;
    default: return PowerAction::Cancel;
  }
}

}  // namespace

PowerAction showPowerMenu(BoardHal& board, const SystemSettings& settings) {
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

  const MenuLayout lay = computeLayout(board);
  size_t selected = 0;
  drawModal(board, settings, lay, selected);
  board.refresh(false);

  PowerAction result = PowerAction::Cancel;
  const uint32_t openMs = millis();

  while (true) {
    const LogicalEvent ev = board.pollEvent();
    if (ev == LogicalEvent::PowerOff) {
      result = PowerAction::PowerOff;
      break;
    } else if (ev == LogicalEvent::Up) {
      selected = (selected == 0) ? (kItemCount - 1) : (selected - 1);
      drawModal(board, settings, lay, selected);
      board.refresh(false);
    } else if (ev == LogicalEvent::Down) {
      selected = (selected + 1) % kItemCount;
      drawModal(board, settings, lay, selected);
      board.refresh(false);
    } else if (ev == LogicalEvent::Back) {
      result = PowerAction::Cancel;
      break;
    } else if (ev == LogicalEvent::Confirm) {
      result = actionForIndex(selected);
      break;
    }

    TouchEvent tev{};
    if (board.pollTouch(tev)) {
      if (tev.gesture == TouchGesture::SwipeRight) {
        result = PowerAction::Cancel;
        break;
      }
      if (tev.gesture == TouchGesture::Tap) {
        const bool insideCard = (tev.x >= lay.x && tev.x <= lay.x + lay.w &&
                                 tev.y >= lay.y && tev.y <= lay.y + lay.h);
        if (!insideCard) {
          result = PowerAction::Cancel;
          break;
        }
        bool matched = false;
        for (size_t i = 0; i < kItemCount; ++i) {
          if (tev.y >= lay.rowY[i] && tev.y <= lay.rowY[i] + kRowH) {
            result = actionForIndex(i);
            matched = true;
            break;
          }
        }
        if (matched) {
          break;
        }
      }
    }

    // Auto-cancel after 30s idle inside the Power Menu so it doesn't stay stuck open.
    if ((millis() - openMs) >= 30000u) {
      result = PowerAction::Cancel;
      break;
    }
    delay(10);
  }

  if (result == PowerAction::Cancel && snapshot != nullptr) {
    board.copyFramebufferIn(snapshot, fbSize);
    board.refresh(false);
  }
  if (snapshot != nullptr) {
    heap_caps_free(snapshot);
  }
  return result;
}

}  // namespace pocketbuddy
