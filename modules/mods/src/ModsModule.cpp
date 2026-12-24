#include "macro/mods/ModsModule.hpp"

#include <algorithm>

#include "macro/core/online/IOnlineService.hpp"
#include "macro/core/FileSystem.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Log.hpp"
#include "macro/core/Scheduler.hpp"
#include "macro/core/Services.hpp"

namespace macro::mods {

namespace {
/// A mount that forwards to one owned elsewhere (game:// keeps its original; the overlay only borrows it).
class BorrowedMount final : public IMount {
public:
    explicit BorrowedMount(IMount* m) : m_m(m) {}
    bool Exists(std::string_view p) const override { return m_m->Exists(p); }
    std::optional<ByteBuffer> Read(std::string_view p) const override { return m_m->Read(p); }
    bool Writable() const override { return m_m->Writable(); }
    bool Write(std::string_view p, const void* d, std::size_t n) override { return m_m->Write(p, d, n); }
    bool Remove(std::string_view p) override { return m_m->Remove(p); }
    std::vector<std::string> List(std::string_view p) const override { return m_m->List(p); }
    std::uint64_t ModifiedStamp(std::string_view p) const override { return m_m->ModifiedStamp(p); }
    std::string NativePath(std::string_view p) const override { return m_m->NativePath(p); }
    FileVisibility Visibility() const override { return m_m->Visibility(); }
private:
    IMount* m_m;
};
} // namespace

bool ModsModule::Initialize(EngineContext& ctx) {
    m_ctx = ctx; // a copy: the context the engine passes lives only for this call
    if (m_config.modFolders.empty()) {
        if (const std::string game = ctx.files->NativePath(Uri("game://mods")); !game.empty()) { m_config.modFolders.push_back(game); }
        if (const std::string user = ctx.files->NativePath(Uri("user://mods")); !user.empty()) { m_config.modFolders.push_back(user); }
    }
    if (const IOnlineService* online = ctx.services->Get<IOnlineService>()) { // Workshop items (Steam) as mod folders
        for (const UgcItem& item : online->SubscribedItems()) {
            if (!item.folder.empty() && std::find(m_config.modFolders.begin(), m_config.modFolders.end(), item.folder) == m_config.modFolders.end()) { m_config.modFolders.push_back(item.folder); }
        }
    }
    m_manager = std::make_unique<ModManager>(m_config);
    m_manager->Scan();
    if (const auto text = ctx.files->ReadText(Uri("user://mods.json"))) { // the player's choices from last time
        const Json j = Json::Parse(*text);
        for (const Json::Member& m : j["enabled"].Members()) { m_manager->SetEnabled(m.first, m.second.Bool(true)); }
        std::vector<std::string> order;
        for (const Json& id : j["order"].Items()) { order.emplace_back(id.String("")); }
        if (!order.empty()) { m_manager->SetLoadOrder(std::move(order)); }
    }
    m_game = ctx.files->Take("game");
    Reapply();
    ctx.services->Provide<IModSystem>(m_manager.get(), ctx.owner);
    ctx.scheduler->Add("Mods.Update", Phase::Update, [this](World&, const FrameTime& t) {
        m_manager->Update(t.deltaTime);
        const auto& problems = m_manager->RuntimeProblems();
        for (; m_reported < problems.size(); ++m_reported) { m_ctx->log->Warn("Mods", "{}", problems[m_reported]); }
    }, ctx.owner);
    return true;
}

void ModsModule::Reapply() {
    if (!m_manager) { return; }
    m_manager->Shutdown();
    for (const std::string& p : m_manager->Apply()) { m_ctx->log->Warn("Mods", "{}", p); }
    m_ctx->log->Info("Mods", "{} mod(s) found, {} running", m_manager->Mods().size(), m_manager->Running().size());
    Layer();
}

void ModsModule::Layer() {
    if (!m_game) { return; }
    m_ctx->files->Unmount("game");
    m_ctx->files->Mount("game", m_manager->ContentMount(std::make_unique<BorrowedMount>(m_game.get())));
}

bool ModsModule::SaveChoices() {
    if (!m_manager || !m_ctx) { return false; }
    std::vector<Json::Member> enabled;
    for (const ModInfo& m : m_manager->Mods()) { enabled.emplace_back(m.manifest.id, Json::MakeBool(m.enabled)); }
    std::vector<Json> order;
    for (const std::string& id : m_manager->LoadOrder()) { order.push_back(Json::MakeString(id)); }
    const std::string text = Json::MakeObject({{"enabled", Json::MakeObject(std::move(enabled))}, {"order", Json::MakeArray(std::move(order))}}).Dump();
    return m_ctx->files->WriteText(Uri("user://mods.json"), text);
}

void ModsModule::Shutdown(EngineContext& ctx) {
    if (m_manager) { m_manager->Shutdown(); }
    if (m_game) { // game:// back as it was
        ctx.files->Unmount("game");
        ctx.files->Mount("game", std::move(m_game));
    }
    m_manager.reset();
}

} // namespace macro::mods
