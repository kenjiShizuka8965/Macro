#include "Aead.hpp"
#include <cstring>
#include "monocypher.h"

namespace macro::net::detail {

#if (defined(__GNUC__) || defined(__clang__)) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define MACRO_CHACHA_VECTOR 1
// Eight ChaCha20 blocks side by side: word j of block i is lane i of x[j]. One instruction stream does all eight
// (the compiler splits the 256-bit vectors into whatever registers the target has).
typedef std::uint32_t V8 __attribute__((vector_size(32)));

static inline V8 Rotl(V8 v, int n) { return (v << n) | (v >> (32 - n)); }

#define QR(a, b, c, d) \
    a += b, d ^= a, d = Rotl(d, 16); \
    c += d, b ^= c, b = Rotl(b, 12); \
    a += b, d ^= a, d = Rotl(d, 8);  \
    c += d, b ^= c, b = Rotl(b, 7)

static void Blocks8(std::uint8_t out[512], const std::uint32_t k[8], const std::uint32_t n[2], std::uint64_t counter) {
    V8 x[16];
    const std::uint32_t c[4] = {0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u};
    for (int j = 0; j < 4; ++j) { x[j] = V8{} + c[j]; }
    for (int j = 0; j < 8; ++j) { x[4 + j] = V8{} + k[j]; }
    for (int i = 0; i < 8; ++i) { x[12][i] = std::uint32_t(counter + i), x[13][i] = std::uint32_t((counter + i) >> 32); }
    x[14] = V8{} + n[0], x[15] = V8{} + n[1];
    V8 s[16];
    std::memcpy(s, x, sizeof(s));
    for (int r = 0; r < 10; ++r) {
        QR(x[0], x[4], x[8], x[12]), QR(x[1], x[5], x[9], x[13]), QR(x[2], x[6], x[10], x[14]), QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]), QR(x[1], x[6], x[11], x[12]), QR(x[2], x[7], x[8], x[13]), QR(x[3], x[4], x[9], x[14]);
    }
    for (int j = 0; j < 16; ++j) { x[j] += s[j]; }
    std::uint32_t* w = reinterpret_cast<std::uint32_t*>(out); // (out is 512 bytes, 4-aligned by the caller)
    for (int i = 0; i < 8; ++i) { for (int j = 0; j < 16; ++j) { w[i * 16 + j] = x[j][i]; } } // (little-endian host)
}
#undef QR
#endif

void ChaCha20Djb(std::uint8_t* out, const std::uint8_t* in, std::size_t size, const std::uint8_t key[32], const std::uint8_t nonce[8], std::uint64_t counter) {
#ifdef MACRO_CHACHA_VECTOR
    std::uint32_t k[8], n[2];
    std::memcpy(k, key, 32), std::memcpy(n, nonce, 8);
    alignas(64) std::uint8_t stream[512];
    while (size > 0) {
        Blocks8(stream, k, n, counter);
        const std::size_t take = size < 512 ? size : 512;
        if (in) {
            std::size_t i = 0;
            for (; i + 8 <= take; i += 8) { // (8 bytes at a time; the compiler widens further)
                std::uint64_t a, b;
                std::memcpy(&a, in + i, 8), std::memcpy(&b, stream + i, 8), a ^= b, std::memcpy(out + i, &a, 8);
            }
            for (; i < take; ++i) { out[i] = in[i] ^ stream[i]; }
            in += take;
        } else {
            std::memcpy(out, stream, take);
        }
        out += take, size -= take, counter += 8;
    }
    crypto_wipe(stream, sizeof(stream)), crypto_wipe(k, sizeof(k));
#else
    crypto_chacha20_djb(out, in, size, key, nonce, counter);
#endif
}

static void Authenticate(std::uint8_t mac[16], const std::uint8_t authKey[32], const std::uint8_t* ad, std::size_t adSize, const std::uint8_t* cipher, std::size_t size) {
    static const std::uint8_t zero[16] = {};
    std::uint8_t sizes[16];
    for (int i = 0; i < 8; ++i) { sizes[i] = std::uint8_t(std::uint64_t(adSize) >> (8 * i)), sizes[8 + i] = std::uint8_t(std::uint64_t(size) >> (8 * i)); }
    crypto_poly1305_ctx p;
    crypto_poly1305_init(&p, authKey);
    crypto_poly1305_update(&p, ad, adSize);
    crypto_poly1305_update(&p, zero, (16 - adSize % 16) % 16);
    crypto_poly1305_update(&p, cipher, size);
    crypto_poly1305_update(&p, zero, (16 - size % 16) % 16);
    crypto_poly1305_update(&p, sizes, 16);
    crypto_poly1305_final(&p, mac);
}

void AeadLock(std::uint8_t* cipher, std::uint8_t mac[16], const std::uint8_t key[32], const std::uint8_t nonce[24],
              const std::uint8_t* ad, std::size_t adSize, const std::uint8_t* plain, std::size_t size) {
    std::uint8_t sub[32], authKey[64];
    crypto_chacha20_h(sub, key, nonce);
    crypto_chacha20_djb(authKey, nullptr, 64, sub, nonce + 16, 0); // block 0: the Poly1305 key (+ Monocypher's rekey half)
    ChaCha20Djb(cipher, plain, size, sub, nonce + 16, 1);
    Authenticate(mac, authKey, ad, adSize, cipher, size);
    crypto_wipe(sub, sizeof(sub)), crypto_wipe(authKey, sizeof(authKey));
}

int AeadUnlock(std::uint8_t* plain, const std::uint8_t mac[16], const std::uint8_t key[32], const std::uint8_t nonce[24],
               const std::uint8_t* ad, std::size_t adSize, const std::uint8_t* cipher, std::size_t size) {
    std::uint8_t sub[32], authKey[64], real[16];
    crypto_chacha20_h(sub, key, nonce);
    crypto_chacha20_djb(authKey, nullptr, 64, sub, nonce + 16, 0);
    Authenticate(real, authKey, ad, adSize, cipher, size);
    const int mismatch = crypto_verify16(mac, real);
    if (!mismatch) { ChaCha20Djb(plain, cipher, size, sub, nonce + 16, 1); }
    crypto_wipe(sub, sizeof(sub)), crypto_wipe(authKey, sizeof(authKey)), crypto_wipe(real, sizeof(real));
    return mismatch;
}

bool AeadSelfTest() {
    std::uint8_t key[32], nonce[24], ad[13], plain[1400], a[1400], b[1400], macA[16], macB[16], back[1400];
    for (int i = 0; i < 1400; ++i) { plain[i] = std::uint8_t(i * 7 + 3); }
    for (int i = 0; i < 32; ++i) { key[i] = std::uint8_t(i * 13 + 1); }
    for (int i = 0; i < 13; ++i) { ad[i] = std::uint8_t(i); }
    for (std::size_t size = 0; size <= 1400; size += (size < 600 ? 1 : 37)) {
        for (int i = 0; i < 24; ++i) { nonce[i] = std::uint8_t(size + i); }
        crypto_aead_lock(a, macA, key, nonce, ad, 13, plain, size);
        AeadLock(b, macB, key, nonce, ad, 13, plain, size);
        if (std::memcmp(a, b, size) != 0 || std::memcmp(macA, macB, 16) != 0) { return false; }
        if (AeadUnlock(back, macA, key, nonce, ad, 13, a, size) != 0 || std::memcmp(back, plain, size) != 0) { return false; }
        if (size > 0) {
            a[size / 2] ^= 1;
            if (AeadUnlock(back, macA, key, nonce, ad, 13, a, size) == 0) { return false; }
        }
    }
    return true;
}

} // namespace macro::net::detail
