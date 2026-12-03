#pragma once
// Tiny self-contained OpenGL 3.3 / GLES 3.0 / WebGL2 function loader: only the entry points the 2D
// device uses. No system GL headers are needed, which keeps cross-compilation trivial.
#include <cstddef>
#include <cstdint>
#include "macro/core/PlatformEvents.hpp"

#if defined(_WIN32)
#define MACRO_GLAPI __stdcall
#else
#define MACRO_GLAPI
#endif

namespace macro::gl {

using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLboolean = unsigned char;
using GLfloat = float;
using GLbitfield = unsigned int;
using GLchar = char;
using GLubyte = unsigned char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;

inline constexpr GLenum TEXTURE_2D = 0x0DE1, RGBA = 0x1908, RED = 0x1903, R8 = 0x8229, RGBA8 = 0x8058, UNSIGNED_BYTE = 0x1401,
    FLOAT = 0x1406, UNSIGNED_INT = 0x1405, TRIANGLES = 0x0004, BLEND = 0x0BE2, SRC_ALPHA = 0x0302,
    ONE_MINUS_SRC_ALPHA = 0x0303, ONE = 1, COLOR_BUFFER_BIT = 0x4000, TEXTURE_MIN_FILTER = 0x2801,
    TEXTURE_MAG_FILTER = 0x2800, TEXTURE_WRAP_S = 0x2802, TEXTURE_WRAP_T = 0x2803, NEAREST = 0x2600,
    LINEAR = 0x2601, CLAMP_TO_EDGE = 0x812F, REPEAT = 0x2901, UNPACK_ALIGNMENT = 0x0CF5, TEXTURE0 = 0x84C0,
    VERTEX_SHADER = 0x8B31, FRAGMENT_SHADER = 0x8B30, COMPILE_STATUS = 0x8B81, LINK_STATUS = 0x8B82,
    ARRAY_BUFFER = 0x8892, ELEMENT_ARRAY_BUFFER = 0x8893, STREAM_DRAW = 0x88E0, VERSION = 0x1F02,
    RENDERER = 0x1F01, DEPTH_TEST = 0x0B71, CULL_FACE = 0x0B44, SCISSOR_TEST = 0x0C11,
    TEXTURE_SWIZZLE_RGBA = 0x8E46, GREEN = 0x1904, BLUE = 0x1905, ALPHA = 0x1906;

#define MACRO_GL_FUNCTIONS(X)                                                                         \
    X(const GLubyte*, GetString, GLenum)                                                              \
    X(void, Viewport, GLint, GLint, GLsizei, GLsizei)                                                 \
    X(void, ClearColor, GLfloat, GLfloat, GLfloat, GLfloat)                                           \
    X(void, Clear, GLbitfield)                                                                        \
    X(void, Enable, GLenum)                                                                           \
    X(void, Disable, GLenum)                                                                          \
    X(void, BlendFunc, GLenum, GLenum)                                                                \
    X(GLenum, GetError, void)                                                                         \
    X(void, GenTextures, GLsizei, GLuint*)                                                            \
    X(void, DeleteTextures, GLsizei, const GLuint*)                                                   \
    X(void, BindTexture, GLenum, GLuint)                                                              \
    X(void, TexImage2D, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)   \
    X(void, TexParameteri, GLenum, GLenum, GLint)                                                     \
    X(void, PixelStorei, GLenum, GLint)                                                               \
    X(void, ActiveTexture, GLenum)                                                                    \
    X(GLuint, CreateShader, GLenum)                                                                   \
    X(void, ShaderSource, GLuint, GLsizei, const GLchar* const*, const GLint*)                        \
    X(void, CompileShader, GLuint)                                                                    \
    X(void, GetShaderiv, GLuint, GLenum, GLint*)                                                      \
    X(void, GetShaderInfoLog, GLuint, GLsizei, GLsizei*, GLchar*)                                     \
    X(void, DeleteShader, GLuint)                                                                     \
    X(GLuint, CreateProgram, void)                                                                    \
    X(void, AttachShader, GLuint, GLuint)                                                             \
    X(void, BindAttribLocation, GLuint, GLuint, const GLchar*)                                        \
    X(void, LinkProgram, GLuint)                                                                      \
    X(void, GetProgramiv, GLuint, GLenum, GLint*)                                                     \
    X(void, GetProgramInfoLog, GLuint, GLsizei, GLsizei*, GLchar*)                                    \
    X(void, DeleteProgram, GLuint)                                                                    \
    X(void, UseProgram, GLuint)                                                                       \
    X(GLint, GetUniformLocation, GLuint, const GLchar*)                                               \
    X(void, Uniform1i, GLint, GLint)                                                                  \
    X(void, UniformMatrix3fv, GLint, GLsizei, GLboolean, const GLfloat*)                              \
    X(void, GenVertexArrays, GLsizei, GLuint*)                                                        \
    X(void, BindVertexArray, GLuint)                                                                  \
    X(void, DeleteVertexArrays, GLsizei, const GLuint*)                                               \
    X(void, GenBuffers, GLsizei, GLuint*)                                                             \
    X(void, BindBuffer, GLenum, GLuint)                                                               \
    X(void, BufferData, GLenum, GLsizeiptr, const void*, GLenum)                                      \
    X(void, DeleteBuffers, GLsizei, const GLuint*)                                                    \
    X(void, VertexAttribPointer, GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)              \
    X(void, EnableVertexAttribArray, GLuint)                                                          \
    X(void, DrawElements, GLenum, GLsizei, GLenum, const void*)

#define MACRO_GL_DECLARE(ret, name, ...) using PFN_##name = ret(MACRO_GLAPI*)(__VA_ARGS__); inline PFN_##name name = nullptr;
MACRO_GL_FUNCTIONS(MACRO_GL_DECLARE)
#undef MACRO_GL_DECLARE

/// Resolves every function through the context's loader. Returns false if any is missing.
bool LoadFunctions(const IGraphicsContext& context, const char** firstMissing);

} // namespace macro::gl
