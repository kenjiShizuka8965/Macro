#include "macro/core/SceneFile.hpp"
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include "macro/core/Components.hpp"
#include "macro/core/Json.hpp"
#include "macro/core/Reflect.hpp"

namespace macro::scene {

namespace {
/// Rewrites every Entity field of `type` in `bytes` (nested structs too).
template <typename Fn> void ForEachEntityField(const reflect::TypeInfo& type, std::uint8_t* bytes, Fn&& fn) {
    for (const reflect::Field& f : type.fields) {
        if (f.type == reflect::FieldType::Entity) {
            Entity e;
            std::memcpy(&e, bytes + f.offset, sizeof e);
            e = fn(e);
            std::memcpy(bytes + f.offset, &e, sizeof e);
        } else if (f.type == reflect::FieldType::Struct && f.nested) {
            ForEachEntityField(*f.nested, bytes + f.offset, fn);
        }
    }
}
} // namespace

std::string Save(const World& world, const std::vector<Entity>* entities) {
    const auto& types = reflect::Registry::Get().All();
    std::vector<Entity> list;
    if (entities) { list = *entities; }
    else {
        for (std::uint32_t i = 0; i < world.SlotCount(); ++i) {
            const Entity e = world.EntityAt(i);
            if (!e.IsValid() || world.IsResourceEntity(e)) { continue; }
            const bool reflected = std::any_of(types.begin(), types.end(), [&](const auto& t) {
                const ComponentPool* pool = t->component ? world.FindPool(t->id) : nullptr;
                return pool && pool->Has(e.index);
            });
            if (reflected) { list.push_back(e); }
        }
    }
    std::unordered_map<std::uint64_t, std::uint32_t> localId;
    for (std::size_t i = 0; i < list.size(); ++i) { localId[list[i].Packed()] = std::uint32_t(i + 1); }
    std::vector<Json> items;
    std::vector<std::uint8_t> scratch;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Entity e = list[i];
        std::vector<Json::Member> comps;
        for (const auto& t : types) {
            if (!t->component) { continue; }
            const ComponentPool* pool = world.FindPool(t->id);
            const void* data = pool ? pool->Get(e.index) : nullptr;
            if (!data || !world.IsAlive(e)) { continue; }
            scratch.assign(static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + t->size);
            ForEachEntityField(*t, scratch.data(), [&](Entity ref) {
                const auto it = localId.find(ref.Packed());
                return it == localId.end() ? kNullEntity : Entity{it->second, 0}; // (outside the saved set: dropped)
            });
            comps.emplace_back(std::string(t->name), reflect::ToJson(*t, scratch.data()));
        }
        items.push_back(Json::MakeObject({{"id", Json::MakeNumber(double(i + 1))}, {"components", Json::MakeObject(std::move(comps))}}));
    }
    return Json::MakeObject({{"format", Json::MakeString("macro-scene")}, {"version", Json::MakeNumber(1)}, {"entities", Json::MakeArray(std::move(items))}}).Dump();
}

bool Load(World& world, std::string_view text, LoadResult* result, std::string* error) {
    auto fail = [&](std::string why) { if (error) { *error = std::move(why); } return false; };
    std::string parseError;
    const Json doc = Json::Parse(text, &parseError);
    if (!doc.IsObject()) { return fail(parseError.empty() ? "not a scene file" : parseError); }
    if (doc["format"].String("") != "macro-scene") { return fail("not a macro-scene file"); }
    if (doc["version"].Int(0) > 1) { return fail("made by a newer version of the engine"); }
    const Json& ents = doc["entities"];
    // create every entity first (references may point forwards)
    std::unordered_map<std::uint32_t, Entity> byId;
    std::vector<Entity> created;
    for (const Json& item : ents.Items()) {
        const Entity e = world.Create();
        created.push_back(e);
        const int id = item["id"].Int(0);
        if (id > 0) { byId[std::uint32_t(id)] = e; }
    }
    std::vector<std::string> warnings;
    std::vector<std::uint8_t> scratch;
    for (std::size_t i = 0; i < ents.Size(); ++i) {
        const Json& item = ents[i];
        for (const Json::Member& m : item["components"].Members()) {
            const reflect::TypeInfo* t = reflect::Registry::Get().Find(m.first);
            if (!t || !t->component) {
                const std::string w = "unknown component \"" + m.first + "\" skipped";
                if (std::find(warnings.begin(), warnings.end(), w) == warnings.end()) { warnings.push_back(w); }
                continue;
            }
            scratch.assign(static_cast<const std::uint8_t*>(t->defaults), static_cast<const std::uint8_t*>(t->defaults) + t->size);
            reflect::FromJson(*t, m.second, scratch.data());
            ForEachEntityField(*t, scratch.data(), [&](Entity ref) {
                const auto it = ref.generation == 0 ? byId.find(ref.index) : byId.end();
                return it == byId.end() ? kNullEntity : it->second;
            });
            void* dst = t->emplace(world, created[i]);
            std::memcpy(dst, scratch.data(), t->size);
        }
    }
    if (result) { result->created = std::move(created), result->warnings = std::move(warnings); }
    return true;
}

std::vector<Entity> Subtree(const World& world, Entity root) {
    std::vector<Entity> out;
    if (!world.IsAlive(root)) { return out; }
    out.push_back(root);
    const ComponentPool* parents = world.FindPool(TypeIdOf<Parent>());
    if (!parents) { return out; }
    for (std::size_t k = 0; k < out.size(); ++k) { // breadth first over Parent links
        for (std::size_t i = 0; i < parents->Size(); ++i) {
            const Parent* p = static_cast<const Parent*>(const_cast<ComponentPool*>(parents)->DataAt(i));
            if (p->entity == out[k]) {
                const Entity child = world.EntityAt(parents->EntityAt(i));
                if (child.IsValid() && std::find(out.begin(), out.end(), child) == out.end()) { out.push_back(child); }
            }
        }
    }
    return out;
}

} // namespace macro::scene
