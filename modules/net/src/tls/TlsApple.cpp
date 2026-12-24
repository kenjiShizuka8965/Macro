// TLS backend: Apple's Secure Transport (Security.framework), client side, TLS 1.2. Our own read / write callbacks
// carry the ciphertext through memory, like the OpenSSL backend. The server's certificate is checked by us at
// "server auth completed": the system's trust (SecTrustEvaluateWithError) with an SSL policy for the host name, plus
// any extra PEM certificates as anchors next to the system's.
// The few declarations come from the SDK's documented C API, written out here so this file also compiles where the
// macOS SDK headers are missing (cross builds); the framework is linked by build.zig on macOS.
// (Secure Transport is deprecated in favour of Network.framework, which owns the socket; it still ships and does
// TLS 1.2, which every server we talk to accepts. Moving to Network.framework is on the TODO list.)
#include "Tls.hpp"
#if defined(__APPLE__)
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
using OSStatus = std::int32_t;
using Boolean = unsigned char;
using CFIndex = long;
using CFTypeRef = const void*;
using CFAllocatorRef = const void*;
using CFDataRef = const void*;
using CFArrayRef = const void*;
using CFStringRef = const void*;
using CFErrorRef = void*;
using SSLContextRef = void*;
using SecTrustRef = void*;
using SecCertificateRef = void*;
using SecPolicyRef = void*;
using SSLReadFunc = OSStatus (*)(const void* connection, void* data, std::size_t* length);
using SSLWriteFunc = OSStatus (*)(const void* connection, const void* data, std::size_t* length);
struct CFArrayCallBacks;
extern const CFArrayCallBacks kCFTypeArrayCallBacks;
SSLContextRef SSLCreateContext(CFAllocatorRef, int side, int type);
OSStatus SSLSetIOFuncs(SSLContextRef, SSLReadFunc, SSLWriteFunc);
OSStatus SSLSetConnection(SSLContextRef, const void*);
OSStatus SSLSetPeerDomainName(SSLContextRef, const char*, std::size_t);
OSStatus SSLSetSessionOption(SSLContextRef, int option, Boolean value);
OSStatus SSLSetProtocolVersionMin(SSLContextRef, int version);
OSStatus SSLHandshake(SSLContextRef);
OSStatus SSLCopyPeerTrust(SSLContextRef, SecTrustRef*);
OSStatus SSLWrite(SSLContextRef, const void*, std::size_t, std::size_t*);
OSStatus SSLRead(SSLContextRef, void*, std::size_t, std::size_t*);
OSStatus SSLClose(SSLContextRef);
void CFRelease(CFTypeRef);
CFDataRef CFDataCreate(CFAllocatorRef, const std::uint8_t*, CFIndex);
CFArrayRef CFArrayCreate(CFAllocatorRef, const void** values, CFIndex count, const CFArrayCallBacks*);
CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char*, std::uint32_t encoding);
Boolean CFStringGetCString(CFStringRef, char*, CFIndex, std::uint32_t encoding);
CFStringRef CFErrorCopyDescription(CFErrorRef);
SecCertificateRef SecCertificateCreateWithData(CFAllocatorRef, CFDataRef);
SecPolicyRef SecPolicyCreateSSL(Boolean server, CFStringRef hostname);
OSStatus SecTrustSetPolicies(SecTrustRef, CFTypeRef);
OSStatus SecTrustSetAnchorCertificates(SecTrustRef, CFArrayRef);
OSStatus SecTrustSetAnchorCertificatesOnly(SecTrustRef, Boolean);
bool SecTrustEvaluateWithError(SecTrustRef, CFErrorRef*);
}

namespace macro::net::tls {
namespace {
constexpr int kClientSide = 1, kStreamType = 0, kBreakOnServerAuth = 0, kTls12 = 8;
constexpr OSStatus kWouldBlock = -9803, kClosedGraceful = -9805, kClosedNoNotify = -9816, kServerAuthCompleted = -9841;
constexpr std::uint32_t kUtf8 = 0x08000100;

/// The DER certificates of a PEM text.
std::vector<std::vector<std::uint8_t>> PemCertificates(std::string_view pem) {
    std::vector<std::vector<std::uint8_t>> out;
    const std::string_view begin = "-----BEGIN CERTIFICATE-----", end = "-----END CERTIFICATE-----";
    for (std::size_t at = 0; (at = pem.find(begin, at)) != std::string_view::npos;) {
        const std::size_t from = at + begin.size(), to = pem.find(end, from);
        if (to == std::string_view::npos) { break; }
        std::vector<std::uint8_t> der;
        std::uint32_t acc = 0;
        int bits = 0;
        for (char c : pem.substr(from, to - from)) {
            int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
            if (v < 0) { continue; }
            acc = acc << 6 | std::uint32_t(v), bits += 6;
            if (bits >= 8) { bits -= 8, der.push_back(std::uint8_t(acc >> bits)); }
        }
        out.push_back(std::move(der));
        at = to;
    }
    return out;
}

std::string Describe(CFErrorRef e) {
    if (!e) { return "certificate not trusted"; }
    std::string text = "certificate not trusted";
    if (CFStringRef d = CFErrorCopyDescription(e)) {
        char buffer[512];
        if (CFStringGetCString(d, buffer, sizeof buffer, kUtf8)) { text = buffer; }
        CFRelease(d);
    }
    CFRelease(e);
    return text;
}

class AppleSession final : public Session {
public:
    ~AppleSession() override { if (m_ctx) { SSLClose(m_ctx), CFRelease(m_ctx); } }
    bool Init(const Options& o, std::string& error) {
        m_host = std::string(o.host), m_extra = PemCertificates(o.extraCaPem);
        m_ctx = SSLCreateContext(nullptr, kClientSide, kStreamType);
        if (!m_ctx) { error = "SSLCreateContext failed"; return false; }
        SSLSetIOFuncs(m_ctx, &AppleSession::ReadFn, &AppleSession::WriteFn);
        SSLSetConnection(m_ctx, this);
        SSLSetPeerDomainName(m_ctx, m_host.data(), m_host.size());
        SSLSetProtocolVersionMin(m_ctx, kTls12);
        SSLSetSessionOption(m_ctx, kBreakOnServerAuth, 1); // (we check the certificate ourselves, with the extra anchors)
        return true;
    }
    Progress Handshake() override {
        if (m_done) { return Progress::Done; }
        for (;;) {
            const OSStatus s = SSLHandshake(m_ctx);
            if (s == 0) { m_done = true; return Progress::Done; }
            if (s == kWouldBlock) { return Progress::Working; }
            if (s == kServerAuthCompleted) { if (!CheckServer()) { return Progress::Failed; } continue; }
            m_error = "handshake failed (Secure Transport " + std::to_string(s) + ")";
            return Progress::Failed;
        }
    }
    void PutCipher(std::span<const std::byte> bytes) override { m_in.append(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
    void TakeCipher(std::string& out) override { out += m_out, m_out.clear(); }
    bool Write(std::span<const std::byte> plain) override {
        std::size_t at = 0;
        while (at < plain.size()) {
            std::size_t done = 0;
            const OSStatus s = SSLWrite(m_ctx, plain.data() + at, plain.size() - at, &done);
            at += done;
            if (s != 0 && s != kWouldBlock) { m_error = "write failed (" + std::to_string(s) + ")"; return false; }
            if (done == 0 && s == kWouldBlock) { break; } // (the write callback never blocks: should not happen)
        }
        return true;
    }
    bool Read(std::string& out) override {
        char buffer[16384];
        for (;;) {
            std::size_t got = 0;
            const OSStatus s = SSLRead(m_ctx, buffer, sizeof buffer, &got);
            out.append(buffer, got);
            if (s == 0) { continue; }
            if (s == kWouldBlock) { return true; }
            if (s != kClosedGraceful && s != kClosedNoNotify) { m_error = "read failed (" + std::to_string(s) + ")"; }
            return false;
        }
    }
    std::string Error() const override { return m_error; }
private:
    static OSStatus ReadFn(const void* connection, void* data, std::size_t* length) {
        auto* self = static_cast<AppleSession*>(const_cast<void*>(connection));
        const std::size_t n = std::min(*length, self->m_in.size());
        std::memcpy(data, self->m_in.data(), n);
        self->m_in.erase(0, n);
        const bool partial = n < *length;
        *length = n;
        return partial ? kWouldBlock : 0;
    }
    static OSStatus WriteFn(const void* connection, const void* data, std::size_t* length) {
        static_cast<AppleSession*>(const_cast<void*>(connection))->m_out.append(static_cast<const char*>(data), *length);
        return 0;
    }
    bool CheckServer() {
        SecTrustRef trust = nullptr;
        if (SSLCopyPeerTrust(m_ctx, &trust) != 0 || !trust) { m_error = "certificate: none from the server"; return false; }
        CFStringRef host = CFStringCreateWithCString(nullptr, m_host.c_str(), kUtf8);
        SecPolicyRef policy = SecPolicyCreateSSL(1, host);
        SecTrustSetPolicies(trust, policy);
        std::vector<SecCertificateRef> anchors;
        for (const auto& der : m_extra) {
            CFDataRef data = CFDataCreate(nullptr, der.data(), CFIndex(der.size()));
            if (SecCertificateRef c = SecCertificateCreateWithData(nullptr, data)) { anchors.push_back(c); }
            CFRelease(data);
        }
        if (!anchors.empty()) {
            CFArrayRef array = CFArrayCreate(nullptr, const_cast<const void**>(reinterpret_cast<void**>(anchors.data())), CFIndex(anchors.size()), &kCFTypeArrayCallBacks);
            SecTrustSetAnchorCertificates(trust, array);
            SecTrustSetAnchorCertificatesOnly(trust, 0); // (the system's roots stay trusted too)
            CFRelease(array);
        }
        CFErrorRef error = nullptr;
        const bool ok = SecTrustEvaluateWithError(trust, &error);
        if (!ok) { m_error = "certificate: " + Describe(error); }
        else if (error) { CFRelease(error); }
        for (SecCertificateRef c : anchors) { CFRelease(c); }
        CFRelease(policy), CFRelease(host), CFRelease(trust);
        return ok;
    }
    SSLContextRef m_ctx = nullptr;
    std::string m_host, m_in, m_out, m_error;
    std::vector<std::vector<std::uint8_t>> m_extra;
    bool m_done = false;
};
} // namespace

std::unique_ptr<Session> Create(const Options& options, std::string& error) {
    if (options.server) { error = "TLS server sessions are not available on macOS (Secure Transport needs a keychain identity)"; return nullptr; }
    auto s = std::make_unique<AppleSession>();
    if (!s->Init(options, error)) { return nullptr; }
    return s;
}
std::string Library() { return "Secure Transport (TLS 1.2)"; }
bool ServerSupported() { return false; }

} // namespace macro::net::tls
#endif
