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
using GLuint64 = unsigned long long;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;

inline constexpr GLenum TEXTURE_2D = 0x0DE1, RGBA = 0x1908, RED = 0x1903, R8 = 0x8229, RGBA8 = 0x8058, UNSIGNED_BYTE = 0x1401,
    FLOAT = 0x1406, UNSIGNED_INT = 0x1405, TRIANGLES = 0x0004, LINES_ = 0x0001, POINTS_ = 0x0000, BLEND = 0x0BE2, SRC_ALPHA = 0x0302,
    ONE_MINUS_SRC_ALPHA = 0x0303, DST_COLOR = 0x0306, ONE = 1, COLOR_BUFFER_BIT = 0x4000, TEXTURE_MIN_FILTER = 0x2801,
    TEXTURE_MAG_FILTER = 0x2800, TEXTURE_WRAP_S = 0x2802, TEXTURE_WRAP_T = 0x2803, NEAREST = 0x2600,
    LINEAR = 0x2601, CLAMP_TO_EDGE = 0x812F, REPEAT = 0x2901, UNPACK_ALIGNMENT = 0x0CF5, TEXTURE0 = 0x84C0,
    VERTEX_SHADER = 0x8B31, FRAGMENT_SHADER = 0x8B30, COMPILE_STATUS = 0x8B81, LINK_STATUS = 0x8B82,
    ARRAY_BUFFER = 0x8892, ELEMENT_ARRAY_BUFFER = 0x8893, STREAM_DRAW = 0x88E0, VERSION = 0x1F02,
    RENDERER = 0x1F01, DEPTH_TEST = 0x0B71, CULL_FACE = 0x0B44, SCISSOR_TEST = 0x0C11,
    TEXTURE_SWIZZLE_RGBA = 0x8E46, GREEN = 0x1904, BLUE = 0x1905, ALPHA = 0x1906, RGBA16F = 0x881A,
    DYNAMIC_DRAW = 0x88E8, STATIC_DRAW = 0x88E4, PACK_ALIGNMENT = 0x0D05, RGBA32F = 0x8814, TRIANGLE_STRIP = 0x0005,
    // 3D: framebuffers, depth, culling, shadow comparison, mipmaps
    FRAMEBUFFER = 0x8D40, RENDERBUFFER = 0x8D41, COLOR_ATTACHMENT0 = 0x8CE0, DEPTH_ATTACHMENT = 0x8D00,
    FRAMEBUFFER_COMPLETE = 0x8CD5, DEPTH_COMPONENT = 0x1902, DEPTH_COMPONENT24 = 0x81A6, DEPTH_BUFFER_BIT = 0x0100,
    LEQUAL = 0x0203, LESS = 0x0201, BACK = 0x0405, FRONT = 0x0404, CW = 0x0900, CCW = 0x0901, NONE = 0,
    TEXTURE_COMPARE_MODE = 0x884C, TEXTURE_COMPARE_FUNC = 0x884D, COMPARE_REF_TO_TEXTURE = 0x884E,
    LINEAR_MIPMAP_LINEAR = 0x2703, POLYGON_OFFSET_FILL = 0x8037, UNSIGNED_SHORT = 0x1403,
    // NV12 conversion pass: two-channel textures and the state it saves / restores
    RG = 0x8227, RG8 = 0x822B, FRAMEBUFFER_BINDING = 0x8CA6, VIEWPORT = 0x0BA2, CURRENT_PROGRAM = 0x8B8D,
    VERTEX_ARRAY_BINDING = 0x85B5, ACTIVE_TEXTURE = 0x84E0, TEXTURE_BINDING_2D = 0x8069;

#define MACRO_GL_FUNCTIONS(X)                                                                         \
    X(const GLubyte*, GetString, GLenum)                                                              \
    X(void, Viewport, GLint, GLint, GLsizei, GLsizei)                                                 \
    X(void, ClearColor, GLfloat, GLfloat, GLfloat, GLfloat)                                           \
    X(void, Clear, GLbitfield)                                                                        \
    X(void, Enable, GLenum)                                                                           \
    X(void, Disable, GLenum)                                                                          \
    X(void, Scissor, GLint, GLint, GLsizei, GLsizei)                                                  \
    X(void, BlendFunc, GLenum, GLenum)                                                                \
    X(GLenum, GetError, void)                                                                         \
    X(void, GenTextures, GLsizei, GLuint*)                                                            \
    X(void, DeleteTextures, GLsizei, const GLuint*)                                                   \
    X(void, BindTexture, GLenum, GLuint)                                                              \
    X(void, TexImage2D, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)   \
    X(void, TexSubImage2D, GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*) \
    X(void, TexParameteri, GLenum, GLenum, GLint)                                                     \
    X(void, PixelStorei, GLenum, GLint)                                                               \
    X(void, ReadPixels, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)                        \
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
    X(void, BufferSubData, GLenum, GLintptr, GLsizeiptr, const void*)                                 \
    X(void, DeleteBuffers, GLsizei, const GLuint*)                                                    \
    X(void, VertexAttribPointer, GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)              \
    X(void, EnableVertexAttribArray, GLuint)                                                          \
    X(void, DrawElements, GLenum, GLsizei, GLenum, const void*)                                       \
    X(void, DrawArrays, GLenum, GLint, GLsizei)                                                       \
    X(void, DrawArraysInstanced, GLenum, GLint, GLsizei, GLsizei)                                     \
    X(void, VertexAttribDivisor, GLuint, GLuint)                                                      \
    X(void, Uniform1f, GLint, GLfloat)                                                                \
    X(void, Uniform2f, GLint, GLfloat, GLfloat)                                                       \
    X(void, Uniform3f, GLint, GLfloat, GLfloat, GLfloat)                                              \
    X(void, Uniform4f, GLint, GLfloat, GLfloat, GLfloat, GLfloat)                                     \
    X(void, Uniform4fv, GLint, GLsizei, const GLfloat*)                                               \
    X(void, UniformMatrix4fv, GLint, GLsizei, GLboolean, const GLfloat*)                              \
    X(void, GenFramebuffers, GLsizei, GLuint*)                                                        \
    X(void, DeleteFramebuffers, GLsizei, const GLuint*)                                               \
    X(void, BindFramebuffer, GLenum, GLuint)                                                          \
    X(void, FramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint)                              \
    X(void, FramebufferRenderbuffer, GLenum, GLenum, GLenum, GLuint)                                  \
    X(GLenum, CheckFramebufferStatus, GLenum)                                                         \
    X(void, GenRenderbuffers, GLsizei, GLuint*)                                                       \
    X(void, DeleteRenderbuffers, GLsizei, const GLuint*)                                              \
    X(void, BindRenderbuffer, GLenum, GLuint)                                                         \
    X(void, RenderbufferStorage, GLenum, GLenum, GLsizei, GLsizei)                                    \
    X(void, DrawBuffers, GLsizei, const GLenum*)                                                      \
    X(void, DepthFunc, GLenum)                                                                        \
    X(void, DepthMask, GLboolean)                                                                     \
    X(void, CullFace, GLenum)                                                                         \
    X(void, FrontFace, GLenum)                                                                        \
    X(void, PolygonOffset, GLfloat, GLfloat)                                                          \
    X(void, GenerateMipmap, GLenum)                                                                   \
    X(void, GetIntegerv, GLenum, GLint*)                                                              \
    X(GLboolean, IsEnabled, GLenum)

/// Optional: may be missing (WebGL without the timer extension); callers check for null.
#define MACRO_GL_OPTIONAL_FUNCTIONS(X)                                                                \
    X(void, GenQueries, GLsizei, GLuint*)                                                             \
    X(void, DeleteQueries, GLsizei, const GLuint*)                                                    \
    X(void, BeginQuery, GLenum, GLuint)                                                               \
    X(void, EndQuery, GLenum)                                                                         \
    X(void, GetQueryObjectiv, GLuint, GLenum, GLint*)                                                 \
    X(void, GetQueryObjectui64v, GLuint, GLenum, GLuint64*)                                           \
    X(void, CopyTexSubImage2D, GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei) /* colour-vision pass */

#define MACRO_GL_DECLARE(ret, name, ...) using PFN_##name = ret(MACRO_GLAPI*)(__VA_ARGS__); inline PFN_##name name = nullptr;
MACRO_GL_FUNCTIONS(MACRO_GL_DECLARE)
MACRO_GL_OPTIONAL_FUNCTIONS(MACRO_GL_DECLARE)
#undef MACRO_GL_DECLARE

/// Resolves every function through the context's loader. Returns false if any is missing.
bool LoadFunctions(const IGraphicsContext& context, const char** firstMissing);

} // namespace macro::gl
