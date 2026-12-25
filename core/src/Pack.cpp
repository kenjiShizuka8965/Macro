#include "macro/core/Pack.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include "macro/core/Utf8Path.hpp"

namespace macro {

// --- LZ4 block format ----------------------------------------------------------------------------------------------
namespace lz4 {
namespace {
std::uint32_t Read32(const std::uint8_t* p) { std::uint32_t v; std::memcpy(&v, p, 4); return v; }
void PutLength(std::vector<std::uint8_t>& out, std::size_t len) { // the 255-run extension after a 15 nibble
    len -= 15;
    while (len >= 255) { out.push_back(255), len -= 255; }
    out.push_back(std::uint8_t(len));
}
} // namespace

std::vector<std::uint8_t> Compress(std::span<const std::uint8_t> in) {
    std::vector<std::uint8_t> out;
    out.reserve(in.size() + in.size() / 255 + 16);
    const std::size_t n = in.size();
    std::size_t anchor = 0, i = 0;
    auto emit = [&](std::size_t litEnd, std::size_t offset, std::size_t matchLen) {
        const std::size_t lit = litEnd - anchor;
        const std::uint8_t token = std::uint8_t((std::min<std::size_t>(lit, 15) << 4) | (matchLen ? std::min<std::size_t>(matchLen - 4, 15) : 0));
        out.push_back(token);
        if (lit >= 15) { PutLength(out, lit); }
        out.insert(out.end(), in.begin() + std::ptrdiff_t(anchor), in.begin() + std::ptrdiff_t(litEnd));
        if (matchLen) {
            out.push_back(std::uint8_t(offset & 0xff)), out.push_back(std::uint8_t(offset >> 8));
            if (matchLen - 4 >= 15) { PutLength(out, matchLen - 4); }
        }
    };
    if (n >= 13) {
        constexpr int kBits = 13;
        std::vector<std::int32_t> table(1u << kBits, -1);
        const std::size_t matchStartLimit = n - 12, matchEndLimit = n - 5; // (the format's end-of-block rules)
        auto hash = [](std::uint32_t v) { return (v * 2654435761u) >> (32 - kBits); };
        while (i < matchStartLimit) {
            const std::uint32_t v = Read32(&in[i]);
            const std::uint32_t h = hash(v);
            const std::int32_t cand = table[h];
            table[h] = std::int32_t(i);
            if (cand >= 0 && i - std::size_t(cand) <= 65535 && Read32(&in[std::size_t(cand)]) == v) {
                std::size_t len = 4;
                while (i + len < matchEndLimit && in[std::size_t(cand) + len] == in[i + len]) { ++len; }
                emit(i, i - std::size_t(cand), len);
                i += len, anchor = i;
                if (i - 2 < matchStartLimit) { table[hash(Read32(&in[i - 2]))] = std::int32_t(i - 2); }
            } else {
                ++i;
            }
        }
    }
    emit(n, 0, 0); // the last literals
    return out;
}

std::optional<std::vector<std::uint8_t>> Decompress(std::span<const std::uint8_t> in, std::size_t rawSize) {
    std::vector<std::uint8_t> out;
    out.reserve(rawSize);
    std::size_t i = 0;
    auto length = [&](std::size_t base, std::size_t& value) {
        value = base;
        if (base != 15) { return true; }
        for (;;) {
            if (i >= in.size()) { return false; }
            const std::uint8_t b = in[i++];
            value += b;
            if (value > rawSize + 255) { return false; } // (no runaway lengths)
            if (b != 255) { return true; }
        }
    };
    while (i < in.size()) {
        const std::uint8_t token = in[i++];
        std::size_t lit = 0;
        if (!length(token >> 4, lit) || lit > in.size() - i || out.size() + lit > rawSize) { return std::nullopt; }
        out.insert(out.end(), in.begin() + std::ptrdiff_t(i), in.begin() + std::ptrdiff_t(i + lit));
        i += lit;
        if (i >= in.size()) { break; } // the last sequence has no match
        if (in.size() - i < 2) { return std::nullopt; }
        const std::size_t offset = std::size_t(in[i]) | (std::size_t(in[i + 1]) << 8);
        i += 2;
        std::size_t match = 0;
        if (!length(token & 15, match)) { return std::nullopt; }
        match += 4;
        if (offset == 0 || offset > out.size() || out.size() + match > rawSize) { return std::nullopt; }
        const std::size_t from = out.size() - offset;
        for (std::size_t k = 0; k < match; ++k) { out.push_back(out[from + k]); } // (overlapping copies repeat)
    }
    if (out.size() != rawSize) { return std::nullopt; }
    return out;
}
} // namespace lz4

// --- pack format ------------------------------------------------------------------------------------------------
namespace {
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kSigned = 1, kEncrypted = 2, kCryptoHash = 4;
constexpr std::uint8_t kLz4 = 1, kCipher = 2;
constexpr std::size_t kHeader = 32;

void Put16(std::vector<std::uint8_t>& o, std::uint32_t v) { o.push_back(std::uint8_t(v)), o.push_back(std::uint8_t(v >> 8)); }
void Put32(std::vector<std::uint8_t>& o, std::uint32_t v) { for (int k = 0; k < 4; ++k) { o.push_back(std::uint8_t(v >> (8 * k))); } }
void Put64(std::vector<std::uint8_t>& o, std::uint64_t v) { for (int k = 0; k < 8; ++k) { o.push_back(std::uint8_t(v >> (8 * k))); } }
std::uint64_t Get(const std::uint8_t* p, int bytes) { std::uint64_t v = 0; for (int k = 0; k < bytes; ++k) { v |= std::uint64_t(p[k]) << (8 * k); } return v; }

std::uint32_t Crc32(std::span<const std::uint8_t> data) { // IEEE, as zip and PNG
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) { std::uint32_t c = i; for (int k = 0; k < 8; ++k) { c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; } t[i] = c; }
        return t;
    }();
    std::uint32_t c = 0xffffffffu;
    for (std::uint8_t b : data) { c = table[(c ^ b) & 0xff] ^ (c >> 8); }
    return c ^ 0xffffffffu;
}

std::vector<std::uint8_t> Check(const PackCrypto* c, std::span<const std::uint8_t> data) {
    if (c && c->hash) { std::vector<std::uint8_t> h(c->hashSize); c->hash(data, h.data()); return h; }
    const std::uint32_t crc = Crc32(data);
    return {std::uint8_t(crc), std::uint8_t(crc >> 8), std::uint8_t(crc >> 16), std::uint8_t(crc >> 24)};
}
} // namespace

void PackWriter::Add(std::string path, std::span<const std::uint8_t> data, bool compress) {
    m_entries.push_back({std::move(path), {data.begin(), data.end()}, compress});
}

std::vector<std::uint8_t> PackWriter::Finish(const PackCrypto* crypto, bool encrypt) {
    std::sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    const bool useCipher = encrypt && crypto && crypto->encrypt && crypto->random;
    std::vector<std::uint8_t> file(kHeader, 0), index;
    for (Entry& e : m_entries) {
        std::vector<std::uint8_t> stored = e.data;
        std::uint8_t flags = 0;
        if (e.compress && !e.data.empty()) {
            std::vector<std::uint8_t> packed = lz4::Compress(e.data);
            if (packed.size() < e.data.size() * 95 / 100) { stored = std::move(packed), flags |= kLz4; }
        }
        std::vector<std::uint8_t> nonce, tag;
        if (useCipher) {
            nonce.resize(crypto->nonceSize), tag.resize(crypto->tagSize);
            crypto->random(nonce.data(), nonce.size());
            crypto->encrypt(stored, nonce, tag.data());
            flags |= kCipher;
        }
        const std::vector<std::uint8_t> check = Check(crypto, stored);
        Put16(index, std::uint32_t(e.path.size()));
        index.insert(index.end(), e.path.begin(), e.path.end());
        Put64(index, file.size()), Put32(index, std::uint32_t(stored.size())), Put32(index, std::uint32_t(e.data.size()));
        index.push_back(flags);
        index.push_back(std::uint8_t(check.size())), index.insert(index.end(), check.begin(), check.end());
        index.push_back(std::uint8_t(nonce.size())), index.insert(index.end(), nonce.begin(), nonce.end());
        index.push_back(std::uint8_t(tag.size())), index.insert(index.end(), tag.begin(), tag.end());
        file.insert(file.end(), stored.begin(), stored.end());
    }
    const bool sign = crypto && crypto->sign;
    std::uint32_t flags = (sign ? kSigned : 0) | (useCipher ? kEncrypted : 0) | (crypto && crypto->hash ? kCryptoHash : 0);
    std::vector<std::uint8_t> header;
    header.insert(header.end(), {'M', 'P', 'A', 'K'});
    Put32(header, kVersion), Put32(header, flags), Put32(header, std::uint32_t(m_entries.size()));
    Put64(header, file.size()), Put32(header, std::uint32_t(index.size())), Put32(header, sign ? std::uint32_t(crypto->signatureSize) : 0u);
    std::copy(header.begin(), header.end(), file.begin());
    file.insert(file.end(), index.begin(), index.end());
    if (sign) {
        std::vector<std::uint8_t> message(header);
        message.insert(message.end(), index.begin(), index.end());
        std::vector<std::uint8_t> sig(crypto->signatureSize);
        crypto->sign(message, sig.data());
        file.insert(file.end(), sig.begin(), sig.end());
    }
    m_entries.clear();
    return file;
}

std::unique_ptr<PackMount> PackMount::Open(std::vector<std::uint8_t> bytes, const PackCrypto* crypto, std::string* error) {
    std::unique_ptr<PackMount> m(new PackMount());
    m->m_bytes = std::move(bytes);
    m->m_fileSize = m->m_bytes.size();
    if (!m->Load(crypto, error)) { return nullptr; }
    return m;
}

std::unique_ptr<PackMount> PackMount::OpenFile(const std::string& path, const PackCrypto* crypto, std::string* error) {
    std::unique_ptr<PackMount> m(new PackMount());
    m->m_file = OpenFileUtf8(path, "rb");
    if (!m->m_file) { if (error) { *error = "cannot open " + path; } return nullptr; }
    std::fseek(m->m_file, 0, SEEK_END);
    const long size = std::ftell(m->m_file);
    m->m_fileSize = size > 0 ? std::uint64_t(size) : 0;
    if (!m->Load(crypto, error)) { return nullptr; }
    return m;
}

PackMount::~PackMount() { if (m_file) { std::fclose(m_file); } }

bool PackMount::ReadRange(std::uint64_t offset, std::size_t size, std::uint8_t* out) const {
    if (offset > m_fileSize || size > m_fileSize - offset) { return false; }
    if (!m_file) { if (size) { std::memcpy(out, m_bytes.data() + offset, size); } return true; }
    LockGuard lock(m_lock);
    return std::fseek(m_file, long(offset), SEEK_SET) == 0 && std::fread(out, 1, size, m_file) == size;
}

bool PackMount::Load(const PackCrypto* crypto, std::string* error) {
    auto fail = [&](const char* m) { if (error) { *error = m; } return false; };
    std::uint8_t h[kHeader];
    if (!ReadRange(0, kHeader, h) || std::memcmp(h, "MPAK", 4) != 0) { return fail("not a pack file"); }
    if (Get(h + 4, 4) != kVersion) { return fail("unknown pack version"); }
    const std::uint32_t flags = std::uint32_t(Get(h + 8, 4)), count = std::uint32_t(Get(h + 12, 4));
    const std::uint64_t indexOffset = Get(h + 16, 8);
    const std::uint32_t indexSize = std::uint32_t(Get(h + 24, 4)), sigSize = std::uint32_t(Get(h + 28, 4));
    if (indexOffset < kHeader || indexOffset > m_fileSize || indexSize > m_fileSize - indexOffset || sigSize > m_fileSize - indexOffset - indexSize) { return fail("damaged pack header"); }
    std::vector<std::uint8_t> index(indexSize);
    if (!ReadRange(indexOffset, indexSize, index.data())) { return fail("cannot read the pack index"); }
    if (crypto) { m_crypto = *crypto, m_hasCrypto = true; }
    m_signed = (flags & kSigned) != 0, m_encrypted = (flags & kEncrypted) != 0;
    if ((flags & kCryptoHash) && !(crypto && crypto->hash)) { return fail("the pack needs its crypto to check its entries"); }
    if (m_encrypted && !(crypto && crypto->decrypt)) { return fail("the pack is encrypted and no key was given"); }
    if (crypto && crypto->verify) { // a key to check against: the pack must be signed by it
        if (!m_signed || sigSize != crypto->signatureSize) { return fail("the pack is not signed"); }
        std::vector<std::uint8_t> message(h, h + kHeader), sig(sigSize);
        message.insert(message.end(), index.begin(), index.end());
        if (!ReadRange(indexOffset + indexSize, sigSize, sig.data()) || !crypto->verify(message, sig)) { return fail("bad pack signature"); }
    }
    std::size_t p = 0;
    auto need = [&](std::size_t n) { return n <= index.size() - p; };
    for (std::uint32_t k = 0; k < count; ++k) {
        Entry e;
        if (!need(2)) { return fail("damaged pack index"); }
        const std::size_t len = std::size_t(Get(&index[p], 2));
        p += 2;
        if (!need(len + 17)) { return fail("damaged pack index"); }
        e.path.assign(reinterpret_cast<const char*>(&index[p]), len), p += len;
        e.offset = Get(&index[p], 8), e.stored = std::uint32_t(Get(&index[p + 8], 4)), e.raw = std::uint32_t(Get(&index[p + 12], 4)), e.flags = index[p + 16];
        p += 17;
        for (std::vector<std::uint8_t>* v : {&e.check, &e.nonce, &e.tag}) {
            if (!need(1)) { return fail("damaged pack index"); }
            const std::size_t n = index[p++];
            if (!need(n)) { return fail("damaged pack index"); }
            v->assign(index.begin() + std::ptrdiff_t(p), index.begin() + std::ptrdiff_t(p + n)), p += n;
        }
        if (e.offset > indexOffset || e.stored > indexOffset - e.offset || e.raw > (1u << 30)) { return fail("damaged pack entry"); }
        m_entries.push_back(std::move(e));
    }
    std::sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    return true;
}

bool PackMount::Exists(std::string_view path) const {
    return std::binary_search(m_entries.begin(), m_entries.end(), path, [](const auto& a, const auto& b) {
        if constexpr (std::is_same_v<std::decay_t<decltype(a)>, Entry>) { return std::string_view(a.path) < b; } else { return a < std::string_view(b.path); }
    });
}

std::optional<ByteBuffer> PackMount::Read(std::string_view path) const {
    const auto it = std::lower_bound(m_entries.begin(), m_entries.end(), path, [](const Entry& a, std::string_view b) { return std::string_view(a.path) < b; });
    if (it == m_entries.end() || it->path != path) { return std::nullopt; }
    std::vector<std::uint8_t> stored(it->stored);
    if (!ReadRange(it->offset, it->stored, stored.data())) { return std::nullopt; }
    if (Check(m_hasCrypto ? &m_crypto : nullptr, stored) != it->check) { return std::nullopt; } // damaged or altered
    if (it->flags & kCipher) {
        if (!m_hasCrypto || !m_crypto.decrypt || !m_crypto.decrypt(stored, it->nonce, it->tag)) { return std::nullopt; }
    }
    std::vector<std::uint8_t> raw;
    if (it->flags & kLz4) {
        auto d = lz4::Decompress(stored, it->raw);
        if (!d) { return std::nullopt; }
        raw = std::move(*d);
    } else {
        raw = std::move(stored);
    }
    ByteBuffer out(raw.size());
    if (!raw.empty()) { std::memcpy(out.data(), raw.data(), raw.size()); }
    return out;
}

std::uint64_t PackMount::ModifiedStamp(std::string_view path) const { return Exists(path) ? 1 : 0; } // (packs never change)

std::vector<std::string> PackMount::List(std::string_view directory) const {
    std::vector<std::string> out;
    for (const Entry& e : m_entries) {
        if (directory.empty() || (e.path.size() > directory.size() && std::string_view(e.path).starts_with(directory) && e.path[directory.size()] == '/')) { out.push_back(e.path); }
    }
    return out;
}

bool FixedEntitlements::Owns(std::string_view id) const { return std::find(m_owned.begin(), m_owned.end(), id) != m_owned.end(); }

std::unique_ptr<IMount> BuildContentOverlay(std::vector<ContentLayer> layers, const Entitlements* owned, std::vector<std::string>* skipped) {
    std::stable_sort(layers.begin(), layers.end(), [](const ContentLayer& a, const ContentLayer& b) { return a.kind > b.kind; }); // (overlays search first to last: mods first)
    std::vector<std::unique_ptr<IMount>> mounts;
    for (ContentLayer& l : layers) {
        if (!l.mount) { continue; }
        if (l.kind == ContentLayer::Kind::Dlc && !(owned && owned->Owns(l.contentId))) { if (skipped) { skipped->push_back(l.contentId); } continue; }
        mounts.push_back(std::move(l.mount));
    }
    if (mounts.empty()) { return nullptr; }
    return std::make_unique<OverlayMount>(std::move(mounts));
}

} // namespace macro
