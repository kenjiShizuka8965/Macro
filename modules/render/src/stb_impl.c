/* Single compilation unit for vendored stb libraries used by the render module. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#include "stb_image.h"
#include "stb_easy_font.h"

/* stb_easy_font functions are static; expose the one the batch renderer needs. */
int macro_easy_font_print(float x, float y, char* text, unsigned char color[4], void* vertex_buffer, int vbuf_size) {
    return stb_easy_font_print(x, y, text, color, vertex_buffer, vbuf_size);
}
