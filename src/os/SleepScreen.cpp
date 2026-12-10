#include "SleepScreen.h"

#include <Arduino.h>
#include <SD.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_random.h>

#include "ImageRenderer.h"

namespace pocketbuddy {

namespace {

constexpr size_t kMaxWallpaperBytes = 2u * 1024u * 1024u;  // 2 MB cap in PSRAM

bool hasImageExt(const char* name) {
  if (name == nullptr) return false;
  const char* dot = std::strrchr(name, '.');
  if (dot == nullptr) return false;
  char ext[8] = {};
  for (size_t i = 0; i < sizeof(ext) - 1 && dot[i] != '\0'; ++i) {
    ext[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(dot[i])));
  }
  return std::strcmp(ext, ".jpg") == 0 ||
         std::strcmp(ext, ".jpeg") == 0 ||
         std::strcmp(ext, ".png") == 0 ||
         std::strcmp(ext, ".bmp") == 0 ||
         std::strcmp(ext, ".gif") == 0;
}

const char* baseName(const char* path) {
  if (path == nullptr) return "";
  const char* slash = std::strrchr(path, '/');
  return (slash != nullptr) ? (slash + 1) : path;
}

void setOutNotice(char* out, size_t len, const char* msg) {
  if (out != nullptr && len > 0) {
    std::snprintf(out, len, "%s", msg ? msg : "");
  }
}

bool drawCustomFile(BoardHal& board, const char* filename, char* outNotice, size_t outNoticeLen) {
  if (!board.isSdMounted() || filename == nullptr || filename[0] == '\0') {
    setOutNotice(outNotice, outNoticeLen, "No SD card or file");
    return false;
  }

  char fullPath[128];
  if (filename[0] == '/') {
    std::snprintf(fullPath, sizeof(fullPath), "%s", filename);
  } else {
    std::snprintf(fullPath, sizeof(fullPath), "%s/%s", kWallpapersDir, filename);
  }

  board.prepareSdSpi();
  File f = SD.open(fullPath, FILE_READ);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    setOutNotice(outNotice, outNoticeLen, "Wallpaper file not found");
    return false;
  }

  const size_t len = static_cast<size_t>(f.size());
  if (len == 0 || len > kMaxWallpaperBytes) {
    Serial.printf("[sleep] Wallpaper '%s' invalid size (%u bytes)\n",
                  fullPath, static_cast<unsigned>(len));
    f.close();
    setOutNotice(outNotice, outNoticeLen, "Too large (max 2 MB)");
    return false;
  }

  uint8_t* buf = static_cast<uint8_t*>(
      heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (buf == nullptr) {
    f.close();
    setOutNotice(outNotice, outNoticeLen, "Out of PSRAM");
    return false;
  }

  const size_t got = f.read(buf, len);
  f.close();
  if (got != len) {
    heap_caps_free(buf);
    setOutNotice(outNotice, outNoticeLen, "SD read failed");
    return false;
  }

  uint16_t imgW = 0, imgH = 0;
  if (!ImageRenderer::probe(buf, len, &imgW, &imgH)) {
    heap_caps_free(buf);
    setOutNotice(outNotice, outNoticeLen, "Unsupported image format");
    return false;
  }

  const bool ok = ImageRenderer::drawCover(
      board.gfx(), 0, 0, board.screenWidth(), board.screenHeight(), buf, len);
  heap_caps_free(buf);
  if (ok) {
    setOutNotice(outNotice, outNoticeLen, "");
    Serial.printf("[sleep] Rendered custom wallpaper '%s' (%ux%u)\n", fullPath, imgW, imgH);
  } else {
    if (static_cast<uint32_t>(imgW) * static_cast<uint32_t>(imgH) > 2000000u) {
      setOutNotice(outNotice, outNoticeLen, "Image resolution too high (use <= 480x800)");
    } else {
      setOutNotice(outNotice, outNoticeLen, "Image decode failed");
    }
  }
  return ok;
}

}  // namespace

size_t listCustomWallpapers(BoardHal& board, WallpaperEntry* out, size_t maxEntries) {
  if (!board.isSdMounted() || out == nullptr || maxEntries == 0) {
    return 0;
  }

  board.prepareSdSpi();
  if (!SD.exists(kWallpapersDir)) {
    return 0;
  }
  File dir = SD.open(kWallpapersDir);
  if (!dir || !dir.isDirectory()) {
    if (dir) dir.close();
    return 0;
  }

  size_t count = 0;
  while (count < maxEntries) {
    File entry = dir.openNextFile();
    if (!entry) break;
    if (!entry.isDirectory()) {
      const char* name = baseName(entry.name());
      if (name[0] != '\0' && name[0] != '.' && hasImageExt(name)) {
        std::strncpy(out[count].name, name, sizeof(out[count].name) - 1);
        out[count].name[sizeof(out[count].name) - 1] = '\0';
        ++count;
      }
    }
    entry.close();
  }
  dir.close();
  return count;
}

void drawSleepWallpaper(BoardHal& board,
                        SleepWallpaperStyle style,
                        const char* subtitle,
                        const char* customFile,
                        char* outNotice,
                        size_t outNoticeLen) {
  Adafruit_GFX& gfx = board.gfx();
  const int16_t w = static_cast<int16_t>(board.screenWidth());
  const int16_t h = static_cast<int16_t>(board.screenHeight());

  setOutNotice(outNotice, outNoticeLen, "");
  board.clearBuffer();
  gfx.setTextColor(kColorBlack);
  gfx.setTextWrap(false);

  if (style == SleepWallpaperStyle::Blank) {
    return;
  }

  char fallbackReason[64] = {};
  if (style == SleepWallpaperStyle::Custom || style == SleepWallpaperStyle::Random) {
    bool rendered = false;
    if (style == SleepWallpaperStyle::Custom && customFile != nullptr && customFile[0] != '\0') {
      rendered = drawCustomFile(board, customFile, fallbackReason, sizeof(fallbackReason));
    }
    if (!rendered) {
      static WallpaperEntry list[16];
      const size_t n = listCustomWallpapers(board, list, 16);
      if (n > 0 && (style == SleepWallpaperStyle::Random || customFile == nullptr || customFile[0] == '\0')) {
        const size_t pick = (style == SleepWallpaperStyle::Random)
                                ? (static_cast<size_t>(esp_random()) % n)
                                : 0;
        rendered = drawCustomFile(board, list[pick].name, fallbackReason, sizeof(fallbackReason));
      } else if (n == 0 && fallbackReason[0] == '\0') {
        std::snprintf(fallbackReason, sizeof(fallbackReason), "No images in /wallpapers/");
      }
    }
    if (rendered) {
      // Draw a subtle bottom pill only if an explicit subtitle was passed (e.g. "Powering off...").
      if (subtitle != nullptr && subtitle[0] != '\0') {
        int16_t x1 = 0, y1 = 0;
        uint16_t tw = 0, th = 0;
        gfx.setTextSize(2);
        gfx.getTextBounds(subtitle, 0, 0, &x1, &y1, &tw, &th);
        const int16_t padX = 16;
        const int16_t boxW = static_cast<int16_t>(tw) + padX * 2;
        const int16_t boxH = 34;
        const int16_t boxX = (w - boxW) / 2;
        const int16_t boxY = h - 54;
        gfx.fillRect(boxX, boxY, boxW, boxH, kColorWhite);
        gfx.drawRect(boxX, boxY, boxW, boxH, kColorBlack);
        gfx.setCursor(boxX + padX, boxY + 9);
        gfx.print(subtitle);
      }
      return;
    }
    setOutNotice(outNotice, outNoticeLen, fallbackReason);
    // Fall back cleanly to Minimal if no valid SD image was found.
  }

  if (style == SleepWallpaperStyle::Geometric) {
    for (int16_t y = 40; y < h - 120; y += 48) {
      for (int16_t x = 32; x < w - 32; x += 48) {
        gfx.drawRect(x, y, 24, 24, kColorBlack);
      }
    }
    gfx.fillRect(60, h / 2 - 64, w - 120, 128, kColorWhite);
    gfx.drawRect(60, h / 2 - 64, w - 120, 128, kColorBlack);
    gfx.drawRect(64, h / 2 - 60, w - 128, 120, kColorBlack);
  }

  const char* title = "pocket-buddy";
  int16_t x1 = 0, y1 = 0;
  uint16_t tw = 0, th = 0;
  gfx.setTextSize(3);
  gfx.getTextBounds(title, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor((w - static_cast<int16_t>(tw)) / 2, h / 2 - 24);
  gfx.print(title);

  const char* sub = (subtitle != nullptr) ? subtitle
                    : (fallbackReason[0] != '\0' ? fallbackReason : "Press OK to wake");
  gfx.setTextSize(2);
  gfx.getTextBounds(sub, 0, 0, &x1, &y1, &tw, &th);
  gfx.setCursor((w - static_cast<int16_t>(tw)) / 2, h / 2 + 22);
  gfx.print(sub);
}

}  // namespace pocketbuddy
