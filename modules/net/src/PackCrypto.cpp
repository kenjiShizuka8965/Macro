#include "macro/net/PackCrypto.hpp"

#include <cstring>
#include <random>

#include "monocypher.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
extern "C" BOOLEAN NTAPI SystemFunction036(PVOID, ULONG); // RtlGenRandom (advapi32)
#elif defined(__APPLE__)
#include <stdlib.h>
#elif defined(__linux__)
#include <sys/random.h>
#endif

namespace macro::net {
namespace {
void SecureRandom(std::uint8_t* out, std::size_t n) {
#if defined(_WIN32)
    SystemFunction036(out, ULONG(n));
#elif defined(__APPLE__)
    arc4random_buf(out, n);
#elif defined(__linux__)
    while (n > 0) { const ssize_t got = getrandom(out, n, 0); if (got <= 0) { break; } out += got, n -= std::size_t(got); }
#else
    std::random_device rd;
    for (std::size_t i = 0; i < n; ++i) { out[i] = std::uint8_t(rd()); }
#endif
}
} // namespace

PackKeys GeneratePackSigningKeys(const std::array<std::uint8_t, 32>& seed) {
    std::uint8_t s[32], secret[64], pub[32];
    std::memcpy(s, seed.data(), 32);
    crypto_eddsa_key_pair(secret, pub, s); // (wipes s)
    PackKeys k;
    k.secretKey.emplace(), k.publicKey.emplace();
    std::memcpy(k.secretKey->data(), secret, 64), std::memcpy(k.publicKey->data(), pub, 32);
    crypto_wipe(secret, sizeof secret);
    return k;
}

PackCrypto MonocypherPackCrypto(const PackKeys& keys) {
    PackCrypto c;
    c.hashSize = 32, c.signatureSize = 64, c.nonceSize = 24, c.tagSize = 16;
    c.hash = [](std::span<const std::uint8_t> data, std::uint8_t* out) { crypto_blake2b(out, 32, data.data(), data.size()); };
    if (keys.secretKey) {
        const auto secret = *keys.secretKey;
        c.sign = [secret](std::span<const std::uint8_t> message, std::uint8_t* sig) { crypto_eddsa_sign(sig, secret.data(), message.data(), message.size()); return true; };
    }
    if (keys.publicKey) {
        const auto pub = *keys.publicKey;
        c.verify = [pub](std::span<const std::uint8_t> message, std::span<const std::uint8_t> sig) { return sig.size() == 64 && crypto_eddsa_check(sig.data(), pub.data(), message.data(), message.size()) == 0; };
    }
    if (keys.encryptionKey) {
        const auto key = *keys.encryptionKey;
        c.encrypt = [key](std::span<std::uint8_t> data, std::span<const std::uint8_t> nonce, std::uint8_t* tag) {
            crypto_aead_lock(data.data(), tag, key.data(), nonce.data(), nullptr, 0, data.data(), data.size());
        };
        c.decrypt = [key](std::span<std::uint8_t> data, std::span<const std::uint8_t> nonce, std::span<const std::uint8_t> tag) {
            return nonce.size() == 24 && tag.size() == 16 && crypto_aead_unlock(data.data(), tag.data(), key.data(), nonce.data(), nullptr, 0, data.data(), data.size()) == 0;
        };
    }
    c.random = [](std::uint8_t* out, std::size_t n) { SecureRandom(out, n); };
    return c;
}

} // namespace macro::net
