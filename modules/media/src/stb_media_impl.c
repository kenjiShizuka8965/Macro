/* The one compilation unit of the stb codecs for the media module: image decode / encode, Ogg Vorbis decode. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
/* Ogg Vorbis (IMediaCodecs::DecodeAudio). Its header part is the top of the file (STB_VORBIS_HEADER_ONLY). */
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#if defined(__wasm__) && !defined(alloca) /* wasi-libc has no alloca.h */
#define alloca __builtin_alloca
#endif
#include "stb_vorbis.c"
/* QOI images (phoboslab/qoi, MIT). */
#define QOI_IMPLEMENTATION
#define QOI_NO_STDIO
#include "qoi.h"
