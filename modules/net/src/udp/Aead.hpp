// Packet encryption for PeerTransport: XChaCha20-Poly1305, byte-for-byte the same as Monocypher's
// crypto_aead_lock / crypto_aead_unlock (so builds with and without the fast path talk to each other), but the
// ChaCha20 keystream - most of the cost - is computed 8 blocks at a time with compiler vector extensions
// (SSE / AVX2 / AVX-512 / NEON, whatever the target has). MSVC has no vector extensions: it uses Monocypher's own.
#pragma once
#include <cstddef>
#include <cstdint>

namespace macro::net::detail {

/// ChaCha20, djb variant (64-bit nonce, 64-bit block counter): out = in XOR keystream (in may be null: keystream only).
void ChaCha20Djb(std::uint8_t* out, const std::uint8_t* in, std::size_t size, const std::uint8_t key[32], const std::uint8_t nonce[8], std::uint64_t counter);

void AeadLock(std::uint8_t* cipher, std::uint8_t mac[16], const std::uint8_t key[32], const std::uint8_t nonce[24],
              const std::uint8_t* ad, std::size_t adSize, const std::uint8_t* plain, std::size_t size);
/// 0 = authentic (plain written); otherwise nothing is written.
int AeadUnlock(std::uint8_t* plain, const std::uint8_t mac[16], const std::uint8_t key[32], const std::uint8_t nonce[24],
               const std::uint8_t* ad, std::size_t adSize, const std::uint8_t* cipher, std::size_t size);

/// Compares the fast path with Monocypher over many sizes (tests): true if identical, and tampering is caught.
bool AeadSelfTest();

} // namespace macro::net::detail
