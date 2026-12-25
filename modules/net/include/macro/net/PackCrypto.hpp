#pragma once
// Monocypher behind core's PackCrypto (Pack.hpp): EdDSA (Curve25519 + BLAKE2b) signatures over the pack index,
// BLAKE2b-256 entry hashes, XChaCha20-Poly1305 entry encryption with random nonces. Native builds only.
//   PackWriter w; ...; auto bytes = w.Finish(&MonocypherPackCrypto(keys), true);
//   auto mount = PackMount::OpenFile(path, &MonocypherPackCrypto({.publicKey = pub, .encryptionKey = key}));
// A key the game ships can be dug out by a determined player: encryption keeps casual eyes off assets, it is not DRM;
// the signature (whose secret key never ships) is what stops tampered packs from loading.
#include <array>
#include <cstdint>
#include <optional>

#include "macro/core/Pack.hpp"

namespace macro::net {

struct PackKeys {
    std::optional<std::array<std::uint8_t, 32>> publicKey;     ///< verify signatures (readers)
    std::optional<std::array<std::uint8_t, 64>> secretKey;     ///< sign (the build machine only)
    std::optional<std::array<std::uint8_t, 32>> encryptionKey; ///< encrypt / decrypt entries
};
PackCrypto MonocypherPackCrypto(const PackKeys& keys);
/// A signing key pair from 32 secure random bytes (secret 64 bytes: seed + public, Monocypher's layout).
PackKeys GeneratePackSigningKeys(const std::array<std::uint8_t, 32>& seed);

} // namespace macro::net
