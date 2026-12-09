#include <esp_heap_caps.h>
#include <stddef.h>

void* pb_stb_malloc(size_t sz) {
  void* p = heap_caps_malloc(sz > 0 ? sz : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p == NULL) {
    p = heap_caps_malloc(sz > 0 ? sz : 1, MALLOC_CAP_8BIT);
  }
  return p;
}

void* pb_stb_realloc(void* p, size_t newsz) {
  void* r = heap_caps_realloc(p, newsz > 0 ? newsz : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (r == NULL) {
    r = heap_caps_realloc(p, newsz > 0 ? newsz : 1, MALLOC_CAP_8BIT);
  }
  return r;
}

void pb_stb_free(void* p) {
  if (p != NULL) {
    heap_caps_free(p);
  }
}

#define STB_TRUETYPE_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#include "stb_config.h"
