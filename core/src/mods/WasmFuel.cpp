// Fuel instrumentation: a copy of a module that counts its own instructions, for engines we cannot meter from the
// outside (the browser's WebAssembly). A mutable i64 global "__macro_fuel" is added and exported; every function
// entry and every loop head subtracts the number of instructions it leads to (the loop's body, without nested loops:
// one iteration) and traps with `unreachable` when the count goes below zero. The host sets the global before a call
// and, after a trap, tells running out of fuel (global < 0) from a real `unreachable`.
#include <cstring>
#include "macro/core/mods/Wasm.hpp"

namespace macro::wasm {

namespace {

struct Cursor {
    std::span<const std::uint8_t> b;
    std::size_t at = 0;
    bool bad = false;
    bool Done() const { return at >= b.size(); }
    std::uint8_t Byte() {
        if (at >= b.size()) { bad = true; return 0; }
        return b[at++];
    }
    std::uint64_t U() { // unsigned LEB128
        std::uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const std::uint8_t c = Byte();
            v |= std::uint64_t(c & 0x7f) << shift;
            if (!(c & 0x80) || bad) { return v; }
        }
        bad = true;
        return v;
    }
    void SkipS() { // signed LEB128 (value not needed)
        for (int i = 0; i < 10; ++i) { if (!(Byte() & 0x80) || bad) { return; } }
        bad = true;
    }
    void Skip(std::size_t n) { if (at + n > b.size()) { bad = true; at = b.size(); } else { at += n; } }
};

void PutU(std::vector<std::uint8_t>& out, std::uint64_t v) {
    do {
        std::uint8_t c = v & 0x7f;
        v >>= 7;
        if (v) { c |= 0x80; }
        out.push_back(c);
    } while (v);
}
void PutS(std::vector<std::uint8_t>& out, std::int64_t v) {
    bool more = true;
    while (more) {
        std::uint8_t c = v & 0x7f;
        v >>= 7;
        more = !((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40)));
        if (more) { c |= 0x80; }
        out.push_back(c);
    }
}

void SkipBlockType(Cursor& c) {
    const std::uint8_t t = c.b.size() > c.at ? c.b[c.at] : 0;
    if (t == 0x40 || (t >= 0x7b && t <= 0x7f) || t == 0x70 || t == 0x6f) { c.Byte(); } else { c.SkipS(); }
}

/// Moves past one instruction (opcode already read). False on an unknown opcode.
bool SkipImmediates(Cursor& c, std::uint8_t op) {
    switch (op) {
    case 0x02: case 0x03: case 0x04: SkipBlockType(c); return true;
    case 0x0c: case 0x0d: case 0x10: case 0xd2: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26:
        c.U(); return true;
    case 0x0e: { const std::uint64_t n = c.U(); for (std::uint64_t i = 0; i <= n && !c.bad; ++i) { c.U(); } return true; }
    case 0x11: c.U(), c.U(); return true;
    case 0x1c: { const std::uint64_t n = c.U(); c.Skip(std::size_t(n)); return true; }
    case 0x3f: case 0x40: c.U(); return true;
    case 0x41: case 0x42: c.SkipS(); return true;
    case 0x43: c.Skip(4); return true;
    case 0x44: c.Skip(8); return true;
    case 0xd0: c.Byte(); return true;
    case 0xfc: {
        const std::uint64_t sub = c.U();
        if (sub <= 7) { return true; }
        if (sub == 8 || sub == 12 || sub == 14) { c.U(), c.U(); return true; }
        if (sub == 9 || sub == 11 || sub == 13 || sub == 15 || sub == 16 || sub == 17) { c.U(); return true; }
        if (sub == 10) { c.U(), c.U(); return true; }
        return false;
    }
    default:
        if (op >= 0x28 && op <= 0x3e) { c.U(), c.U(); return true; }                         // memarg
        if (op <= 0x01 || op == 0x05 || op == 0x0b || op == 0x0f || op == 0x1a || op == 0x1b || op == 0xd1 || (op >= 0x45 && op <= 0xc4)) { return true; }
        return false;
    }
}

void EmitCharge(std::vector<std::uint8_t>& out, std::uint32_t global, std::uint64_t cost) {
    out.push_back(0x23), PutU(out, global);                    // global.get fuel
    out.push_back(0x42), PutS(out, std::int64_t(cost));        // i64.const cost
    out.push_back(0x7d);                                       // i64.sub
    out.push_back(0x24), PutU(out, global);                    // global.set fuel
    out.push_back(0x23), PutU(out, global);                    // global.get fuel
    out.push_back(0x42), out.push_back(0x00);                  // i64.const 0
    out.push_back(0x53);                                       // i64.lt_s
    out.push_back(0x04), out.push_back(0x40);                  // if
    out.push_back(0x00);                                       //   unreachable
    out.push_back(0x0b);                                       // end
}

/// One function body: locals, then the code with charges at entry and at each loop head.
bool InstrumentBody(std::span<const std::uint8_t> body, std::uint32_t global, std::vector<std::uint8_t>& out) {
    Cursor c{body};
    const std::uint64_t groups = c.U();
    for (std::uint64_t i = 0; i < groups && !c.bad; ++i) { c.U(), c.Byte(); }
    if (c.bad) { return false; }
    const std::size_t codeStart = c.at;
    // pass 1: instructions per region (the entry, then each loop in order of appearance)
    std::vector<std::uint64_t> cost{0};
    std::vector<std::size_t> regions{0}; // per open block: the region its instructions count towards
    while (!c.Done() && !c.bad) {
        const std::uint8_t op = c.Byte();
        ++cost[regions.back()];
        if (!SkipImmediates(c, op)) { return false; }
        if (op == 0x03) { cost.push_back(0), regions.push_back(cost.size() - 1); }
        else if (op == 0x02 || op == 0x04) { regions.push_back(regions.back()); }
        else if (op == 0x0b) { if (regions.size() > 1) { regions.pop_back(); } }
    }
    if (c.bad) { return false; }
    // pass 2: copy, inserting the charges
    out.insert(out.end(), body.begin(), body.begin() + std::ptrdiff_t(codeStart));
    EmitCharge(out, global, std::max<std::uint64_t>(cost[0], 1));
    c.at = codeStart;
    std::size_t loop = 0;
    while (!c.Done()) {
        const std::size_t start = c.at;
        const std::uint8_t op = c.Byte();
        SkipImmediates(c, op);
        out.insert(out.end(), body.begin() + std::ptrdiff_t(start), body.begin() + std::ptrdiff_t(c.at));
        if (op == 0x03) { EmitCharge(out, global, std::max<std::uint64_t>(cost[++loop], 1)); }
    }
    return true;
}

} // namespace

std::vector<std::uint8_t> InstrumentFuel(std::span<const std::uint8_t> bytes, std::string* error) {
    auto fail = [&](const char* why) { if (error) { *error = why; } return std::vector<std::uint8_t>{}; };
    if (bytes.size() < 8 || std::memcmp(bytes.data(), "\0asm\x01\0\0\0", 8) != 0) { return fail("not a wasm 1 binary"); }
    struct Section { std::uint8_t id; std::span<const std::uint8_t> body; };
    std::vector<Section> sections;
    Cursor c{bytes, 8};
    while (!c.Done() && !c.bad) {
        const std::uint8_t id = c.Byte();
        const std::uint64_t size = c.U();
        if (c.bad || c.at + size > bytes.size()) { return fail("truncated section"); }
        sections.push_back({id, bytes.subspan(c.at, std::size_t(size))});
        c.at += std::size_t(size);
    }
    // the new global's index: after the imported and the defined globals
    std::uint32_t globals = 0;
    for (const Section& s : sections) {
        Cursor r{s.body};
        if (s.id == 2) { // imports
            const std::uint64_t n = r.U();
            for (std::uint64_t i = 0; i < n && !r.bad; ++i) {
                r.Skip(std::size_t(r.U())), r.Skip(std::size_t(r.U()));
                const std::uint8_t kind = r.Byte();
                if (kind == 0) { r.U(); }
                else if (kind == 1) { r.Byte(); const std::uint8_t f = r.Byte(); r.U(); if (f & 1) { r.U(); } }
                else if (kind == 2) { const std::uint8_t f = r.Byte(); r.U(); if (f & 1) { r.U(); } }
                else if (kind == 3) { r.Byte(), r.Byte(), ++globals; }
                else { return fail("unknown import kind"); }
            }
        } else if (s.id == 6) {
            globals += std::uint32_t(r.U());
        }
    }
    const std::uint32_t fuel = globals;
    const std::uint8_t order[] = {1, 2, 3, 4, 5, 13, 6, 7, 8, 9, 12, 10, 11}; // section order (0: custom, anywhere)
    auto rank = [&](std::uint8_t id) { for (std::size_t k = 0; k < sizeof order; ++k) { if (order[k] == id) { return int(k); } } return -1; };
    auto hasSection = [&](std::uint8_t id) { for (const Section& s : sections) { if (s.id == id) { return true; } } return false; };
    std::vector<std::uint8_t> out(bytes.begin(), bytes.begin() + 8), body;
    auto putSection = [&](std::uint8_t id, const std::vector<std::uint8_t>& b) { out.push_back(id), PutU(out, b.size()), out.insert(out.end(), b.begin(), b.end()); };
    const std::vector<std::uint8_t> globalEntry{0x7e, 0x01, 0x42, 0x00, 0x0b}; // mut i64 = 0
    std::vector<std::uint8_t> exportEntry;
    PutU(exportEntry, 12);
    const char* name = "__macro_fuel";
    exportEntry.insert(exportEntry.end(), name, name + 12);
    exportEntry.push_back(0x03), PutU(exportEntry, fuel);
    bool globalDone = false, exportDone = false;
    auto addMissing = [&](int beforeRank) { // sections we create, placed where the order wants them
        if (!globalDone && !hasSection(6) && rank(6) < beforeRank) { body.clear(), PutU(body, 1), body.insert(body.end(), globalEntry.begin(), globalEntry.end()), putSection(6, body), globalDone = true; }
        if (!exportDone && !hasSection(7) && rank(7) < beforeRank) { body.clear(), PutU(body, 1), body.insert(body.end(), exportEntry.begin(), exportEntry.end()), putSection(7, body), exportDone = true; }
    };
    for (const Section& s : sections) {
        if (s.id != 0) { addMissing(rank(s.id)); }
        Cursor r{s.body};
        body.clear();
        if (s.id == 6 || s.id == 7) { // one more entry
            const std::uint64_t n = r.U();
            PutU(body, n + 1);
            body.insert(body.end(), s.body.begin() + std::ptrdiff_t(r.at), s.body.end());
            const auto& entry = s.id == 6 ? globalEntry : exportEntry;
            body.insert(body.end(), entry.begin(), entry.end());
            putSection(s.id, body);
            (s.id == 6 ? globalDone : exportDone) = true;
        } else if (s.id == 10) {
            const std::uint64_t n = r.U();
            PutU(body, n);
            std::vector<std::uint8_t> f;
            for (std::uint64_t i = 0; i < n; ++i) {
                const std::uint64_t size = r.U();
                if (r.bad || r.at + size > s.body.size()) { return fail("truncated function body"); }
                f.clear();
                if (!InstrumentBody(s.body.subspan(r.at, std::size_t(size)), fuel, f)) { return fail("unknown instruction in a function body"); }
                r.at += std::size_t(size);
                PutU(body, f.size()), body.insert(body.end(), f.begin(), f.end());
            }
            putSection(10, body);
        } else {
            out.push_back(s.id), PutU(out, s.body.size()), out.insert(out.end(), s.body.begin(), s.body.end());
        }
    }
    addMissing(1000);
    return out;
}

std::vector<std::uint8_t> CapResources(std::span<const std::uint8_t> bytes, std::uint32_t maxMemoryPages, std::uint32_t maxTableSize, std::string* error) {
    auto fail = [&](const char* why) { if (error) { *error = why; } return std::vector<std::uint8_t>{}; };
    if (bytes.size() < 8 || std::memcmp(bytes.data(), "\0asm\x01\0\0\0", 8) != 0) { return fail("not a wasm 1 binary"); }
    std::vector<std::uint8_t> out(bytes.begin(), bytes.begin() + 8), body;
    // limits {flags, min[, max]} -> the same with a maximum of at most `cap`; false when even the minimum is above it
    auto limits = [&](Cursor& r, std::uint32_t cap) {
        const std::uint8_t flags = r.Byte();
        const std::uint64_t min = r.U();
        std::uint64_t max = (flags & 1) ? r.U() : cap;
        if (r.bad || min > cap) { return false; }
        max = std::min<std::uint64_t>(max, cap);
        body.push_back(std::uint8_t(flags | 1)), PutU(body, min), PutU(body, max);
        return true;
    };
    Cursor c{bytes, 8};
    while (!c.Done() && !c.bad) {
        const std::uint8_t id = c.Byte();
        const std::uint64_t size = c.U();
        if (c.bad || c.at + size > bytes.size()) { return fail("truncated section"); }
        const std::span<const std::uint8_t> sec = bytes.subspan(c.at, std::size_t(size));
        c.at += std::size_t(size);
        if (id != 4 && id != 5) { out.push_back(id), PutU(out, sec.size()), out.insert(out.end(), sec.begin(), sec.end()); continue; }
        Cursor r{sec};
        body.clear();
        const std::uint64_t n = r.U();
        PutU(body, n);
        for (std::uint64_t i = 0; i < n && !r.bad; ++i) {
            if (id == 4) { body.push_back(r.Byte()); } // (the table's element type)
            if (!limits(r, id == 4 ? maxTableSize : maxMemoryPages)) { return fail(id == 4 ? "table larger than this host allows" : "memory larger than this host allows"); }
        }
        if (r.bad) { return fail("truncated section"); }
        out.push_back(id), PutU(out, body.size()), out.insert(out.end(), body.begin(), body.end());
    }
    return out;
}

} // namespace macro::wasm
