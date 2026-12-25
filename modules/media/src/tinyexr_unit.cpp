// The one compilation unit of tinyexr (vendor/tinyexr, BSD-3): OpenEXR decode for IMediaCodecs::DecodeImageHdr. ZIP
// blocks go through stb's zlib (the media module's stb_media_impl.c), so no miniz; no threads (the job system decides).
#define TINYEXR_IMPLEMENTATION
#define TINYEXR_USE_MINIZ 0
#define TINYEXR_USE_STB_ZLIB 1
#define TINYEXR_USE_THREAD 0
#define TINYEXR_USE_OPENMP 0
#include "tinyexr.h"
