#pragma once
// Test programs' options: `zig build module-test -- --only=path --dump-post=post.ppm` (no environment variables).
#include <cstring>
#include <string>
#include <vector>

namespace macro::testing {

inline std::vector<std::string>& TestArgList() { static std::vector<std::string> a; return a; }
inline void InitTestArgs(int argc, char** argv) { for (int i = 1; i < argc; ++i) { TestArgList().emplace_back(argv[i]); } }
/// --name=value: the value; --name alone: "1"; absent: null.
inline const char* TestArg(const char* name) {
    const std::string key = std::string("--") + name;
    for (const std::string& a : TestArgList()) {
        if (a == key) { return "1"; }
        if (a.size() > key.size() && a.compare(0, key.size(), key) == 0 && a[key.size()] == '=') { return a.c_str() + key.size() + 1; }
    }
    return nullptr;
}

} // namespace macro::testing
