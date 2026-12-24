// TLS backend: SChannel (Windows' own TLS, secur32 + crypt32), client side. Tokens and records go through memory
// buffers, like the other backends. Without extra certificates Windows checks the server itself (automatic
// validation against the system store, with the host name). With extraCaPem the check is ours: the chain is built
// with those certificates as an extra store, an otherwise-untrusted root is accepted only if it is one of them, and
// the SSL policy checks the host name.
#include "Tls.hpp"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#include <windows.h>
#include <sspi.h>
#include <schannel.h>
#include <wincrypt.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef SECURITY_FLAG_IGNORE_UNKNOWN_CA
#define SECURITY_FLAG_IGNORE_UNKNOWN_CA 0x00000100 // (wininet.h)
#endif

namespace macro::net::tls {
namespace {

std::wstring Wide(std::string_view s) {
    std::wstring w(std::size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    if (!w.empty()) { MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size())); }
    return w;
}

std::vector<std::vector<BYTE>> PemCertificates(std::string_view pem) {
    std::vector<std::vector<BYTE>> out;
    const std::string_view begin = "-----BEGIN CERTIFICATE-----", end = "-----END CERTIFICATE-----";
    for (std::size_t at = 0; (at = pem.find(begin, at)) != std::string_view::npos;) {
        const std::size_t from = at + begin.size(), to = pem.find(end, from);
        if (to == std::string_view::npos) { break; }
        std::vector<BYTE> der;
        std::uint32_t acc = 0;
        int bits = 0;
        for (char c : pem.substr(from, to - from)) {
            const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
            if (v < 0) { continue; }
            acc = acc << 6 | std::uint32_t(v), bits += 6;
            if (bits >= 8) { bits -= 8, der.push_back(BYTE(acc >> bits)); }
        }
        out.push_back(std::move(der));
        at = to;
    }
    return out;
}

std::string Status(const char* what, SECURITY_STATUS s) {
    char hex[16];
    std::snprintf(hex, sizeof hex, "0x%08lx", static_cast<unsigned long>(s));
    return std::string(what) + " failed (" + hex + ")";
}

class SchannelSession final : public Session {
public:
    ~SchannelSession() override {
        if (m_haveContext) { DeleteSecurityContext(&m_context); }
        if (m_haveCred) { FreeCredentialsHandle(&m_cred); }
    }
    bool Init(const Options& o, std::string& error) {
        m_host = std::string(o.host), m_hostW = Wide(o.host), m_extra = PemCertificates(o.extraCaPem);
        SCHANNEL_CRED cred{};
        cred.dwVersion = SCHANNEL_CRED_VERSION;
        cred.dwFlags = SCH_USE_STRONG_CRYPTO | SCH_CRED_NO_DEFAULT_CREDS | (m_extra.empty() ? SCH_CRED_AUTO_CRED_VALIDATION : SCH_CRED_MANUAL_CRED_VALIDATION);
        TimeStamp expiry;
        const SECURITY_STATUS s = AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &cred, nullptr, nullptr, &m_cred, &expiry);
        if (s != SEC_E_OK) { error = Status("AcquireCredentialsHandle", s); return false; }
        m_haveCred = true;
        return true;
    }
    Progress Handshake() override {
        if (m_done) { return Progress::Done; }
        if (m_failed) { return Progress::Failed; }
        for (;;) {
            SecBuffer inBuf[2] = {{ULONG(m_in.size()), SECBUFFER_TOKEN, m_in.data()}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBuf};
            SecBuffer outBuf[1] = {{0, SECBUFFER_TOKEN, nullptr}};
            SecBufferDesc outDesc{SECBUFFER_VERSION, 1, outBuf};
            const ULONG want = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;
            ULONG attrs = 0;
            TimeStamp expiry;
            if (m_haveContext && m_in.empty()) { return Progress::Working; } // (waiting for the server)
            const SECURITY_STATUS s = InitializeSecurityContextW(&m_cred, m_haveContext ? &m_context : nullptr, m_hostW.data(), want, 0, 0,
                                                                 m_haveContext ? &inDesc : nullptr, 0, &m_context, &outDesc, &attrs, &expiry);
            m_haveContext = true;
            if (outBuf[0].pvBuffer) {
                if (outBuf[0].cbBuffer) { m_out.append(static_cast<const char*>(outBuf[0].pvBuffer), outBuf[0].cbBuffer); }
                FreeContextBuffer(outBuf[0].pvBuffer);
            }
            if (s == SEC_E_INCOMPLETE_MESSAGE) { return Progress::Working; }
            // what the token did not use stays for the next call
            if (inBuf[1].BufferType == SECBUFFER_EXTRA && inBuf[1].cbBuffer > 0) { m_in.erase(0, m_in.size() - inBuf[1].cbBuffer); }
            else if (s != SEC_E_INCOMPLETE_MESSAGE) { m_in.clear(); }
            if (s == SEC_I_CONTINUE_NEEDED) { if (m_in.empty()) { return Progress::Working; } continue; }
            if (s == SEC_E_OK) {
                if (!m_extra.empty() && !CheckServer()) { m_failed = true; return Progress::Failed; }
                QueryContextAttributesW(&m_context, SECPKG_ATTR_STREAM_SIZES, &m_sizes);
                m_done = true;
                return Progress::Done;
            }
            m_error = s == SEC_E_UNTRUSTED_ROOT || s == SEC_E_CERT_UNKNOWN || s == SEC_E_WRONG_PRINCIPAL || s == SEC_E_CERT_EXPIRED
                          ? Status("certificate check", s) : Status("handshake", s);
            m_failed = true;
            return Progress::Failed;
        }
    }
    void PutCipher(std::span<const std::byte> bytes) override { m_in.append(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
    void TakeCipher(std::string& out) override { out += m_out, m_out.clear(); }
    bool Write(std::span<const std::byte> plain) override {
        std::size_t at = 0;
        std::vector<char> record;
        while (at < plain.size()) {
            const std::size_t n = std::min<std::size_t>(plain.size() - at, m_sizes.cbMaximumMessage ? m_sizes.cbMaximumMessage : 16384);
            record.assign(m_sizes.cbHeader + n + m_sizes.cbTrailer, 0);
            std::memcpy(record.data() + m_sizes.cbHeader, plain.data() + at, n);
            SecBuffer b[4] = {{m_sizes.cbHeader, SECBUFFER_STREAM_HEADER, record.data()},
                              {ULONG(n), SECBUFFER_DATA, record.data() + m_sizes.cbHeader},
                              {m_sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, record.data() + m_sizes.cbHeader + n},
                              {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc d{SECBUFFER_VERSION, 4, b};
            const SECURITY_STATUS s = EncryptMessage(&m_context, 0, &d, 0);
            if (s != SEC_E_OK) { m_error = Status("EncryptMessage", s); return false; }
            m_out.append(record.data(), b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer);
            at += n;
        }
        return true;
    }
    bool Read(std::string& out) override {
        while (!m_in.empty()) {
            SecBuffer b[4] = {{ULONG(m_in.size()), SECBUFFER_DATA, m_in.data()}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc d{SECBUFFER_VERSION, 4, b};
            const SECURITY_STATUS s = DecryptMessage(&m_context, &d, 0, nullptr);
            if (s == SEC_E_INCOMPLETE_MESSAGE) { return true; }
            if (s == SEC_I_CONTEXT_EXPIRED) { return false; } // (close_notify)
            if (s != SEC_E_OK && s != SEC_I_RENEGOTIATE) { m_error = Status("DecryptMessage", s); return false; }
            std::string extra;
            for (const SecBuffer& x : b) {
                if (x.BufferType == SECBUFFER_DATA && x.cbBuffer) { out.append(static_cast<const char*>(x.pvBuffer), x.cbBuffer); }
                if (x.BufferType == SECBUFFER_EXTRA && x.cbBuffer) { extra.assign(static_cast<const char*>(x.pvBuffer), x.cbBuffer); }
            }
            m_in = std::move(extra);
            if (s == SEC_I_RENEGOTIATE) { // TLS 1.3 post-handshake messages (tickets, key updates): back through the handshake call
                m_done = false;
                if (Handshake() == Progress::Failed) { return false; }
                m_done = true;
            }
        }
        return true;
    }
    std::string Error() const override { return m_error; }
private:
    bool CheckServer() {
        PCCERT_CONTEXT server = nullptr;
        if (QueryContextAttributesW(&m_context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &server) != SEC_E_OK || !server) { m_error = "certificate: none from the server"; return false; }
        HCERTSTORE extra = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
        for (const auto& der : m_extra) { CertAddEncodedCertificateToStore(extra, X509_ASN_ENCODING, der.data(), DWORD(der.size()), CERT_STORE_ADD_ALWAYS, nullptr); }
        CERT_CHAIN_PARA para{};
        para.cbSize = sizeof para;
        PCCERT_CHAIN_CONTEXT chain = nullptr;
        bool ok = CertGetCertificateChain(nullptr, server, nullptr, extra, &para, 0, nullptr, &chain) && chain;
        DWORD ignore = 0;
        if (ok && chain->cChain > 0 && chain->rgpChain[0]->cElement > 0) {
            const CERT_SIMPLE_CHAIN* simple = chain->rgpChain[0];
            const PCCERT_CONTEXT root = simple->rgpElement[simple->cElement - 1]->pCertContext;
            for (const auto& der : m_extra) { // an untrusted root is fine when it is one we were told to trust
                if (root->cbCertEncoded == der.size() && std::memcmp(root->pbCertEncoded, der.data(), der.size()) == 0) { ignore = SECURITY_FLAG_IGNORE_UNKNOWN_CA; }
            }
        }
        if (ok) {
            SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl{};
            ssl.cbSize = sizeof ssl, ssl.dwAuthType = AUTHTYPE_SERVER, ssl.fdwChecks = ignore, ssl.pwszServerName = m_hostW.data();
            CERT_CHAIN_POLICY_PARA policy{};
            policy.cbSize = sizeof policy, policy.pvExtraPolicyPara = &ssl;
            CERT_CHAIN_POLICY_STATUS status{};
            status.cbSize = sizeof status;
            ok = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status) && status.dwError == 0;
            if (!ok) { m_error = Status("certificate check", SECURITY_STATUS(status.dwError)); }
        } else {
            m_error = "certificate: no chain";
        }
        if (chain) { CertFreeCertificateChain(chain); }
        CertCloseStore(extra, 0);
        CertFreeCertificateContext(server);
        return ok;
    }
    CredHandle m_cred{};
    CtxtHandle m_context{};
    bool m_haveCred = false, m_haveContext = false, m_done = false, m_failed = false;
    SecPkgContext_StreamSizes m_sizes{};
    std::string m_host, m_in, m_out, m_error;
    std::wstring m_hostW;
    std::vector<std::vector<BYTE>> m_extra;
};
} // namespace

std::unique_ptr<Session> Create(const Options& options, std::string& error) {
    if (options.server) { error = "TLS server sessions are not available on Windows yet (SChannel needs a certificate store identity)"; return nullptr; }
    auto s = std::make_unique<SchannelSession>();
    if (!s->Init(options, error)) { return nullptr; }
    return s;
}
std::string Library() { return "SChannel"; }
bool ServerSupported() { return false; }

} // namespace macro::net::tls
#endif
