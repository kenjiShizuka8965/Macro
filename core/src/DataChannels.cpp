#include "macro/core/DataChannels.hpp"

namespace macro {

std::span<float> DataChannels::Define(std::string_view name, std::size_t size) {
    auto it = m_channels.find(name);
    if (it == m_channels.end()) { it = m_channels.emplace(std::string(name), std::vector<float>{}).first; }
    if (it->second.size() < size) { it->second.resize(size, 0.0f); } // only grows: other writers keep their data
    return it->second;
}

std::span<float> DataChannels::Get(std::string_view name) noexcept {
    auto it = m_channels.find(name);
    return it == m_channels.end() ? std::span<float>{} : std::span<float>(it->second);
}

std::span<const float> DataChannels::Get(std::string_view name) const noexcept {
    auto it = m_channels.find(name);
    return it == m_channels.end() ? std::span<const float>{} : std::span<const float>(it->second);
}

bool DataChannels::Has(std::string_view name) const noexcept { return m_channels.find(name) != m_channels.end(); }

void DataChannels::Remove(std::string_view name) {
    if (auto it = m_channels.find(name); it != m_channels.end()) { m_channels.erase(it); }
}

std::vector<std::string> DataChannels::Names() const {
    std::vector<std::string> out;
    for (const auto& [k, v] : m_channels) { out.push_back(k); }
    return out;
}

} // namespace macro
