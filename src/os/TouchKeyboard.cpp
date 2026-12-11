#include "TouchKeyboard.h"

#include <Arduino.h>
#include <cstdio>
#include <cstring>

namespace pocketbuddy {

namespace {

constexpr int16_t kKeyH      = 58;
constexpr int16_t kKeyGap    = 5;
constexpr int16_t kKeysTopY  = 210;

struct KeyRect {
  int16_t x;
  int16_t y;
  int16_t w;
  int16_t h;
  char    ch;       // Printable char, or special code below
  int8_t  special;  // 0=char, 1=shift, 2=bksp, 3=space, 4=cancel, 5=save
};

constexpr size_t kMaxKeys = 48;

size_t buildKeys(int16_t sw, bool upper, KeyRect* out) {
  static constexpr const char* kRowsLower[4] = {
      "1234567890",
      "qwertyuiop",
      "asdfghjkl",
      "zxcvbnm",
  };
  static constexpr const char* kRowsUpper[4] = {
      "1234567890",
      "QWERTYUIOP",
      "ASDFGHJKL",
      "ZXCVBNM",
  };

  size_t count = 0;
  const int16_t margin = 10;
  const int16_t usableW = sw - margin * 2;

  for (int r = 0; r < 4; ++r) {
    const char* row = upper ? kRowsUpper[r] : kRowsLower[r];
    const int   n   = static_cast<int>(std::strlen(row));
    const int16_t ky = kKeysTopY + r * (kKeyH + kKeyGap);

    if (r < 3) {
      const int16_t kw = (usableW - (n - 1) * kKeyGap) / n;
      const int16_t rowW = n * kw + (n - 1) * kKeyGap;
      int16_t kx = (sw - rowW) / 2;
      for (int c = 0; c < n && count < kMaxKeys; ++c) {
        out[count++] = KeyRect{kx, ky, kw, kKeyH, row[c], 0};
        kx += kw + kKeyGap;
      }
    } else {
      // Row 3: [Shift] z x c v b n m [Del]
      const int16_t kw = (usableW - 9 * kKeyGap) / 10;
      const int16_t sideW = (usableW - 7 * kw - 8 * kKeyGap) / 2;
      int16_t kx = margin;
      out[count++] = KeyRect{kx, ky, sideW, kKeyH, 0, 1};  // Shift
      kx += sideW + kKeyGap;
      for (int c = 0; c < n && count < kMaxKeys; ++c) {
        out[count++] = KeyRect{kx, ky, kw, kKeyH, row[c], 0};
        kx += kw + kKeyGap;
      }
      out[count++] = KeyRect{kx, ky, sideW, kKeyH, 0, 2};  // Backspace
    }
  }

  // Row 4: [Cancel] [   Space   ] [Save]
  const int16_t y4 = kKeysTopY + 4 * (kKeyH + kKeyGap) + 8;
  const int16_t btnW = 120;
  const int16_t spW  = usableW - btnW * 2 - kKeyGap * 2;
  out[count++] = KeyRect{margin, y4, btnW, kKeyH, 0, 4};  // Cancel
  out[count++] = KeyRect{static_cast<int16_t>(margin + btnW + kKeyGap), y4, spW, kKeyH, ' ', 3};
  out[count++] = KeyRect{static_cast<int16_t>(margin + btnW + kKeyGap + spW + kKeyGap), y4, btnW, kKeyH, 0, 5};
  return count;
}

void drawKeyboard(BoardHal& board, const char* title, const char* text, bool upper,
                  const KeyRect* keys, size_t keyCount) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());

  board.clearBuffer();

  // Header
  gfx.fillRect(0, 0, w, 52, kColorBlack);
  gfx.setTextColor(kColorWhite);
  gfx.setTextWrap(false);
  gfx.setTextSize(2);
  gfx.setCursor(16, 18);
  gfx.print(title ? title : "Enter Name");
  gfx.setTextColor(kColorBlack);

  // Text input box
  gfx.drawRect(16, 86, w - 32, 64, kColorBlack);
  gfx.drawRect(17, 87, w - 34, 62, kColorBlack);
  gfx.setTextSize(3);
  gfx.setCursor(28, 106);
  gfx.print(text);
  gfx.print("_");

  gfx.setTextSize(2);
  gfx.setCursor(16, 166);
  gfx.print("Tap keys below (max 20 chars)");

  for (size_t i = 0; i < keyCount; ++i) {
    const KeyRect& k = keys[i];
    const bool isPrimary = (k.special == 5) || (k.special == 1 && upper);
    if (isPrimary) {
      gfx.fillRect(k.x, k.y, k.w, k.h, kColorBlack);
      gfx.setTextColor(kColorWhite);
    } else {
      gfx.drawRect(k.x, k.y, k.w, k.h, kColorBlack);
      gfx.setTextColor(kColorBlack);
    }

    const char* lbl = nullptr;
    char one[2] = {k.ch, '\0'};
    switch (k.special) {
      case 1:  lbl = "Aa";     break;
      case 2:  lbl = "Del";    break;
      case 3:  lbl = "Space";  break;
      case 4:  lbl = "Cancel"; break;
      case 5:  lbl = "Save";   break;
      default: lbl = one;      break;
    }
    gfx.setTextSize(2);
    int16_t x1 = 0, y1 = 0;
    uint16_t tw = 0, th = 0;
    gfx.getTextBounds(lbl, 0, 0, &x1, &y1, &tw, &th);
    gfx.setCursor(k.x + (k.w - static_cast<int16_t>(tw)) / 2,
                  k.y + (k.h - static_cast<int16_t>(th)) / 2);
    gfx.print(lbl);
  }
  gfx.setTextColor(kColorBlack);
}

}  // namespace

bool showTouchKeyboard(BoardHal& board,
                       const char* title,
                       const char* initialText,
                       char* outBuf,
                       size_t outLen) {
  if (outBuf == nullptr || outLen < 2) {
    return false;
  }

  char buf[24] = {};
  const size_t maxChars = (outLen - 1 < 20) ? (outLen - 1) : 20;
  if (initialText != nullptr) {
    std::strncpy(buf, initialText, maxChars);
    buf[maxChars] = '\0';
  }

  bool upper = (buf[0] == '\0');  // Auto-capitalise first letter
  KeyRect keys[kMaxKeys];
  size_t keyCount = buildKeys(static_cast<int16_t>(board.screenWidth()), upper, keys);

  drawKeyboard(board, title, buf, upper, keys, keyCount);
  board.refresh(true);

  while (true) {
    const LogicalEvent ev = board.pollEvent();
    if (ev == LogicalEvent::Back) {
      return false;
    }
    if (ev == LogicalEvent::Confirm && buf[0] != '\0') {
      std::strncpy(outBuf, buf, outLen - 1);
      outBuf[outLen - 1] = '\0';
      return true;
    }

    TouchEvent tev{};
    if (board.pollTouch(tev)) {
      if (tev.gesture == TouchGesture::SwipeRight) {
        return false;
      }
      if (tev.gesture == TouchGesture::Tap) {
        for (size_t i = 0; i < keyCount; ++i) {
          const KeyRect& k = keys[i];
          if (tev.x >= k.x && tev.x <= k.x + k.w &&
              tev.y >= k.y && tev.y <= k.y + k.h) {
            const size_t len = std::strlen(buf);
            if (k.special == 4) {
              return false;  // Cancel
            }
            if (k.special == 5) {
              // Trim trailing spaces before saving
              size_t end = len;
              while (end > 0 && buf[end - 1] == ' ') --end;
              buf[end] = '\0';
              if (buf[0] != '\0') {
                std::strncpy(outBuf, buf, outLen - 1);
                outBuf[outLen - 1] = '\0';
                return true;
              }
            } else if (k.special == 1) {
              upper = !upper;
              keyCount = buildKeys(static_cast<int16_t>(board.screenWidth()), upper, keys);
            } else if (k.special == 2) {
              if (len > 0) {
                buf[len - 1] = '\0';
              }
            } else {
              if (len < maxChars) {
                buf[len]     = (k.special == 3) ? ' ' : k.ch;
                buf[len + 1] = '\0';
                if (upper && k.special == 0) {
                  upper = false;
                  keyCount = buildKeys(static_cast<int16_t>(board.screenWidth()), upper, keys);
                }
              }
            }
            drawKeyboard(board, title, buf, upper, keys, keyCount);
            board.refresh(false);
            break;
          }
        }
      }
    }
    delay(10);
  }
}

}  // namespace pocketbuddy
