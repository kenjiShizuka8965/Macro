#pragma once
// Pack files: many assets in one file (fast to ship, mount and patch), each entry LZ4-compressed when that helps,
// optionally encrypted, and the index optionally signed. Mount one as a read-only IMount; stack several with
// OverlayMount in the usual order - base game < DLC < patches < mods - and skip DLC the player does not own
// (Entitlements).
//
// Cryptography is plugged in (PackCrypto), so core needs no crypto library: the net module's MonocypherPackCrypto
// gives EdDSA signatures, BLAKE2b hashes and XChaCha20-Poly1305. Without it, entries carry a CRC-32 (catches damage,
// not tampering).
//
// Layout: "MPAK" header | entry data ... | index (paths, offsets, sizes, hashes, nonces) | signature.

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/FileSystem.hpp"

namespace macro {

// --- LZ4 (block format, compatible with the reference library) ---------------------------------------------------------
namespace lz4 {
/// Compressed bytes (worst case a little larger than the input; callers keep the raw bytes when that happens).
std::vector<std::uint8_t> Compress(std::span<const std::uint8_t> input);
/// The original `rawSize` bytes, or nothing when the data is malformed (never reads or writes out of bounds).
std::optional<std::vector<std::uint8_t>> Decompress(std::span<const std::uint8_t> input, std::size_t rawSize);
} // namespace lz4

struct PackCrypto {
    std::size_t hashSize = 32, signatureSize = 64, nonceSize = 24, tagSize = 16;
    std::function<void(std::span<const std::uint8_t> data, std::uint8_t* hashOut)> hash;
    std::function<bool(std::span<const std::uint8_t> message, std::uint8_t* signatureOut)> sign;         ///< writer only
    std::function<bool(std::span<const std::uint8_t> message, std::span<const std::uint8_t> signature)> verify;
    /// In-place; `tag` gets / gives tagSize bytes. Decrypt fails on a wrong key or altered data.
    std::function<void(std::span<std::uint8_t> data, std::span<const std::uint8_t> nonce, std::uint8_t* tagOut)> encrypt;
    std::function<bool(std::span<std::uint8_t> data, std::span<const std::uint8_t> nonce, std::span<const std::uint8_t> tag)> decrypt;
    std::function<void(std::uint8_t* out, std::size_t size)> random; ///< nonces (writer only)
};

class PackWriter {
public:
    /// `compress`: try LZ4 (kept only when it saves at least 5%).
    void Add(std::string path, std::span<const std::uint8_t> data, bool compress = true);
    void Add(std::string path, std::string_view text, bool compress = true) { Add(std::move(path), {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}, compress); }
    /// The pack file. With crypto: entries hashed, the index signed (if crypto.sign), entries encrypted when `encrypt`.
    std::vector<std::uint8_t> Finish(const PackCrypto* crypto = nullptr, bool encrypt = false);
    std::size_t Count() const { return m_entries.size(); }

private:
    struct Entry { std::string path; std::vector<std::uint8_t> data; bool compress; };
    std::vector<Entry> m_entries;
};

/// A pack as a read-only mount. Entries are read (seeked) from the file on demand, or from bytes held in memory.
class PackMount final : public IMount {
public:
    /// Null (with *error) on a damaged pack, a bad signature (when crypto has verify) or an encrypted pack without
    /// decrypt.
    static std::unique_ptr<PackMount> Open(std::vector<std::uint8_t> bytes, const PackCrypto* crypto = nullptr, std::string* error = nullptr);
    static std::unique_ptr<PackMount> OpenFile(const std::string& utf8Path, const PackCrypto* crypto = nullptr, std::string* error = nullptr);
    ~PackMount() override;

    bool Exists(std::string_view path) const override;
    std::optional<ByteBuffer> Read(std::string_view path) const override; ///< (nothing if the entry fails its hash / tag)
    bool Write(std::string_view, const void*, std::size_t) override { return false; }
    bool Writable() const override { return false; }
    std::uint64_t ModifiedStamp(std::string_view path) const override;
    std::vector<std::string> List(std::string_view directory) const override;
    std::size_t Count() const { return m_entries.size(); }
    bool Signed() const { return m_signed; }
    bool Encrypted() const { return m_encrypted; }

private:
    PackMount() = default;
    bool Load(const PackCrypto* crypto, std::string* error);
    bool ReadRange(std::uint64_t offset, std::size_t size, std::uint8_t* out) const;
    struct Entry { std::string path; std::uint64_t offset = 0; std::uint32_t stored = 0, raw = 0; std::uint8_t flags = 0; std::vector<std::uint8_t> check, nonce, tag; };
    std::vector<Entry> m_entries; ///< sorted by path
    std::vector<std::uint8_t> m_bytes;
    std::FILE* m_file = nullptr;
    std::uint64_t m_fileSize = 0;
    PackCrypto m_crypto;
    bool m_hasCrypto = false, m_signed = false, m_encrypted = false;
    mutable SpinLock m_lock; ///< (the file position is shared between threads)
};

/// Which optional content the player owns (DLC). The Steam module answers from BIsSubscribedApp; tests and
/// offline builds use a fixed list.
class Entitlements {
public:
    virtual ~Entitlements() = default;
    virtual bool Owns(std::string_view contentId) const = 0;
};
class FixedEntitlements final : public Entitlements {
public:
    explicit FixedEntitlements(std::vector<std::string> owned) : m_owned(std::move(owned)) {}
    bool Owns(std::string_view id) const override;

private:
    std::vector<std::string> m_owned;
};

/// Content layers for one scheme, later ones winning: base game, then DLC (skipped when not owned), patches, mods.
struct ContentLayer {
    enum class Kind : std::uint8_t { Base, Dlc, Patch, Mod };
    Kind kind = Kind::Base;
    std::string contentId;        ///< DLC: the entitlement checked
    std::unique_ptr<IMount> mount;
};
/// The overlay (null if nothing is mounted); `skipped` lists the DLC left out for lack of ownership.
std::unique_ptr<IMount> BuildContentOverlay(std::vector<ContentLayer> layers, const Entitlements* owned, std::vector<std::string>* skipped = nullptr);

} // namespace macro
