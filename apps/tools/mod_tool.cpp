// mod_tool: for mod authors and for checking mods before shipping them.
//
//   mod_tool keygen my.key                    a new signing key pair (keep my.key private; it holds the public key too)
//   mod_tool sign mods/my-mod my.key          writes "authorKey" and "signature" into mods/my-mod/mod.json
//   mod_tool verify mods/my-mod               checks the signature against the files (exit 1 if wrong or unsigned)
//   mod_tool pack mods/my-mod my-mod.macromod one file to share (P2P, forums); verify it first if signed
//   mod_tool install my-mod.macromod mods     unpacks safely into mods/<id> (no absolute paths, no "..", size caps)
//   mod_tool check mods [--game 1.0.0]        lists the mods in a folder, their load order and every problem
//   mod_tool header OUT.h [--caps a,b] [--parts vec,noise,color]
//                                             the engine's core API header for mods, limited to those capabilities and
//                                             C++ SDK parts (zig build -Dmod-caps / -Dmod-sdk-parts run this). A game
//                                             with its own functions writes its header with ModApi::CHeader instead.
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#include "macro/core/Json.hpp"
#include "macro/core/Utf8Path.hpp"
#include "macro/mods/ModApi.hpp"
#include "macro/mods/ModManager.hpp"
#include "macro/net/ModSigning.hpp"

using namespace macro;

namespace {

std::vector<std::string> SplitList(std::string_view s) {
    std::vector<std::string> out;
    while (!s.empty()) {
        const std::size_t c = s.find(',');
        if (std::string_view part = s.substr(0, c); !part.empty()) { out.emplace_back(part); }
        s = c == std::string_view::npos ? std::string_view() : s.substr(c + 1);
    }
    return out;
}

int Header(int argc, char** argv) {
    mods::ModApi api;
    mods::AddCoreApi(api);
    mods::ModProfile profile;
    profile.name = "custom";
    for (const auto& f : api.Functions()) { if (std::find(profile.capabilities.begin(), profile.capabilities.end(), f.capability) == profile.capabilities.end()) { profile.capabilities.push_back(f.capability); } }
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string opt = argv[i];
        if (opt == "--caps") { profile.capabilities = SplitList(argv[i + 1]); }
        else if (opt == "--parts") { profile.sdkParts = SplitList(argv[i + 1]); if (profile.sdkParts.empty()) { profile.sdkParts = {"none"}; } }
        else { return 2; }
    }
    const std::string h = api.CHeader(argc > 3 ? &profile : nullptr); // (no options: the full header, as checked in)
    std::FILE* f = OpenFileUtf8(argv[2], "wb");
    if (!f || std::fwrite(h.data(), 1, h.size(), f) != h.size()) { if (f) { std::fclose(f); } return 1; }
    return std::fclose(f) == 0 ? 0 : 1;
}

int Usage() {
    std::fprintf(stderr,
                 "usage: mod_tool keygen KEYFILE\n"
                 "       mod_tool sign MODFOLDER KEYFILE\n"
                 "       mod_tool verify MODFOLDER\n"
                 "       mod_tool pack MODFOLDER OUT.macromod\n"
                 "       mod_tool install FILE.macromod MODSFOLDER\n"
                 "       mod_tool check MODSFOLDER [--game VERSION]\n"
                 "       mod_tool header OUT.h [--caps a,b] [--parts vec,noise,color]\n");
    return 2;
}

bool ReadAll(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { return false; }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

int Keygen(const std::string& file) {
    std::array<std::uint8_t, 32> seed{};
    std::random_device rd; // the OS's secure source (getrandom / arc4random / rand_s)
    for (std::size_t i = 0; i < seed.size(); i += 4) {
        const std::uint32_t v = rd();
        for (int k = 0; k < 4; ++k) { seed[i + std::size_t(k)] = std::uint8_t(v >> (8 * k)); }
    }
    const net::ModSigningKeys keys = net::GenerateModSigningKeys(seed);
    seed.fill(0);
    std::ofstream out(file, std::ios::binary);
    out << Json::MakeObject({{"public", Json::MakeString(keys.publicHex)}, {"secret", Json::MakeString(keys.secretHex)}}).Dump() << "\n";
    if (!out) { std::fprintf(stderr, "could not write %s\n", file.c_str()); return 1; }
    std::printf("public key: %s\nkeep %s private (it signs as you)\n", keys.publicHex.c_str(), file.c_str());
    return 0;
}

int Sign(const std::string& folder, const std::string& keyFile) {
    std::string text;
    if (!ReadAll(keyFile, text)) { std::fprintf(stderr, "cannot read %s\n", keyFile.c_str()); return 1; }
    const Json key = Json::Parse(text);
    std::string error;
    if (!net::SignModFolder(folder, key["secret"].String(""), &error)) { std::fprintf(stderr, "sign: %s\n", error.c_str()); return 1; }
    std::printf("signed %s with %s\n", folder.c_str(), std::string(key["public"].String("")).c_str());
    return 0;
}

int Verify(const std::string& folder) {
    std::string text;
    if (!ReadAll(folder + "/mod.json", text)) { std::fprintf(stderr, "no mod.json in %s\n", folder.c_str()); return 1; }
    const Json manifest = Json::Parse(text);
    const std::string key(manifest["authorKey"].String("")), signature(manifest["signature"].String(""));
    if (key.empty() || signature.empty()) { std::printf("%s: unsigned\n", folder.c_str()); return 1; }
    const bool ok = net::VerifyModSignature(mods::ModManager::SignedMessage(folder), key, signature);
    std::printf("%s: %s (author key %s)\n", folder.c_str(), ok ? "signature good" : "SIGNATURE DOES NOT MATCH THE FILES", key.c_str());
    return ok ? 0 : 1;
}

int Pack(const std::string& folder, const std::string& out) {
    std::vector<std::uint8_t> bytes;
    std::string error;
    if (!mods::ModManager::Pack(folder, bytes, &error)) { std::fprintf(stderr, "pack: %s\n", error.c_str()); return 1; }
    std::ofstream f(out, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!f) { std::fprintf(stderr, "could not write %s\n", out.c_str()); return 1; }
    std::printf("%s: %zu bytes\n", out.c_str(), bytes.size());
    return 0;
}

int Install(const std::string& file, const std::string& modsFolder) {
    std::string text;
    if (!ReadAll(file, text)) { std::fprintf(stderr, "cannot read %s\n", file.c_str()); return 1; }
    std::string id, error;
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    if (!mods::ModManager::Install(bytes, modsFolder, &id, &error)) { std::fprintf(stderr, "install: %s\n", error.c_str()); return 1; }
    std::printf("installed %s into %s/%s\n", id.c_str(), modsFolder.c_str(), id.c_str());
    return 0;
}

int Check(const std::string& folder, const std::string& game) {
    mods::ModManagerConfig cfg;
    cfg.modFolders = {folder};
    cfg.gameVersion = game;
    cfg.verifySignature = net::VerifyModSignature;
    // every profile name a mod might use is accepted here (the game decides the real list)
    mods::ModManager scan(cfg);
    scan.Scan();
    for (const ModInfo& m : scan.Mods()) {
        if (!m.manifest.profile.empty()) { mods::ModProfile p; p.name = m.manifest.profile; cfg.profiles.push_back(p); }
    }
    mods::ModManager mm(cfg);
    mm.Scan();
    for (const ModInfo& m : mm.Mods()) { mm.SetEnabled(m.manifest.id, true); }
    const std::vector<std::string> problems = mm.Apply();
    mm.Shutdown();
    std::printf("%zu mod(s) in %s (game version %s)\n", mm.Mods().size(), folder.c_str(), game.c_str());
    for (const ModInfo& m : mm.Mods()) {
        std::printf("  %-24s %-10s %s%s\n", m.manifest.id.c_str(), m.manifest.version.c_str(), m.manifest.profile.empty() ? "(content only)" : m.manifest.profile.c_str(),
                    m.signature == ModInfo::Signature::Valid ? "  signed" : m.signature == ModInfo::Signature::Invalid ? "  BAD SIGNATURE" : "");
    }
    std::printf("load order:");
    for (const std::string& id : mm.LoadOrder()) { std::printf(" %s", id.c_str()); }
    std::printf("\n");
    for (const std::string& p : problems) { std::printf("problem: %s\n", p.c_str()); }
    std::printf("(host functions are the game's: imports are checked when the game loads the mods)\n");
    return problems.empty() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    Utf8Args utf8Args(argc, argv);
    argc = utf8Args.Count(), argv = utf8Args.Argv();
    if (argc < 3) { return Usage(); }
    const std::string cmd = argv[1];
    if (cmd == "keygen" && argc == 3) { return Keygen(argv[2]); }
    if (cmd == "sign" && argc == 4) { return Sign(argv[2], argv[3]); }
    if (cmd == "verify" && argc == 3) { return Verify(argv[2]); }
    if (cmd == "pack" && argc == 4) { return Pack(argv[2], argv[3]); }
    if (cmd == "install" && argc == 4) { return Install(argv[2], argv[3]); }
    if (cmd == "header" && argc >= 3 && argc % 2 == 1) { return Header(argc, argv); }
    if (cmd == "check" && (argc == 3 || (argc == 5 && std::string(argv[3]) == "--game"))) { return Check(argv[2], argc == 5 ? argv[4] : "1.0.0"); }
    return Usage();
}
