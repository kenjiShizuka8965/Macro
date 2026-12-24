#include "macro/net/ModSigning.hpp"
#include <cstdio>
#include "macro/core/Utf8Path.hpp"
#include <vector>
#include "macro/core/Json.hpp"
#include "macro/core/mods/ModManager.hpp"
#include "monocypher.h"

namespace macro::net {

namespace {
std::string Hex(const std::uint8_t* p, std::size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) { s += digits[p[i] >> 4], s += digits[p[i] & 15]; }
    return s;
}
bool Unhex(std::string_view s, std::uint8_t* out, std::size_t n) {
    if (s.size() != n * 2) { return false; }
    for (std::size_t i = 0; i < n; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = s[i * 2 + std::size_t(k)];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) { return false; }
            v = v * 16 + d;
        }
        out[i] = std::uint8_t(v);
    }
    return true;
}
} // namespace

ModSigningKeys GenerateModSigningKeys(const std::array<std::uint8_t, 32>& seed) {
    std::uint8_t s[32], secret[64], pub[32];
    std::copy(seed.begin(), seed.end(), s);
    crypto_eddsa_key_pair(secret, pub, s); // wipes s
    ModSigningKeys keys{Hex(pub, 32), Hex(secret, 64)};
    crypto_wipe(secret, sizeof secret);
    return keys;
}

bool SignModFolder(const std::string& folder, std::string_view secretHex, std::string* error) {
    auto fail = [&](const char* why) { if (error) { *error = why; } return false; };
    std::uint8_t secret[64];
    if (!Unhex(secretHex, secret, 64)) { return fail("bad secret key"); }
    const std::string path = folder + "/mod.json";
    std::string text;
    {
        std::FILE* in = OpenFileUtf8(path, "rb"); // (UTF-8 paths: Windows' narrow fopen / ifstream would not open non-ASCII ones)
        if (!in) { return fail("no mod.json"); }
        char buf[4096];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;) { text.append(buf, n); }
        std::fclose(in);
    }
    auto writeText = [&](const std::string& t) {
        if (std::FILE* out = OpenFileUtf8(path, "wb")) { std::fwrite(t.data(), 1, t.size(), out), std::fclose(out); }
    };
    const Json manifest = Json::Parse(text);
    if (!manifest.IsObject()) { return fail("mod.json is not an object"); }
    // the author key is part of what is signed: write it first
    std::vector<Json::Member> members;
    for (const Json::Member& m : manifest.Members()) { if (m.first != "signature" && m.first != "authorKey") { members.push_back(m); } }
    members.emplace_back("authorKey", Json::MakeString(Hex(secret + 32, 32)));
    writeText(Json::MakeObject(members).Dump());
    const std::vector<std::uint8_t> message = mods::ModManager::SignedMessage(folder);
    std::uint8_t signature[64];
    crypto_eddsa_sign(signature, secret, message.data(), message.size());
    crypto_wipe(secret, sizeof secret);
    members.emplace_back("signature", Json::MakeString(Hex(signature, 64)));
    writeText(Json::MakeObject(members).Dump());
    return true;
}

bool VerifyModSignature(std::span<const std::uint8_t> message, std::string_view publicHex, std::string_view signatureHex) {
    std::uint8_t pub[32], sig[64];
    if (!Unhex(publicHex, pub, 32) || !Unhex(signatureHex, sig, 64)) { return false; }
    return crypto_eddsa_check(sig, pub, message.data(), message.size()) == 0;
}

} // namespace macro::net
