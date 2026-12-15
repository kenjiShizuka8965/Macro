#pragma once
// UTF-8 everywhere for file names: the engine keeps paths as UTF-8 std::string; these convert at the OS edge. On
// Windows the narrow APIs (argv, std::filesystem::path(std::string), path::string(), fopen, std::ifstream) use the
// ANSI code page, so "Unicode❤♻Test.glb" or a user folder with non-Latin letters would not open; elsewhere they are
// UTF-8 already and these are plain conversions.
//
//   int main(int argc, char** argv) {
//       macro::Utf8Args args(argc, argv);         // first line of every main: argv as UTF-8
//       argc = args.Count(), argv = args.Argv();
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace macro {

std::filesystem::path PathFromUtf8(std::string_view utf8);
std::string Utf8FromPath(const std::filesystem::path& path);
/// fopen with a UTF-8 file name (_wfopen on Windows).
std::FILE* OpenFileUtf8(const std::string& utf8Path, const char* mode);
/// The whole file, or false.
bool ReadFileUtf8(const std::string& utf8Path, std::string& out);

/// The program's arguments as UTF-8 (Windows: rebuilt from GetCommandLineW; elsewhere argv as it is).
class Utf8Args {
public:
    Utf8Args(int argc, char** argv);
    int Count() const { return int(m_args.size()); }
    char** Argv() { return m_ptrs.data(); }

private:
    std::vector<std::string> m_args;
    std::vector<char*> m_ptrs;
};

} // namespace macro
