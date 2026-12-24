#pragma once
// Signing mods so players can tell who made one and that nobody changed it on the way (P2P sharing, forums).
// EdDSA (Monocypher: Curve25519 with BLAKE2b) over ModManager::SignedMessage(folder): every file's path, size and
// bytes, with mod.json's own "signature" member left out.
//   const auto keys = GenerateModSigningKeys(random32);   // keep keys.secretHex private; publish keys.publicHex
//   SignModFolder("mods/my-mod", keys.secretHex);          // writes "authorKey" and "signature" into mod.json
//   ModManagerConfig::verifySignature = VerifyModSignature;
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace macro::net {

struct ModSigningKeys { std::string publicHex, secretHex; };
/// `seed` must come from a secure random source.
ModSigningKeys GenerateModSigningKeys(const std::array<std::uint8_t, 32>& seed);
bool SignModFolder(const std::string& folder, std::string_view secretHex, std::string* error = nullptr);
bool VerifyModSignature(std::span<const std::uint8_t> message, std::string_view publicHex, std::string_view signatureHex);

} // namespace macro::net
