/* Single compilation unit for the stb libraries the render module uses (fonts). Images are decoded by the media
   module (IMediaCodecs). */
#include "stb_easy_font.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* stb_easy_font functions are static; expose the one the batch renderer needs. */
int macro_easy_font_print(float x, float y, char* text, unsigned char color[4], void* vertex_buffer, int vbuf_size) {
    return stb_easy_font_print(x, y, text, color, vertex_buffer, vbuf_size);
}
int macro_easy_font_width(char* text) {
    return stb_easy_font_width(text);
}
