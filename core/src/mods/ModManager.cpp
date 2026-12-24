#include "macro/core/mods/ModManager.hpp"
#include "macro/core/Utf8Path.hpp"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <cstdio>
#include <map>
#include <set>
#include "macro/core/Hash.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Log.hpp"

namespace macro::mods {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------------------------------------------
// Versions

namespace {
struct Version { long major = 0, minor = 0, patch = 0; int parts = 0; };

bool ParseVersion(std::string_view s, Version& v) {
    v = {};
    long* fields[3] = {&v.major, &v.minor, &v.patch};
    std::size_t i = 0;
    while (i <= s.size() && v.parts < 3) {
        if (i < s.size() && (s[i] == 'x' || s[i] == 'X' || s[i] == '*')) { return true; } // wildcard: stop here
        const char* begin = s.data() + i;
        long value = 0;
        const auto [ptr, ec] = std::from_chars(begin, s.data() + s.size(), value);
        if (ec != std::errc() || value < 0) { return v.parts > 0; }
        *fields[v.parts++] = value;
        i = std::size_t(ptr - s.data());
        if (i >= s.size() || s[i] != '.') { return true; }
        ++i;
    }
    return v.parts > 0;
}
int Compare(const Version& a, const Version& b) {
    if (a.major != b.major) { return a.major < b.major ? -1 : 1; }
    if (a.minor != b.minor) { return a.minor < b.minor ? -1 : 1; }
    if (a.patch != b.patch) { return a.patch < b.patch ? -1 : 1; }
    return 0;
}
bool SatisfiesOne(const Version& v, std::string_view term) {
    if (term.empty() || term == "*" || term == "x") { return true; }
    std::string_view op;
    for (std::string_view candidate : {">=", "<=", ">", "<", "=", "^", "~"}) {
        if (term.substr(0, candidate.size()) == candidate) { op = candidate; break; }
    }
    Version r;
    if (!ParseVersion(term.substr(op.size()), r)) { return false; }
    const int c = Compare(v, r);
    if (op == ">=") { return c >= 0; }
    if (op == "<=") { return c <= 0; }
    if (op == ">") { return c > 0; }
    if (op == "<") { return c < 0; }
    if (op == "^") {
        if (c < 0) { return false; }
        if (r.major > 0 || r.parts < 2) { return v.major == r.major; }
        if (r.minor > 0 || r.parts < 3) { return v.major == 0 && v.minor == r.minor; }
        return v.major == 0 && v.minor == 0 && v.patch == r.patch;
    }
    if (op == "~") { return c >= 0 && v.major == r.major && (r.parts < 2 || v.minor == r.minor); }
    // exact, or a prefix ("1.2" / "1.x" match any 1.2.*)
    if (r.parts >= 1 && v.major != r.major) { return false; }
    if (r.parts >= 2 && v.minor != r.minor) { return false; }
    if (r.parts >= 3 && v.patch != r.patch) { return false; }
    return true;
}
} // namespace

bool VersionSatisfies(std::string_view version, std::string_view range) {
    Version v;
    if (!ParseVersion(version, v)) { return false; }
    std::size_t start = 0;
    while (true) { // alternatives separated by ||, each a space-separated AND of terms
        const std::size_t bar = range.find("||", start);
        const std::string_view alt = range.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start);
        bool all = true;
        std::size_t p = 0;
        while (p < alt.size() && all) {
            while (p < alt.size() && alt[p] == ' ') { ++p; }
            std::size_t q = p;
            while (q < alt.size() && alt[q] != ' ') { ++q; }
            if (q > p) { all = SatisfiesOne(v, alt.substr(p, q - p)); }
            p = q;
        }
        if (all) { return true; }
        if (bar == std::string_view::npos) { return false; }
        start = bar + 2;
    }
}

// ---------------------------------------------------------------------------------------------------------------

namespace {
// C stdio rather than <fstream> (not in every libc++ build, e.g. the web one)
bool ReadFile(const fs::path& path, std::vector<std::uint8_t>& out) {
    std::FILE* f = OpenFileUtf8(Utf8FromPath(path), "rb");
    if (!f) { return false; }
    out.clear();
    std::uint8_t buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) { out.insert(out.end(), buf, buf + n); }
    std::fclose(f);
    return true;
}
[[maybe_unused]] bool WriteFile(const fs::path& path, std::string_view bytes) {
    std::FILE* f = OpenFileUtf8(Utf8FromPath(path), "wb");
    if (!f) { return false; }
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && ok;
}
std::vector<std::string> Strings(const Json& j) {
    std::vector<std::string> out;
    for (const Json& item : j.Items()) { if (item.IsString()) { out.push_back(item.String()); } }
    return out;
}
std::vector<std::string> SortedFiles(const fs::path& root) {
    std::vector<std::string> files;
#if defined(__wasm__) // no directory listing on the web build: mods come from elsewhere there
    (void)root;
#else
    std::vector<std::pair<fs::path, std::string>> dirs{{root, ""}}; // (no recursive_directory_iterator on every target)
    while (!dirs.empty()) {
        const auto [dir, prefix] = dirs.back();
        dirs.pop_back();
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = prefix + Utf8FromPath(it->path().filename());
            if (it->is_directory(ec)) { dirs.push_back({it->path(), name + "/"}); }
            else if (it->is_regular_file(ec)) { files.push_back(name); }
        }
    }
#endif
    std::sort(files.begin(), files.end());
    return files;
}
/// mod.json without its "signature" member, compact (what a signature covers).
std::string UnsignedManifest(const std::vector<std::uint8_t>& bytes) {
    const Json j = Json::Parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    std::vector<Json::Member> members;
    for (const Json::Member& m : j.Members()) { if (m.first != "signature") { members.push_back(m); } }
    return Json::MakeObject(std::move(members)).Dump();
}
bool SafeRelativePath(std::string_view p) {
    if (p.empty() || p.size() > 512 || p.front() == '/' || p.find('\\') != std::string_view::npos || p.find(':') != std::string_view::npos) { return false; }
    std::size_t start = 0;
    while (start <= p.size()) {
        const std::size_t slash = p.find('/', start);
        const std::string_view part = p.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (part.empty() || part == "." || part == "..") { return false; }
        for (char c : part) { if (static_cast<unsigned char>(c) < 0x20) { return false; } }
        if (slash == std::string_view::npos) { break; }
        start = slash + 1;
    }
    return true;
}
bool SafeId(std::string_view id) {
    if (id.empty() || id.size() > 64) { return false; }
    for (char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) { return false; }
    }
    return id != "." && id != "..";
}
} // namespace

ModManager::ModManager(ModManagerConfig config) : m_config(std::move(config)) {}
ModManager::~ModManager() { Shutdown(); }

void ModManager::Scan() {
    std::vector<ModInfo> found;
    for (const std::string& folder : m_config.modFolders) {
        std::vector<fs::path> dirs;
#if defined(__wasm__)
        (void)folder;
#else
        std::error_code ec;
        for (fs::directory_iterator it(PathFromUtf8(folder), ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec)) { dirs.push_back(it->path()); }
        }
#endif
        std::sort(dirs.begin(), dirs.end());
        for (const fs::path& dir : dirs) {
            std::vector<std::uint8_t> bytes;
            if (!ReadFile(dir / "mod.json", bytes)) { continue; }
            ModInfo info;
            info.folder = Utf8FromPath(dir);
            std::string error;
            const Json j = Json::Parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), &error);
            ModManifest& m = info.manifest;
            if (!j.IsObject()) { info.problems.push_back("mod.json: " + (error.empty() ? std::string("not an object") : error)); }
            m.id = std::string(j["id"].String(""));
            m.name = std::string(j["name"].String(m.id));
            m.version = std::string(j["version"].String("0.0.0"));
            m.author = std::string(j["author"].String(""));
            m.description = std::string(j["description"].String(""));
            m.gameVersion = std::string(j["game"].String("*"));
            m.dependencies = Strings(j["dependencies"]);
            m.conflicts = Strings(j["conflicts"]);
            m.permissions = Strings(j["permissions"]);
            m.entryScript = std::string(j["entry"].String(""));
            m.profile = std::string(j["profile"].String(""));
            m.authorKey = std::string(j["authorKey"].String(""));
            m.signature = std::string(j["signature"].String(""));
            if (m.id.empty()) { m.id = Utf8FromPath(dir.filename()); info.problems.push_back("mod.json has no \"id\""); }
            // keep the player's choice across rescans
            for (const ModInfo& old : m_mods) { if (old.manifest.id == m.id) { info.enabled = old.enabled; } }
            found.push_back(std::move(info));
        }
    }
    m_mods = std::move(found);
    Resolve();
}

bool ModManager::SetEnabled(std::string_view id, bool enabled) {
    for (ModInfo& m : m_mods) {
        if (m.manifest.id == id) { m.enabled = enabled; Resolve(); return true; }
    }
    return false;
}

void ModManager::Grant(std::string_view id, std::string capability) { m_grants.emplace_back(std::string(id), std::move(capability)); }

std::vector<std::string> ModManager::LoadOrder() const { return m_resolved; }

void ModManager::Resolve() {
    std::map<std::string, ModInfo*> byId;
    // fixed problems first (from the manifest itself), then the ones that depend on what else is enabled
    for (ModInfo& m : m_mods) {
        std::vector<std::string> keep;
        for (std::string& p : m.problems) { if (p.rfind("mod.json", 0) == 0) { keep.push_back(p); } }
        m.problems = std::move(keep);
        const ModManifest& mf = m.manifest;
        if (byId.count(mf.id)) { m.problems.push_back("another mod already uses the id \"" + mf.id + "\""); continue; }
        byId[mf.id] = &m;
        if (!VersionSatisfies(m_config.gameVersion, mf.gameVersion)) {
            m.problems.push_back("made for game version " + mf.gameVersion + " (this is " + m_config.gameVersion + ")");
        }
        if (!mf.entryScript.empty()) {
            const bool known = std::any_of(m_config.profiles.begin(), m_config.profiles.end(), [&](const ModProfile& p) { return p.name == mf.profile; });
            if (mf.profile.empty()) { m.problems.push_back("has code but names no profile"); }
            else if (!known) { m.problems.push_back("profile \"" + mf.profile + "\" is not offered by this game"); }
        }
        if (m.signature == ModInfo::Signature::Unchecked) {
            if (mf.authorKey.empty() || mf.signature.empty()) { m.signature = ModInfo::Signature::Unsigned; }
            else if (m_config.verifySignature) {
                const std::vector<std::uint8_t> msg = SignedMessage(m.folder);
                m.signature = m_config.verifySignature(msg, mf.authorKey, mf.signature) ? ModInfo::Signature::Valid : ModInfo::Signature::Invalid;
            }
        }
        if (m.signature == ModInfo::Signature::Invalid) { m.problems.push_back("signature does not match its files"); }
        if (m_config.requireSignatures && m.signature != ModInfo::Signature::Valid) { m.problems.push_back("unsigned (this game requires signed mods)"); }
    }
    // order: the player's, then the rest by id
    std::vector<std::string> order;
    for (const std::string& id : m_order) { if (byId.count(id) && std::find(order.begin(), order.end(), id) == order.end()) { order.push_back(id); } }
    std::vector<std::string> rest;
    for (const auto& [id, m] : byId) { if (std::find(order.begin(), order.end(), id) == order.end()) { rest.push_back(id); } }
    order.insert(order.end(), rest.begin(), rest.end());
    auto position = [&](const std::string& id) { return std::size_t(std::find(order.begin(), order.end(), id) - order.begin()); };
    auto depId = [](const std::string& dep) { return dep.substr(0, dep.find('@')); };
    for (const std::string& id : order) {
        ModInfo& m = *byId[id];
        if (!m.enabled) { continue; }
        for (const std::string& dep : m.manifest.dependencies) {
            const std::string did = depId(dep);
            const std::string range = dep.find('@') == std::string::npos ? "*" : dep.substr(dep.find('@') + 1);
            const auto it = byId.find(did);
            if (it == byId.end()) { m.problems.push_back("needs \"" + did + "\" (not installed)"); }
            else if (!it->second->enabled) { m.problems.push_back("needs \"" + did + "\" (installed but disabled)"); }
            else if (!VersionSatisfies(it->second->manifest.version, range)) {
                m.problems.push_back("needs \"" + did + "\" " + range + " (installed: " + it->second->manifest.version + ")");
            }
        }
        for (const std::string& c : m.manifest.conflicts) {
            const auto it = byId.find(c);
            if (it != byId.end() && it->second->enabled && position(c) < position(id)) { m.problems.push_back("conflicts with \"" + c + "\""); }
        }
    }
    // a mod that cannot load takes its dependents with it
    for (bool changed = true; changed;) {
        changed = false;
        for (const std::string& id : order) {
            ModInfo& m = *byId[id];
            if (!m.enabled || !m.problems.empty()) { continue; }
            for (const std::string& dep : m.manifest.dependencies) {
                const auto it = byId.find(depId(dep));
                if (it != byId.end() && !it->second->problems.empty()) {
                    m.problems.push_back("needs \"" + depId(dep) + "\", which cannot load");
                    changed = true;
                    break;
                }
            }
        }
    }
    // the player's order, each mod's dependencies placed just before it (depth first)
    m_resolved.clear();
    std::set<std::string> visiting;
    std::function<bool(const std::string&)> place = [&](const std::string& id) -> bool {
        if (std::find(m_resolved.begin(), m_resolved.end(), id) != m_resolved.end()) { return true; }
        if (!visiting.insert(id).second) { return false; } // cycle
        ModInfo& m = *byId[id];
        for (const std::string& d : m.manifest.dependencies) {
            if (!place(depId(d))) { visiting.erase(id); return false; }
        }
        visiting.erase(id);
        m_resolved.push_back(id);
        return true;
    };
    for (const std::string& id : order) {
        ModInfo& m = *byId[id];
        if (!m.enabled || !m.problems.empty()) { continue; }
        const std::vector<std::string> before = m_resolved;
        if (!place(id)) { m_resolved = before; m.problems.push_back("dependency cycle"); }
    }
}

std::vector<std::string> ModManager::Apply() {
    Shutdown();
    Resolve();
    std::vector<std::string> problems;
    for (const ModInfo& m : m_mods) {
        if (!m.enabled) { continue; }
        for (const std::string& p : m.problems) { problems.push_back(m.manifest.id + ": " + p); }
    }
    m_applied.clear();
    for (const std::string& id : m_resolved) {
        const auto it = std::find_if(m_mods.begin(), m_mods.end(), [&](const ModInfo& m) { return m.manifest.id == id; });
        const ModInfo& info = *it;
        m_applied.push_back(info.folder);
        const ModManifest& mf = info.manifest;
        if (mf.entryScript.empty()) { continue; }
        auto fail = [&](const std::string& why) { problems.push_back(id + ": " + why); };
        if (!SafeRelativePath(mf.entryScript)) { fail("bad entry path"); continue; }
        std::vector<std::uint8_t> bytes;
        if (!ReadFile(PathFromUtf8(info.folder) / mf.entryScript, bytes)) { fail("cannot read " + mf.entryScript); continue; }
        const ModProfile* profile = nullptr;
        for (const ModProfile& p : m_config.profiles) { if (p.name == mf.profile) { profile = &p; } }
        auto mod = std::make_unique<LoadedMod>();
        mod->id = id, mod->profile = profile;
        for (const auto& [gid, cap] : m_grants) {
            if (gid == id && std::find(mf.permissions.begin(), mf.permissions.end(), cap) != mf.permissions.end()) { mod->granted.push_back(cap); }
        }
        mod->rng = Fnv1a64(id) ^ (m_config.seed * 0x9E3779B97F4A7C15ull);
        if (mod->rng == 0) { mod->rng = 1; }
        wasm::CompileOptions options;
        options.fuel = true, options.canonicalNaN = profile->deterministic;
        // web builds: the page's engine (its JIT) unless the profile needs bit-exact floats; ours if that fails
        options.browser = !profile->deterministic && wasm::BrowserEngineAvailable();
        std::string error;
        auto module = wasm::Decode(bytes, options, &error);
        if (!module) { fail("invalid wasm: " + error); continue; }
        wasm::Imports imports;
        if (m_config.api) { m_config.api->AddImports(imports, *profile, mod->granted); }
        wasm::Limits limits;
        limits.maxMemoryPages = profile->maxMemoryPages;
        mod->instance = wasm::Instance::Instantiate(module, imports, limits, &error);
        if (!mod->instance && options.browser && error.rfind("browser engine:", 0) == 0) {
            options.browser = false;
            module = wasm::Decode(bytes, options, &error);
            mod->instance = module ? wasm::Instance::Instantiate(module, imports, limits, &error) : nullptr;
        }
        if (!mod->instance) {
            if (error.rfind("unknown import", 0) == 0) { error += " (not offered to profile \"" + profile->name + "\" or not granted)"; }
            fail(error);
            continue;
        }
        mod->instance->userData = mod.get();
        LoadedMod& ref = *mod;
        m_running.push_back(std::move(mod));
        if (!CallExport(ref, "mod_init", {})) {
            problems.push_back(m_runtimeProblems.back());
            m_running.pop_back();
        }
    }
    return problems;
}

bool ModManager::CallExport(LoadedMod& mod, std::string_view name, std::span<const wasm::Value> args) {
    if (!mod.instance->ExportedFunction(name)) { return true; }
    const ModProfile& p = *mod.profile;
    mod.instance->SetFuel(p.fuelPerCall > 0 ? p.fuelPerCall : INT64_MAX);
    mod.instance->SetDeadline(p.millisecondsPerCall > 0 ? wasm::Instance::NowNs() + std::int64_t(p.millisecondsPerCall * 1e6) : 0);
    const wasm::Trap t = mod.instance->Call(name, args, nullptr);
    mod.instance->SetDeadline(0);
    if (t == wasm::Trap::None) { return true; }
    std::string why = wasm::TrapName(t);
    if (t == wasm::Trap::OutOfFuel) { why = "used its whole instruction budget"; }
    if (t == wasm::Trap::Interrupted) { why = "ran over its time budget"; }
    if (!mod.instance->TrapMessage().empty()) { why += " (" + mod.instance->TrapMessage() + ")"; }
    m_runtimeProblems.push_back(mod.id + ": " + why + " in " + std::string(name) + "; stopped");
    if (Logger* logger = DefaultLogger()) { logger->Warn("Mods", "{}", m_runtimeProblems.back()); }
    return false;
}

void ModManager::Update(float dt) {
    const wasm::Value arg = wasm::Value::F32(dt);
    for (std::size_t i = 0; i < m_running.size();) {
        LoadedMod& m = *m_running[i];
        m.simTime += double(dt), ++m.frame;
        if (CallExport(m, "mod_update", std::span<const wasm::Value>(&arg, 1))) { ++i; }
        else { m_running.erase(m_running.begin() + std::ptrdiff_t(i)); }
    }
}

void ModManager::Broadcast(std::string_view exportName) {
    for (std::size_t i = 0; i < m_running.size();) {
        if (CallExport(*m_running[i], exportName, {})) { ++i; }
        else { m_running.erase(m_running.begin() + std::ptrdiff_t(i)); }
    }
}

void ModManager::Shutdown() {
    for (auto it = m_running.rbegin(); it != m_running.rend(); ++it) { CallExport(**it, "mod_shutdown", {}); }
    m_running.clear();
}

std::unique_ptr<IMount> ModManager::ContentMount(std::unique_ptr<IMount> game) const {
    std::vector<std::unique_ptr<IMount>> layers;
    for (auto it = m_applied.rbegin(); it != m_applied.rend(); ++it) { layers.push_back(std::make_unique<DirectoryMount>(*it)); }
    layers.push_back(std::move(game));
    return std::make_unique<OverlayMount>(std::move(layers));
}

std::uint64_t ModManager::Fingerprint() const {
    std::string text;
    for (const std::string& id : m_resolved) {
        for (const ModInfo& m : m_mods) {
            if (m.manifest.id != id) { continue; }
            text += id + "@" + m.manifest.version + ";";
            std::vector<std::uint8_t> code;
            if (!m.manifest.entryScript.empty() && ReadFile(PathFromUtf8(m.folder) / m.manifest.entryScript, code)) {
                text += std::to_string(Fnv1a64(std::string_view(reinterpret_cast<const char*>(code.data()), code.size()))) + ";";
            }
        }
    }
    return Fnv1a64(text);
}

std::vector<std::uint8_t> ModManager::SignedMessage(const std::string& folder) {
    std::vector<std::uint8_t> out;
    for (const std::string& rel : SortedFiles(PathFromUtf8(folder))) {
        std::vector<std::uint8_t> bytes;
        if (!ReadFile(PathFromUtf8(folder) / rel, bytes)) { continue; }
        if (rel == "mod.json") {
            const std::string m = UnsignedManifest(bytes);
            bytes.assign(m.begin(), m.end());
        }
        const std::string header = rel + "\n" + std::to_string(bytes.size()) + "\n";
        out.insert(out.end(), header.begin(), header.end());
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

namespace {
constexpr std::string_view kPackMagic = "MACROMOD1\n";
constexpr std::uint64_t kMaxPackFiles = 20000, kMaxPackBytes = 1ull << 30;
} // namespace

bool ModManager::Pack(const std::string& folder, std::vector<std::uint8_t>& out, std::string* error) {
    out.assign(kPackMagic.begin(), kPackMagic.end());
    const std::vector<std::string> files = SortedFiles(PathFromUtf8(folder));
    if (std::find(files.begin(), files.end(), "mod.json") == files.end()) { if (error) { *error = "no mod.json"; } return false; }
    for (const std::string& rel : files) {
        std::vector<std::uint8_t> bytes;
        if (!ReadFile(PathFromUtf8(folder) / rel, bytes)) { if (error) { *error = "cannot read " + rel; } return false; }
        const std::string header = rel + "\n" + std::to_string(bytes.size()) + "\n";
        out.insert(out.end(), header.begin(), header.end());
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return true;
}

bool ModManager::Install(std::span<const std::uint8_t> packed, const std::string& modsFolder, std::string* id, std::string* error) {
    auto fail = [&](std::string why) { if (error) { *error = std::move(why); } return false; };
    const std::string_view data(reinterpret_cast<const char*>(packed.data()), packed.size());
    if (data.substr(0, kPackMagic.size()) != kPackMagic) { return fail("not a mod package"); }
    // parse and check everything before writing anything
    struct Entry { std::string path; std::string_view bytes; };
    std::vector<Entry> entries;
    std::size_t p = kPackMagic.size();
    std::uint64_t total = 0;
    while (p < data.size()) {
        const std::size_t nl1 = data.find('\n', p);
        if (nl1 == std::string_view::npos) { return fail("truncated package"); }
        const std::size_t nl2 = data.find('\n', nl1 + 1);
        if (nl2 == std::string_view::npos) { return fail("truncated package"); }
        Entry e;
        e.path = std::string(data.substr(p, nl1 - p));
        std::uint64_t size = 0;
        const auto [ptr, ec] = std::from_chars(data.data() + nl1 + 1, data.data() + nl2, size);
        if (ec != std::errc() || ptr != data.data() + nl2) { return fail("bad size for " + e.path); }
        if (!SafeRelativePath(e.path)) { return fail("unsafe path in package: " + e.path); }
        if (size > data.size() - (nl2 + 1)) { return fail("truncated package"); }
        total += size;
        if (total > kMaxPackBytes || entries.size() >= kMaxPackFiles) { return fail("package too large"); }
        e.bytes = data.substr(nl2 + 1, std::size_t(size));
        entries.push_back(std::move(e));
        p = nl2 + 1 + std::size_t(size);
    }
    const auto manifest = std::find_if(entries.begin(), entries.end(), [](const Entry& e) { return e.path == "mod.json"; });
    if (manifest == entries.end()) { return fail("package has no mod.json"); }
    const Json j = Json::Parse(manifest->bytes);
    const std::string modId(j["id"].String(""));
    if (!SafeId(modId)) { return fail("bad mod id \"" + modId + "\""); }
    // write to a staging folder, then swap it in (an old version is replaced only once the new one is complete)
#if defined(__wasm__)
    (void)modsFolder, (void)id;
    return fail("installing mods needs a native file system");
#else
    std::error_code ec;
    const fs::path target = PathFromUtf8(modsFolder) / modId, staging = PathFromUtf8(modsFolder) / ("." + modId + ".installing");
    fs::remove_all(staging, ec);
    for (const Entry& e : entries) {
        const fs::path out = staging / PathFromUtf8(e.path);
        fs::create_directories(out.parent_path(), ec);
        if (!WriteFile(out, e.bytes)) { fs::remove_all(staging, ec); return fail("cannot write " + e.path); }
    }
    fs::remove_all(target, ec);
    fs::rename(staging, target, ec);
    if (ec) { return fail("cannot install: " + ec.message()); }
    if (id) { *id = modId; }
    return true;
#endif
}

} // namespace macro::mods
