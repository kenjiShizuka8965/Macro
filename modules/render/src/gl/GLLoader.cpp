#include "GLLoader.hpp"

namespace macro::gl {

bool LoadFunctions(const IGraphicsContext& context, const char** firstMissing) {
    bool ok = true;
#define MACRO_GL_LOAD(ret, name, ...)                                                                 \
    name = reinterpret_cast<PFN_##name>(context.GetProcAddress("gl" #name));                          \
    if (!name && ok) { ok = false; if (firstMissing) { *firstMissing = "gl" #name; } }
    MACRO_GL_FUNCTIONS(MACRO_GL_LOAD)
#undef MACRO_GL_LOAD
#define MACRO_GL_LOAD_OPTIONAL(ret, name, ...) name = reinterpret_cast<PFN_##name>(context.GetProcAddress("gl" #name));
    MACRO_GL_OPTIONAL_FUNCTIONS(MACRO_GL_LOAD_OPTIONAL)
#undef MACRO_GL_LOAD_OPTIONAL
    return ok;
}

} // namespace macro::gl
