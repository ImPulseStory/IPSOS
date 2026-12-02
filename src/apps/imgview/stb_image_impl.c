/* Keep the image decoder inside the imgview application ELF, never in kernel. */
/* TinyCC's i386 predefined macros omit this GCC-compatible limits macro. */
#ifndef __SHRT_MAX__
#define __SHRT_MAX__ 32767
#endif
#include <stdlib.h>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 8192
#define STB_IMAGE_IMPLEMENTATION
#include "../../../external/src/stb/stb_image.h"
