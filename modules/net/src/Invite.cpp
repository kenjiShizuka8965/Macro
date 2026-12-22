#include "macro/net/Invite.hpp"
#include <algorithm>

namespace macro::net {
namespace {
constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"; // Crockford: no I L O U
int Symbol(char c) {
    if (c >= 'a' && c <= 'z') { c = char(c - 'a' + 'A'); }
    if (c == 'O') { c = '0'; }
    if (c == 'I' || c == 'L') { c = '1'; }
    for (int i = 0; i < 32; ++i) { if (kAlphabet[i] == c) { return i; } }
    return -1;
}
std::uint16_t Checksum(const std::vector<std::uint8_t>& b, std::size_t n) {
    std::uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < n; ++i) { h = (h ^ b[i]) * 16777619u; }
    return std::uint16_t(h ^ (h >> 16));
}
}

std::string Invite::Identity() const {
    static const char* hex = "0123456789abcdef";
    std::string s = "mcr:";
    for (std::uint8_t b : fingerprint) { s += hex[b >> 4], s += hex[b & 15]; }
    return s;
}

std::vector<std::string> Invite::Targets() const {
    std::vector<std::string> out;
    for (NetAddress a : addresses) { a.port = port; out.push_back(a.ToString() + "#" + Identity()); }
    return out;
}

bool ParseIdentity(std::string_view id, std::array<std::uint8_t, 16>& out) {
    if (id.substr(0, 4) == "mcr:") { id.remove_prefix(4); }
    if (id.size() != 32) { return false; }
    for (std::size_t i = 0; i < 16; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = id[i * 2 + std::size_t(k)];
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) { return false; }
            v = v * 16 + d;
        }
        out[i] = std::uint8_t(v);
    }
    return true;
}

std::string EncodeInvite(const Invite& in) {
    std::vector<std::uint8_t> b(in.fingerprint.begin(), in.fingerprint.end());
    b.push_back(std::uint8_t(in.port)), b.push_back(std::uint8_t(in.port >> 8));
    const std::size_t count = std::min<std::size_t>(in.addresses.size(), 16);
    b.push_back(std::uint8_t(count));
    for (std::size_t i = 0; i < count; ++i) {
        const NetAddress& a = in.addresses[i];
        if (a.IsV4()) { b.push_back(4), b.insert(b.end(), a.ip + 12, a.ip + 16); }
        else { b.push_back(6), b.insert(b.end(), a.ip, a.ip + 16); }
    }
    const std::uint16_t sum = Checksum(b, b.size());
    b.push_back(std::uint8_t(sum)), b.push_back(std::uint8_t(sum >> 8));
    std::string bits32;
    std::uint32_t acc = 0;
    int have = 0;
    for (std::uint8_t byte : b) {
        acc = (acc << 8) | byte, have += 8;
        while (have >= 5) { bits32 += kAlphabet[(acc >> (have - 5)) & 31], have -= 5; }
    }
    if (have > 0) { bits32 += kAlphabet[(acc << (5 - have)) & 31]; }
    std::string out = "MCR1";
    for (std::size_t i = 0; i < bits32.size(); i += 4) { out += '-', out += bits32.substr(i, 4); }
    return out;
}

bool DecodeInvite(std::string_view text, Invite& out) {
    std::string symbols;
    for (char c : text) { if (c != '-' && c != ' ' && c != '\n' && c != '\r' && c != '\t') { symbols += c; } }
    if (symbols.size() < 4 || Symbol(symbols[0]) != Symbol('M') || Symbol(symbols[1]) != Symbol('C') || Symbol(symbols[2]) != Symbol('R') || symbols[3] != '1') { return false; }
    std::vector<std::uint8_t> b;
    std::uint32_t acc = 0;
    int have = 0;
    for (std::size_t i = 4; i < symbols.size(); ++i) {
        const int v = Symbol(symbols[i]);
        if (v < 0) { return false; }
        acc = (acc << 5) | std::uint32_t(v), have += 5;
        if (have >= 8) { b.push_back(std::uint8_t(acc >> (have - 8))), have -= 8; }
    }
    if (b.size() < 16 + 2 + 1 + 2) { return false; }
    // the payload's own length says where the checksum is (trailing padding bits are dropped above)
    std::size_t at = 19;
    const std::size_t count = b[18];
    Invite in;
    std::copy_n(b.begin(), 16, in.fingerprint.begin());
    in.port = std::uint16_t(b[16] | b[17] << 8);
    for (std::size_t i = 0; i < count; ++i) {
        if (at >= b.size()) { return false; }
        const std::uint8_t tag = b[at++];
        const std::size_t len = tag == 4 ? 4 : tag == 6 ? 16 : 0;
        if (!len || at + len > b.size()) { return false; }
        NetAddress a;
        if (tag == 4) { a = NetAddress::V4(b[at], b[at + 1], b[at + 2], b[at + 3], 0); } else { std::copy_n(b.begin() + std::ptrdiff_t(at), 16, a.ip); }
        in.addresses.push_back(a), at += len;
    }
    if (at + 2 > b.size() || std::uint16_t(b[at] | b[at + 1] << 8) != Checksum(b, at)) { return false; }
    out = std::move(in);
    return true;
}

} // namespace macro::net
