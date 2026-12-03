#pragma once
// Service registry: modules publish their *interfaces* here; nobody links against a concrete module.
// A missing service simply returns nullptr (e.g. no IRenderer2D in a headless RL simulation), so
// game code must treat optional services as optional.
#include <unordered_map>
#include "macro/core/Hash.hpp"
#include "macro/core/Events.hpp"

namespace macro {

class ServiceRegistry {
public:
    template <typename Interface>
    void Provide(Interface* service, OwnerId owner = kEngineOwner) {
        m_services[TypeIdOf<Interface>()] = Entry{service, owner};
    }
    template <typename Interface>
    Interface* Get() const noexcept {
        auto it = m_services.find(TypeIdOf<Interface>());
        return it == m_services.end() ? nullptr : static_cast<Interface*>(it->second.ptr);
    }
    template <typename Interface>
    bool Has() const noexcept { return Get<Interface>() != nullptr; }
    template <typename Interface>
    void Revoke() { m_services.erase(TypeIdOf<Interface>()); }
    void RevokeOwner(OwnerId owner) {
        std::erase_if(m_services, [owner](const auto& kv) { return kv.second.owner == owner; });
    }

private:
    struct Entry { void* ptr = nullptr; OwnerId owner = kEngineOwner; };
    std::unordered_map<TypeId, Entry> m_services;
};

} // namespace macro
