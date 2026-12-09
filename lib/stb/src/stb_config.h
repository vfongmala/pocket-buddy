#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* pb_stb_malloc(size_t sz);
void* pb_stb_realloc(void* p, size_t newsz);
void  pb_stb_free(void* p);

#ifdef __cplusplus
}
#endif

#define STBTT_malloc(x, u)  ((void)(u), pb_stb_malloc(x))
#define STBTT_free(x, u)    ((void)(u), pb_stb_free(x))

#define STBI_MALLOC(sz)          pb_stb_malloc(sz)
#define STBI_REALLOC(p, newsz)   pb_stb_realloc((p), (newsz))
#define STBI_FREE(p)             pb_stb_free(p)
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF

#include "stb_truetype.h"
#include "stb_image.h"
