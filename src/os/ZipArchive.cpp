#include "ZipArchive.h"

#include <Arduino.h>
#include <cstring>
#include <esp_heap_caps.h>
#include <MinizConfig.h>

namespace pocketbuddy {

namespace {

constexpr uint32_t kSigEocd     = 0x06054B50u;
constexpr uint32_t kSigCentral  = 0x02014B50u;
constexpr uint32_t kSigLocal    = 0x04034B50u;
constexpr size_t   kMaxExtract  = 4u * 1024u * 1024u;  // 4 MB safety cap

void* allocPsram(size_t bytes) {
  void* p = heap_caps_malloc(bytes > 0 ? bytes : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p == nullptr) {
    p = heap_caps_malloc(bytes > 0 ? bytes : 1, MALLOC_CAP_8BIT);
  }
  return p;
}

void ensureParentDirsForSd(BoardHal& board, const char* path) {
  board.prepareSdSpi();
  String s(path);
  int slash = s.indexOf('/', 1);
  while (slash > 0) {
    const String dir = s.substring(0, slash);
    if (!SD.exists(dir)) {
      SD.mkdir(dir);
    }
    slash = s.indexOf('/', slash + 1);
  }
}

}  // namespace

ZipArchive::~ZipArchive() {
  close();
}

uint16_t ZipArchive::readU16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ZipArchive::readU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

bool ZipArchive::isSafeEntryName(const char* name) {
  if (name == nullptr || name[0] == '\0' || name[0] == '/' || name[0] == '\\') {
    return false;
  }
  if (std::strstr(name, "..") != nullptr || std::strchr(name, '\\') != nullptr) {
    return false;
  }
  return true;
}

void ZipArchive::close() {
  if (file_) {
    file_.close();
  }
  if (entries_ != nullptr) {
    heap_caps_free(entries_);
    entries_ = nullptr;
  }
  count_ = 0;
  board_ = nullptr;
}

bool ZipArchive::open(BoardHal& board, const char* sdPath) {
  close();
  if (!board.isSdMounted() || sdPath == nullptr) {
    return false;
  }

  board_ = &board;
  board_->prepareSdSpi();
  file_ = SD.open(sdPath, FILE_READ);
  if (!file_) {
    return false;
  }

  const size_t fileSize = static_cast<size_t>(file_.size());
  if (fileSize < 22) {
    close();
    return false;
  }

  // Scan the tail of the file for End of Central Directory (EOCD).
  const size_t tailLen = (fileSize > 1046) ? 1046 : fileSize;
  const size_t tailOff = fileSize - tailLen;
  auto* tail = static_cast<uint8_t*>(allocPsram(tailLen));
  if (tail == nullptr) {
    close();
    return false;
  }

  board_->prepareSdSpi();
  file_.seek(tailOff);
  const size_t got = file_.read(tail, tailLen);
  if (got != tailLen) {
    heap_caps_free(tail);
    close();
    return false;
  }

  int eocdPos = -1;
  for (int i = static_cast<int>(tailLen) - 22; i >= 0; --i) {
    if (readU32(tail + i) == kSigEocd) {
      eocdPos = i;
      break;
    }
  }
  if (eocdPos < 0) {
    heap_caps_free(tail);
    close();
    return false;
  }

  const uint16_t totalEntries = readU16(tail + eocdPos + 10);
  const uint32_t cdSize       = readU32(tail + eocdPos + 12);
  const uint32_t cdOffset     = readU32(tail + eocdPos + 16);
  heap_caps_free(tail);

  if (cdOffset + cdSize > fileSize || cdSize == 0) {
    close();
    return false;
  }

  auto* cd = static_cast<uint8_t*>(allocPsram(cdSize));
  if (cd == nullptr) {
    close();
    return false;
  }

  board_->prepareSdSpi();
  file_.seek(cdOffset);
  if (file_.read(cd, cdSize) != cdSize) {
    heap_caps_free(cd);
    close();
    return false;
  }

  const size_t allocCount = (totalEntries > kMaxEntries) ? kMaxEntries : totalEntries;
  if (allocCount == 0) {
    heap_caps_free(cd);
    close();
    return false;
  }
  entries_ = static_cast<ZipEntry*>(allocPsram(allocCount * sizeof(ZipEntry)));
  if (entries_ == nullptr) {
    heap_caps_free(cd);
    close();
    return false;
  }

  size_t pos = 0;
  for (uint16_t i = 0; i < totalEntries && count_ < allocCount && (pos + 46) <= cdSize; ++i) {
    if (readU32(cd + pos) != kSigCentral) {
      break;
    }
    const uint16_t method   = readU16(cd + pos + 10);
    const uint32_t compSz   = readU32(cd + pos + 20);
    const uint32_t uncompSz = readU32(cd + pos + 24);
    const uint16_t nameLen  = readU16(cd + pos + 28);
    const uint16_t extraLen = readU16(cd + pos + 30);
    const uint16_t commLen  = readU16(cd + pos + 32);
    const uint32_t locOff   = readU32(cd + pos + 42);

    if (pos + 46 + nameLen + extraLen + commLen > cdSize) {
      break;
    }

    if (nameLen > 0 && nameLen < sizeof(entries_[0].name)) {
      ZipEntry& e = entries_[count_];
      e = ZipEntry{};
      std::memcpy(e.name, cd + pos + 46, nameLen);
      e.name[nameLen]     = '\0';
      e.method            = method;
      e.compressed_size   = compSz;
      e.uncompressed_size = uncompSz;
      e.local_hdr_offset  = locOff;
      e.is_dir            = (e.name[nameLen - 1] == '/');
      ++count_;
    }

    pos += 46 + nameLen + extraLen + commLen;
  }

  heap_caps_free(cd);
  return count_ > 0;
}

int ZipArchive::findEntry(const char* name) const {
  if (name == nullptr) return -1;
  for (size_t i = 0; i < count_; ++i) {
    if (std::strcmp(entries_[i].name, name) == 0) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

bool ZipArchive::extractToMemory(size_t idx, uint8_t** outBuf, size_t* outLen) {
  if (!file_ || idx >= count_ || outBuf == nullptr || outLen == nullptr) {
    return false;
  }

  const ZipEntry& e = entries_[idx];
  if (e.is_dir || e.uncompressed_size > kMaxExtract || e.compressed_size > kMaxExtract) {
    return false;
  }
  if (e.method != 0 && e.method != 8) {
    Serial.printf("[zip] Unsupported method %u for %s\n", static_cast<unsigned>(e.method), e.name);
    return false;
  }

  uint8_t lhdr[30];
  board_->prepareSdSpi();
  file_.seek(e.local_hdr_offset);
  if (file_.read(lhdr, sizeof(lhdr)) != sizeof(lhdr) || readU32(lhdr) != kSigLocal) {
    return false;
  }
  const uint16_t lNameLen  = readU16(lhdr + 26);
  const uint16_t lExtraLen = readU16(lhdr + 28);
  const size_t   dataOff   = e.local_hdr_offset + 30 + lNameLen + lExtraLen;

  auto* out = static_cast<uint8_t*>(allocPsram(e.uncompressed_size + 1));
  if (out == nullptr) {
    return false;
  }

  if (e.method == 0) {
    // STORE (uncompressed)
    board_->prepareSdSpi();
    file_.seek(dataOff);
    const size_t got = file_.read(out, e.uncompressed_size);
    if (got != e.uncompressed_size) {
      heap_caps_free(out);
      return false;
    }
  } else {
    // DEFLATE (raw deflate via ESP32 ROM miniz)
    auto* comp = static_cast<uint8_t*>(allocPsram(e.compressed_size));
    if (comp == nullptr) {
      heap_caps_free(out);
      return false;
    }
    board_->prepareSdSpi();
    file_.seek(dataOff);
    if (file_.read(comp, e.compressed_size) != e.compressed_size) {
      heap_caps_free(comp);
      heap_caps_free(out);
      return false;
    }

    // Allocate tinfl_decompressor (~10.8 KB) in PSRAM so we never blow Arduino's 8 KB stack.
    auto* decomp = static_cast<tinfl_decompressor*>(allocPsram(sizeof(tinfl_decompressor)));
    if (decomp == nullptr) {
      heap_caps_free(comp);
      heap_caps_free(out);
      return false;
    }
    tinfl_init(decomp);
    size_t inBytes  = e.compressed_size;
    size_t outBytes = e.uncompressed_size;
    const tinfl_status st = tinfl_decompress(
        decomp,
        comp, &inBytes,
        out, out, &outBytes,
        TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    heap_caps_free(decomp);
    heap_caps_free(comp);

    if (st != TINFL_STATUS_DONE || outBytes != e.uncompressed_size) {
      Serial.printf("[zip] Inflate failed for %s (st=%d, got=%u, exp=%u)\n",
                    e.name, static_cast<int>(st),
                    static_cast<unsigned>(outBytes),
                    static_cast<unsigned>(e.uncompressed_size));
      heap_caps_free(out);
      return false;
    }
  }

  out[e.uncompressed_size] = 0;  // Convenient NUL terminator for text/JSON
  *outBuf = out;
  *outLen = e.uncompressed_size;
  return true;
}

bool ZipArchive::extractToFile(size_t idx, const char* dstSdPath) {
  if (board_ == nullptr || dstSdPath == nullptr) {
    return false;
  }

  uint8_t* data = nullptr;
  size_t   len  = 0;
  if (!extractToMemory(idx, &data, &len)) {
    return false;
  }

  ensureParentDirsForSd(*board_, dstSdPath);
  board_->prepareSdSpi();
  if (SD.exists(dstSdPath)) {
    SD.remove(dstSdPath);
  }
  File out = SD.open(dstSdPath, FILE_WRITE);
  if (!out) {
    heap_caps_free(data);
    return false;
  }

  const size_t written = (len > 0) ? out.write(data, len) : 0;
  out.close();
  heap_caps_free(data);
  return written == len;
}

}  // namespace pocketbuddy
