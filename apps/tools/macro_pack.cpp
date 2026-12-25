// macro_pack: build, check and key game pack files (core/Pack.hpp, net/PackCrypto.hpp).
//   macro_pack keygen game.key                 new keys: signing secret + encryption key (keep it out of git: *.key)
//   macro_pack build data/ game.mpak [--key game.key] [--no-encrypt]
//                                              every file under data/ (paths relative to it), LZ4 where it helps;
//                                              with a key: signed, and encrypted unless --no-encrypt
//   macro_pack list game.mpak                  entries
//   macro_pack verify game.mpak [--key game.key]
//                                              opens it (signature against the key's public half) and reads every entry
//   macro_pack header game.key pack_keys.h     what the game binary needs to open its packs: the PUBLIC key and the
//                                              encryption key, as a C++ header (generate it into a gitignored folder)
// The signing secret never goes into the header or the game: only the build machine that runs `build` has it.
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <random>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "macro/core/Pack.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/net/PackCrypto.hpp"

using namespace macro;

namespace {

int Usage() {
    std::fprintf(stderr, "usage: macro_pack keygen KEYFILE\n"
                         "       macro_pack build FOLDER OUT.mpak [--key KEYFILE] [--no-encrypt]\n"
                         "       macro_pack list PACK\n"
                         "       macro_pack verify PACK [--key KEYFILE]\n"
                         "       macro_pack header KEYFILE OUT.h\n");
    return 2;
}

std::string Hex(const std::uint8_t* p, std::size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) { s += d[p[i] >> 4], s += d[p[i] & 15]; }
    return s;
}
template <std::size_t N> bool Unhex(std::string_view s, std::array<std::uint8_t, N>& out) {
    if (s.size() != N * 2) { return false; }
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (std::size_t i = 0; i < N; ++i) {
        const int hi = v(s[i * 2]), lo = v(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) { return false; }
        out[i] = std::uint8_t(hi * 16 + lo);
    }
    return true;
}

struct KeyFile { std::array<std::uint8_t, 32> seed{}, encryption{}, publicKey{}; };

std::optional<KeyFile> LoadKey(const std::string& path) {
    std::string text;
    if (!ReadFileUtf8(path, text)) { std::fprintf(stderr, "cannot read %s\n", path.c_str()); return std::nullopt; }
    KeyFile k;
    bool seed = false, enc = false;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = text.find('\n', at);
        const std::string_view line(text.data() + at, (end == std::string::npos ? text.size() : end) - at);
        at = end == std::string::npos ? text.size() : end + 1;
        if (line.starts_with("signing-seed ")) { seed = Unhex(line.substr(13), k.seed); }
        if (line.starts_with("encryption ")) { enc = Unhex(line.substr(11), k.encryption); }
    }
    if (!seed || !enc) { std::fprintf(stderr, "%s is not a macro_pack key file\n", path.c_str()); return std::nullopt; }
    k.publicKey = *net::GeneratePackSigningKeys(k.seed).publicKey;
    return k;
}

bool WriteBytes(const std::string& path, const void* data, std::size_t size) {
    std::FILE* f = OpenFileUtf8(path, "wb");
    if (!f) { return false; }
    const bool ok = std::fwrite(data, 1, size, f) == size;
    return std::fclose(f) == 0 && ok;
}

void RandomBytes(std::uint8_t* out, std::size_t n) { net::MonocypherPackCrypto({}).random(out, n); }

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) { return Usage(); }
    const std::string cmd = argv[1];
    auto option = [&](const char* name) -> std::optional<std::string> {
        for (int i = 3; i + 1 < argc; ++i) { if (std::strcmp(argv[i], name) == 0) { return std::string(argv[i + 1]); } }
        return std::nullopt;
    };
    auto flag = [&](const char* name) { for (int i = 3; i < argc; ++i) { if (std::strcmp(argv[i], name) == 0) { return true; } } return false; };

    if (cmd == "keygen") {
        const std::string path = argv[2];
        std::error_code ec;
        if (std::filesystem::exists(PathFromUtf8(path), ec)) { std::fprintf(stderr, "%s exists: not overwriting a key (packs made with it would no longer open)\n", path.c_str()); return 1; }
        KeyFile k;
        RandomBytes(k.seed.data(), 32), RandomBytes(k.encryption.data(), 32);
        k.publicKey = *net::GeneratePackSigningKeys(k.seed).publicKey;
        const std::string text = "macro-pack-key 1\n# KEEP SECRET: whoever has this file can sign packs the game will trust. Never commit it.\nsigning-seed " +
                                 Hex(k.seed.data(), 32) + "\nencryption " + Hex(k.encryption.data(), 32) + "\npublic " + Hex(k.publicKey.data(), 32) + "\n";
        if (!WriteBytes(path, text.data(), text.size())) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); return 1; }
#if !defined(_WIN32)
        chmod(path.c_str(), 0600);
#endif
        std::printf("wrote %s (public key %s)\n", path.c_str(), Hex(k.publicKey.data(), 32).c_str());
        return 0;
    }
    if (cmd == "header") {
        if (argc < 4) { return Usage(); }
        const auto k = LoadKey(argv[2]);
        if (!k) { return 1; }
        auto arr = [](const std::array<std::uint8_t, 32>& a) { std::string s = "{"; for (std::size_t i = 0; i < 32; ++i) { s += (i ? "," : "") + std::to_string(a[i]); } return s + "}"; };
        const std::string text = "#pragma once\n// Generated by macro_pack header: what this game needs to open its packs. Do not commit (gitignore it).\n"
                                 "// The public key only checks signatures; the encryption key keeps casual eyes off the assets.\n#include <array>\n#include <cstdint>\n"
                                 "namespace game_pack_keys {\ninline constexpr std::array<std::uint8_t, 32> kPublicKey = " + arr(k->publicKey) +
                                 ";\ninline constexpr std::array<std::uint8_t, 32> kEncryptionKey = " + arr(k->encryption) + ";\n} // namespace game_pack_keys\n";
        if (!WriteBytes(argv[3], text.data(), text.size())) { std::fprintf(stderr, "cannot write %s\n", argv[3]); return 1; }
        std::printf("wrote %s\n", argv[3]);
        return 0;
    }
    if (cmd == "build") {
        if (argc < 4) { return Usage(); }
        const std::filesystem::path root = PathFromUtf8(argv[2]);
        std::optional<KeyFile> key;
        if (const auto kp = option("--key")) { key = LoadKey(*kp); if (!key) { return 1; } }
        PackWriter w;
        std::error_code ec;
        std::size_t raw = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(root, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file()) { continue; }
            std::string rel = Utf8FromPath(std::filesystem::relative(it->path(), root));
            for (char& c : rel) { if (c == '\\') { c = '/'; } }
            std::string bytes;
            if (!ReadFileUtf8(Utf8FromPath(it->path()), bytes)) { std::fprintf(stderr, "cannot read %s\n", rel.c_str()); return 1; }
            raw += bytes.size();
            w.Add(rel, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
        }
        if (ec) { std::fprintf(stderr, "cannot list %s: %s\n", argv[2], ec.message().c_str()); return 1; }
        const std::size_t count = w.Count();
        std::vector<std::uint8_t> file;
        if (key) {
            const PackCrypto crypto = net::MonocypherPackCrypto({.publicKey = key->publicKey, .secretKey = net::GeneratePackSigningKeys(key->seed).secretKey, .encryptionKey = key->encryption});
            file = w.Finish(&crypto, !flag("--no-encrypt"));
        } else {
            file = w.Finish();
        }
        if (!WriteBytes(argv[3], file.data(), file.size())) { std::fprintf(stderr, "cannot write %s\n", argv[3]); return 1; }
        std::printf("%s: %zu files, %zu -> %zu bytes%s\n", argv[3], count, raw, file.size(), key ? (flag("--no-encrypt") ? ", signed" : ", signed + encrypted") : "");
        return 0;
    }
    if (cmd == "list" || cmd == "verify") {
        std::optional<KeyFile> key;
        if (const auto kp = option("--key")) { key = LoadKey(*kp); if (!key) { return 1; } }
        std::optional<PackCrypto> crypto;
        if (key) { crypto = net::MonocypherPackCrypto({.publicKey = key->publicKey, .encryptionKey = key->encryption}); }
        std::string err;
        auto pack = PackMount::OpenFile(argv[2], crypto ? &*crypto : nullptr, &err);
        if (!pack) { std::fprintf(stderr, "%s: %s\n", argv[2], err.c_str()); return 1; }
        int bad = 0;
        for (const std::string& f : pack->List("")) {
            const auto data = cmd == "verify" ? pack->Read(f) : std::nullopt;
            if (cmd == "verify" && !data) { ++bad, std::fprintf(stderr, "  damaged: %s\n", f.c_str()); }
            if (cmd == "list") { std::printf("%s\n", f.c_str()); }
        }
        if (cmd == "verify") { std::printf("%s: %zu entries%s%s, %s\n", argv[2], pack->Count(), pack->Signed() ? ", signature ok" : ", unsigned", pack->Encrypted() ? ", encrypted" : "", bad ? "DAMAGED" : "all readable"); }
        return bad ? 1 : 0;
    }
    return Usage();
}
