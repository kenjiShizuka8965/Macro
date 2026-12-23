#include "macro/net/AvatarSync.hpp"
#include "macro/net/Datagram.hpp"

#include <cmath>
#include <limits>

namespace macro::net {

OscBus::OscBus() = default;
OscBus::~OscBus() = default;

bool OscBus::Open(std::uint16_t inPort, std::string_view out) {
    auto address = std::make_unique<NetAddress>();
    if (!NetAddress::Parse(out, *address)) { return false; }
    auto socket = CreateUdpSocket();
    if (!socket || !socket->Bind(inPort)) { return false; }
    m_socket = std::move(socket), m_out = std::move(address);
    return true;
}

std::uint16_t OscBus::LocalPort() const { return m_socket ? m_socket->LocalPort() : 0; }

void OscBus::Poll(AvatarParameters* params) {
    if (!m_socket) { return; }
    static constexpr std::string_view kPrefix = "/avatar/parameters/";
    std::vector<Datagram> in;
    std::vector<OscMessage> messages;
    m_socket->Receive(in);
    for (const Datagram& d : in) {
        messages.clear();
        if (!DecodeOsc(d.bytes, messages)) { continue; }
        for (const OscMessage& m : messages) {
            if (params && m.address.size() > kPrefix.size() && m.address.compare(0, kPrefix.size(), kPrefix) == 0 && !m.args.empty()) {
                const OscMessage::Arg& a = m.args[0];
                const float v = std::holds_alternative<float>(a) ? std::get<float>(a) : std::holds_alternative<std::int32_t>(a) ? float(std::get<std::int32_t>(a))
                              : std::holds_alternative<bool>(a) ? (std::get<bool>(a) ? 1.0f : 0.0f) : std::numeric_limits<float>::quiet_NaN();
                if (!std::isnan(v)) { params->Set(std::string_view(m.address).substr(kPrefix.size()), v); }
            }
            if (onMessage) { onMessage(m); }
        }
    }
}

void OscBus::Send(const OscMessage& m) {
    if (m_socket && m_out) { m_socket->SendTo(*m_out, EncodeOsc(m)); }
}

void OscBus::Publish(const AvatarParameters& params) {
    const auto& all = params.All();
    m_sent.resize(all.size(), std::numeric_limits<float>::quiet_NaN());
    for (std::size_t i = 0; i < all.size(); ++i) {
        const AvatarParam& p = all[i];
        if (m_sent[i] == p.value) { continue; }
        m_sent[i] = p.value;
        OscMessage m{"/avatar/parameters/" + p.name, {}};
        if (p.type == AvatarParam::Type::Bool) { m.args.emplace_back(p.value != 0); }
        else if (p.type == AvatarParam::Type::Int) { m.args.emplace_back(std::int32_t(p.value)); }
        else { m.args.emplace_back(p.value); }
        Send(m);
    }
}

} // namespace macro::net
