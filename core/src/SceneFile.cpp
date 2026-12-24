#include "macro/core/SceneFile.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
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

std::string_view PrefabInstance::View() const noexcept { return {path.data(), strnlen(path.data(), path.size())}; }

namespace {
constexpr int kMaxPrefabDepth = 8;
thread_local int t_prefabDepth = 0; // (trivial type: fine on the web build)

const Entity kProbe = Entity::FromPacked(0xfffffffeFFFFFFFFull); // marks Entity fields an override did not touch

/// A component's JSON with entity references rewritten by `map` (the bytes are copied first).
Json ComponentJson(const reflect::TypeInfo& t, const void* data, std::vector<std::uint8_t>& scratch, const std::function<Entity(Entity)>& map) {
    scratch.assign(static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + t.size);
    ForEachEntityField(t, scratch.data(), map);
    return reflect::ToJson(t, scratch.data());
}

const void* ComponentOf(const World& world, const reflect::TypeInfo& t, Entity e) {
    const ComponentPool* pool = world.FindPool(t.id);
    return pool && world.IsAlive(e) ? pool->Get(e.index) : nullptr;
}

/// The fields of `now` that differ from `before` (both objects of one type); empty when they are the same.
Json DiffObject(const Json& now, const Json& before) {
    std::vector<Json::Member> changed;
    for (const Json::Member& m : now.Members()) {
        if (!before.Has(m.first) || before[m.first].Dump() != m.second.Dump()) { changed.emplace_back(m.first, m.second); }
    }
    return Json::MakeObject(std::move(changed));
}

struct InstanceDiff {
    bool ok = false;
    std::size_t prefabCount = 0;
    std::vector<Entity> byIndex;                    ///< the instance's entity for each prefab index (null: deleted)
    std::vector<std::vector<Json::Member>> changed; ///< per prefab index: component -> changed fields
    std::vector<std::vector<std::string>> removed;  ///< per prefab index: components the instance lacks
};

/// Compares an instance with a fresh load of its prefab. `sceneId` maps entities outside the instance to scene ids
/// (0 = not saved).
InstanceDiff Diff(const World& world, Entity root, const Options& options, const std::function<std::uint32_t(Entity)>& sceneId) {
    InstanceDiff d;
    const PrefabInstance* inst = world.Get<PrefabInstance>(root);
    if (!inst || !options.readPrefab) { return d; }
    const std::optional<std::string> text = options.readPrefab(inst->View());
    if (!text) { return d; }
    World prefab;
    LoadResult pr;
    if (!Load(prefab, *text, &pr, nullptr, &options)) { return d; }
    d.ok = true, d.prefabCount = pr.created.size();
    d.byIndex.assign(d.prefabCount, kNullEntity);
    d.changed.resize(d.prefabCount), d.removed.resize(d.prefabCount);
    for (const Entity e : Subtree(world, root)) {
        const PrefabMember* m = world.Get<PrefabMember>(e);
        if (m && m->root == root && m->index < d.prefabCount) { d.byIndex[m->index] = e; }
    }
    std::unordered_map<std::uint64_t, std::uint32_t> prefabIndex, instIndex;
    for (std::size_t k = 0; k < d.prefabCount; ++k) {
        prefabIndex[pr.created[k].Packed()] = std::uint32_t(k + 1);
        if (d.byIndex[k].IsValid()) { instIndex[d.byIndex[k].Packed()] = std::uint32_t(k + 1); }
    }
    const std::function<Entity(Entity)> mapPrefab = [&](Entity ref) {
        const auto it = prefabIndex.find(ref.Packed());
        return it == prefabIndex.end() ? kNullEntity : Entity{it->second, 0};
    };
    const std::function<Entity(Entity)> mapInst = [&](Entity ref) {
        if (const auto it = instIndex.find(ref.Packed()); it != instIndex.end()) { return Entity{it->second, 0}; }
        const std::uint32_t id = ref.IsValid() ? sceneId(ref) : 0;
        return id ? Entity{id, 1} : kNullEntity;
    };
    std::vector<std::uint8_t> a, b;
    for (std::size_t k = 0; k < d.prefabCount; ++k) {
        const Entity e = d.byIndex[k];
        if (!e.IsValid()) { continue; }
        for (const auto& t : reflect::Registry::Get().All()) {
            if (!t->component) { continue; }
            const void* mine = ComponentOf(world, *t, e);
            const void* theirs = ComponentOf(prefab, *t, pr.created[k]);
            if (!mine && !theirs) { continue; }
            if (!mine) { d.removed[k].emplace_back(t->name); continue; }
            const Json now = ComponentJson(*t, mine, a, mapInst);
            if (!theirs) { d.changed[k].emplace_back(std::string(t->name), now); continue; }
            Json diff = DiffObject(now, ComponentJson(*t, theirs, b, mapPrefab));
            if (diff.Size() > 0) { d.changed[k].emplace_back(std::string(t->name), std::move(diff)); }
        }
    }
    return d;
}
} // namespace

std::string Save(const World& world, const std::vector<Entity>* entities, const Options* options) {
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
            if (reflected || world.Has<PrefabMember>(e)) { list.push_back(e); }
        }
    }
    std::unordered_map<std::uint64_t, std::uint32_t> localId;
    for (std::size_t i = 0; i < list.size(); ++i) { localId[list[i].Packed()] = std::uint32_t(i + 1); }
    auto sceneId = [&](Entity e) -> std::uint32_t { const auto it = localId.find(e.Packed()); return it == localId.end() ? 0 : it->second; };
    // prefab instances whose root is saved: written as their prefab plus overrides (when the prefab can be read)
    std::unordered_map<std::uint64_t, InstanceDiff> diffs;
    std::vector<bool> asInstanceMember(list.size(), false);
    if (options && options->readPrefab) {
        for (std::size_t i = 0; i < list.size(); ++i) {
            const Entity e = list[i];
            if (!world.Has<PrefabInstance>(e)) { continue; }
            const PrefabMember* m = world.Get<PrefabMember>(e);
            if (!m || m->root != e) { continue; }
            InstanceDiff d = Diff(world, e, *options, sceneId);
            if (!d.ok) { continue; }
            for (const Entity x : d.byIndex) { if (const std::uint32_t id = sceneId(x)) { asInstanceMember[id - 1] = true; } }
            diffs.emplace(e.Packed(), std::move(d));
        }
    }
    std::vector<Json> items;
    std::vector<std::uint8_t> scratch;
    const std::function<Entity(Entity)> mapScene = [&](Entity ref) {
        const std::uint32_t id = sceneId(ref);
        return id ? Entity{id, 0} : kNullEntity; // (outside the saved set: dropped)
    };
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Entity e = list[i];
        if (const auto it = diffs.find(e.Packed()); it != diffs.end()) {
            const InstanceDiff& d = it->second;
            std::vector<Json> ids;
            std::vector<Json::Member> overrides, removed;
            std::vector<Json> deleted;
            for (std::size_t k = 0; k < d.prefabCount; ++k) {
                ids.push_back(Json::MakeNumber(double(sceneId(d.byIndex[k]))));
                if (!d.byIndex[k].IsValid()) { deleted.push_back(Json::MakeNumber(double(k + 1))); continue; }
                if (!d.changed[k].empty()) { overrides.emplace_back(std::to_string(k + 1), Json::MakeObject(d.changed[k])); }
                if (!d.removed[k].empty()) {
                    std::vector<Json> names;
                    for (const std::string& n : d.removed[k]) { names.push_back(Json::MakeString(n)); }
                    removed.emplace_back(std::to_string(k + 1), Json::MakeArray(std::move(names)));
                }
            }
            std::vector<Json::Member> item{{"id", Json::MakeNumber(double(i + 1))},
                                           {"prefab", Json::MakeString(std::string(world.Get<PrefabInstance>(e)->View()))},
                                           {"ids", Json::MakeArray(std::move(ids))}};
            if (!overrides.empty()) { item.emplace_back("overrides", Json::MakeObject(std::move(overrides))); }
            if (!removed.empty()) { item.emplace_back("removed", Json::MakeObject(std::move(removed))); }
            if (!deleted.empty()) { item.emplace_back("deleted", Json::MakeArray(std::move(deleted))); }
            items.push_back(Json::MakeObject(std::move(item)));
            continue;
        }
        if (asInstanceMember[i]) { continue; } // written by its instance entry
        std::vector<Json::Member> comps;
        for (const auto& t : types) {
            if (!t->component) { continue; }
            const void* data = ComponentOf(world, *t, e);
            if (!data) { continue; }
            comps.emplace_back(std::string(t->name), ComponentJson(*t, data, scratch, mapScene));
        }
        items.push_back(Json::MakeObject({{"id", Json::MakeNumber(double(i + 1))}, {"components", Json::MakeObject(std::move(comps))}}));
    }
    return Json::MakeObject({{"format", Json::MakeString("macro-scene")}, {"version", Json::MakeNumber(1)}, {"entities", Json::MakeArray(std::move(items))}}).Dump();
}

namespace {
/// Loads a prefab's entities and links them as one instance (root = the first). Empty on failure.
std::vector<Entity> LoadInstance(World& world, std::string_view path, const Options& options, std::string* error, std::vector<std::string>* warnings) {
    auto fail = [&](std::string why) { if (error) { *error = std::move(why); } return std::vector<Entity>{}; };
    if (!options.readPrefab) { return fail("no prefab reader"); }
    if (t_prefabDepth >= kMaxPrefabDepth) { return fail("prefabs nested too deep (a prefab containing itself?)"); }
    const std::optional<std::string> text = options.readPrefab(path);
    if (!text) { return fail("cannot read prefab " + std::string(path)); }
    LoadResult r;
    std::string why;
    ++t_prefabDepth;
    const bool ok = Load(world, *text, &r, &why, &options);
    --t_prefabDepth;
    if (!ok) { return fail(std::string(path) + ": " + why); }
    if (r.created.empty()) { return fail(std::string(path) + ": no entities"); }
    if (warnings) { warnings->insert(warnings->end(), r.warnings.begin(), r.warnings.end()); }
    for (std::size_t k = 0; k < r.created.size(); ++k) { // nested instances flatten into this one
        if (k > 0) { world.Remove<PrefabInstance>(r.created[k]); }
        world.Add(r.created[k], PrefabMember{r.created[0], std::uint32_t(k)});
    }
    PrefabInstance inst;
    std::memcpy(inst.path.data(), path.data(), std::min(path.size(), inst.path.size() - 1));
    world.Add(r.created[0], inst);
    return r.created;
}
} // namespace

bool Load(World& world, std::string_view text, LoadResult* result, std::string* error, const Options* options) {
    auto fail = [&](std::string why) { if (error) { *error = std::move(why); } return false; };
    std::string parseError;
    const Json doc = Json::Parse(text, &parseError);
    if (!doc.IsObject()) { return fail(parseError.empty() ? "not a scene file" : parseError); }
    if (doc["format"].String("") != "macro-scene") { return fail("not a macro-scene file"); }
    if (doc["version"].Int(0) > 1) { return fail("made by a newer version of the engine"); }
    const Json& ents = doc["entities"];
    // create every entity first (references may point forwards); instance entries load their prefab here
    std::unordered_map<std::uint32_t, Entity> byId;
    std::vector<Entity> created;
    std::vector<std::vector<Entity>> instances(ents.Size());
    std::vector<Entity> itemEntity(ents.Size());
    std::vector<std::string> warnings;
    for (std::size_t i = 0; i < ents.Size(); ++i) {
        const Json& item = ents[i];
        const int id = item["id"].Int(0);
        Entity e;
        if (item.Has("prefab")) {
            std::string why;
            const Options none;
            instances[i] = LoadInstance(world, item["prefab"].String(""), options ? *options : none, &why, &warnings);
            if (instances[i].empty()) { warnings.push_back(why); e = world.Create(); } // (keeps references working)
            else {
                e = instances[i][0];
                const Json& ids = item["ids"];
                for (std::size_t k = 0; k < instances[i].size() && k < ids.Size(); ++k) {
                    if (ids[k].Int(0) > 0) { byId[std::uint32_t(ids[k].Int(0))] = instances[i][k]; }
                }
                for (std::size_t k = 1; k < instances[i].size(); ++k) { created.push_back(instances[i][k]); }
            }
        } else {
            e = world.Create();
        }
        created.insert(created.end() - std::ptrdiff_t(instances[i].empty() ? 0 : instances[i].size() - 1), e);
        itemEntity[i] = e;
        if (id > 0) { byId[std::uint32_t(id)] = e; }
    }
    std::vector<std::uint8_t> scratch;
    auto componentType = [&](const std::string& name) -> const reflect::TypeInfo* {
        const reflect::TypeInfo* t = reflect::Registry::Get().Find(name);
        if (!t || !t->component) {
            const std::string w = "unknown component \"" + name + "\" skipped";
            if (std::find(warnings.begin(), warnings.end(), w) == warnings.end()) { warnings.push_back(w); }
            return nullptr;
        }
        return t;
    };
    std::vector<Entity> toDelete;
    for (std::size_t i = 0; i < ents.Size(); ++i) {
        const Json& item = ents[i];
        if (item.Has("prefab")) {
            const std::vector<Entity>& members = instances[i];
            auto member = [&](const std::string& key) -> Entity {
                const long k = std::strtol(key.c_str(), nullptr, 10);
                return k >= 1 && std::size_t(k) <= members.size() ? members[std::size_t(k - 1)] : kNullEntity;
            };
            for (const Json::Member& o : item["overrides"].Members()) {
                const Entity e = member(o.first);
                if (!e.IsValid()) { continue; }
                for (const Json::Member& m : o.second.Members()) {
                    const reflect::TypeInfo* t = componentType(m.first);
                    if (!t) { continue; }
                    const void* have = ComponentOf(world, *t, e);
                    const auto* from = static_cast<const std::uint8_t*>(have ? have : t->defaults);
                    scratch.assign(from, from + t->size);
                    std::vector<Entity> before; // entity fields the override leaves alone keep their (already live) value
                    ForEachEntityField(*t, scratch.data(), [&](Entity ref) { before.push_back(ref); return kProbe; });
                    reflect::FromJson(*t, m.second, scratch.data());
                    std::size_t n = 0;
                    ForEachEntityField(*t, scratch.data(), [&](Entity ref) {
                        const Entity old = before[n++];
                        if (ref == kProbe) { return old; }
                        if (ref.generation == 0) { return ref.index >= 1 && ref.index <= members.size() ? members[ref.index - 1] : kNullEntity; }
                        const auto it = ref.generation == 1 ? byId.find(ref.index) : byId.end();
                        return it == byId.end() ? kNullEntity : it->second;
                    });
                    std::memcpy(t->emplace(world, e), scratch.data(), t->size);
                }
            }
            for (const Json::Member& rm : item["removed"].Members()) {
                const Entity e = member(rm.first);
                for (const Json& name : rm.second.Items()) {
                    const reflect::TypeInfo* t = e.IsValid() ? reflect::Registry::Get().Find(name.String("")) : nullptr;
                    if (ComponentPool* pool = t ? world.FindPool(t->id) : nullptr) { pool->Remove(e.index); }
                }
            }
            for (const Json& k : item["deleted"].Items()) {
                const Entity e = member(std::to_string(k.Int(0)));
                if (e.IsValid()) { toDelete.push_back(e); }
            }
            continue;
        }
        const Entity e = itemEntity[i];
        for (const Json::Member& m : item["components"].Members()) {
            const reflect::TypeInfo* t = componentType(m.first);
            if (!t) { continue; }
            scratch.assign(static_cast<const std::uint8_t*>(t->defaults), static_cast<const std::uint8_t*>(t->defaults) + t->size);
            reflect::FromJson(*t, m.second, scratch.data());
            ForEachEntityField(*t, scratch.data(), [&](Entity ref) {
                const auto it = ref.generation == 0 ? byId.find(ref.index) : byId.end();
                return it == byId.end() ? kNullEntity : it->second;
            });
            void* dst = t->emplace(world, e);
            std::memcpy(dst, scratch.data(), t->size);
        }
    }
    for (const Entity e : toDelete) {
        world.Destroy(e);
        created.erase(std::remove(created.begin(), created.end(), e), created.end());
    }
    if (result) { result->created = std::move(created), result->warnings = std::move(warnings); }
    return true;
}

Entity Instantiate(World& world, std::string_view path, const Options& options, std::string* error, LoadResult* result) {
    std::vector<std::string> warnings;
    std::vector<Entity> made = LoadInstance(world, path, options, error, &warnings);
    if (result) { result->created = made, result->warnings = std::move(warnings); }
    return made.empty() ? kNullEntity : made[0];
}

std::vector<std::string> Overrides(const World& world, Entity root, const Options& options) {
    std::vector<std::string> out;
    const InstanceDiff d = Diff(world, root, options, [](Entity) { return 0u; });
    for (std::size_t k = 0; k < d.prefabCount; ++k) {
        const Entity e = d.byIndex[k];
        const macro::Name* n = e.IsValid() ? world.Get<macro::Name>(e) : nullptr;
        const std::string who = n ? std::string(n->View()) : "#" + std::to_string(k + 1);
        if (!e.IsValid()) { out.push_back(who + ": deleted"); continue; }
        for (const Json::Member& c : d.changed[k]) {
            std::string fields;
            for (const Json::Member& f : c.second.Members()) { fields += (fields.empty() ? "." : ", ") + f.first; }
            out.push_back(who + ": " + c.first + fields);
        }
        for (const std::string& r : d.removed[k]) { out.push_back(who + ": -" + r); }
    }
    return out;
}

void Unpack(World& world, Entity root) {
    for (const Entity e : Subtree(world, root)) {
        const PrefabMember* m = world.Get<PrefabMember>(e);
        if (m && m->root == root) { world.Remove<PrefabMember>(e); }
    }
    world.Remove<PrefabInstance>(root);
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
