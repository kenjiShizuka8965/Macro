// TLS backend: OpenSSL 3 (libssl.so.3), loaded at run time - nothing to link, nothing vendored. Memory BIOs carry
// the ciphertext, so OpenSSL never sees our sockets. Certificates are checked against the system store
// (SSL_CTX_set_default_verify_paths) plus any extra PEM the caller gives, and the host name must match (SSL_set1_host).
#include "Tls.hpp"
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__wasi__) && !defined(__EMSCRIPTEN__)
#include <algorithm>
#include <cstdint>
#include "macro/core/DynamicLibrary.hpp"

namespace macro::net::tls {
namespace {

struct Api {
    DynamicLibrary ssl, crypto;
    bool ok = false;
    std::string error, version;
    int (*OPENSSL_init_ssl)(std::uint64_t, const void*) = nullptr;
    const void* (*TLS_client_method)() = nullptr;
    const void* (*TLS_server_method)() = nullptr;
    void* (*SSL_CTX_new)(const void*) = nullptr;
    void (*SSL_CTX_free)(void*) = nullptr;
    int (*SSL_CTX_set_default_verify_paths)(void*) = nullptr;
    void (*SSL_CTX_set_verify)(void*, int, void*) = nullptr;
    long (*SSL_CTX_ctrl)(void*, int, long, void*) = nullptr;
    void* (*SSL_CTX_get_cert_store)(const void*) = nullptr;
    int (*SSL_CTX_use_certificate)(void*, void*) = nullptr;
    int (*SSL_CTX_use_PrivateKey)(void*, void*) = nullptr;
    void* (*SSL_new)(void*) = nullptr;
    void (*SSL_free)(void*) = nullptr;
    void (*SSL_set_bio)(void*, void*, void*) = nullptr;
    void (*SSL_set_connect_state)(void*) = nullptr;
    void (*SSL_set_accept_state)(void*) = nullptr;
    long (*SSL_ctrl)(void*, int, long, void*) = nullptr;
    int (*SSL_set1_host)(void*, const char*) = nullptr;
    int (*SSL_do_handshake)(void*) = nullptr;
    int (*SSL_get_error)(const void*, int) = nullptr;
    int (*SSL_read)(void*, void*, int) = nullptr;
    int (*SSL_write)(void*, const void*, int) = nullptr;
    long (*SSL_get_verify_result)(const void*) = nullptr;
    const void* (*BIO_s_mem)() = nullptr;
    void* (*BIO_new)(const void*) = nullptr;
    void* (*BIO_new_mem_buf)(const void*, int) = nullptr;
    int (*BIO_free)(void*) = nullptr;
    int (*BIO_write)(void*, const void*, int) = nullptr;
    int (*BIO_read)(void*, void*, int) = nullptr;
    std::size_t (*BIO_ctrl_pending)(void*) = nullptr;
    void* (*PEM_read_bio_X509)(void*, void*, void*, void*) = nullptr;
    void* (*PEM_read_bio_PrivateKey)(void*, void*, void*, void*) = nullptr;
    int (*X509_STORE_add_cert)(void*, void*) = nullptr;
    void (*X509_free)(void*) = nullptr;
    void (*EVP_PKEY_free)(void*) = nullptr;
    const char* (*X509_verify_cert_error_string)(long) = nullptr;
    unsigned long (*ERR_get_error)() = nullptr;
    void (*ERR_error_string_n)(unsigned long, char*, std::size_t) = nullptr;
    const char* (*OpenSSL_version)(int) = nullptr;

    template <typename F> bool Get(F& f, const char* name) {
        void* p = ssl.Symbol(name);
        if (!p && crypto.IsOpen()) { p = crypto.Symbol(name); }
        f = reinterpret_cast<F>(p);
        if (!p && error.empty()) { error = std::string("OpenSSL has no ") + name; }
        return p != nullptr;
    }

    Api() {
        for (const char* name : {"libssl.so.3", "libssl.so"}) { if (ssl.Open(name)) { break; } }
        if (!ssl.IsOpen()) { error = "no OpenSSL 3 (libssl.so.3) on this system"; return; }
        for (const char* name : {"libcrypto.so.3", "libcrypto.so"}) { if (crypto.Open(name)) { break; } }
        bool all = true;
        all &= Get(OPENSSL_init_ssl, "OPENSSL_init_ssl"), all &= Get(TLS_client_method, "TLS_client_method");
        all &= Get(TLS_server_method, "TLS_server_method"), all &= Get(SSL_CTX_new, "SSL_CTX_new"), all &= Get(SSL_CTX_free, "SSL_CTX_free");
        all &= Get(SSL_CTX_set_default_verify_paths, "SSL_CTX_set_default_verify_paths"), all &= Get(SSL_CTX_set_verify, "SSL_CTX_set_verify");
        all &= Get(SSL_CTX_ctrl, "SSL_CTX_ctrl"), all &= Get(SSL_CTX_get_cert_store, "SSL_CTX_get_cert_store");
        all &= Get(SSL_CTX_use_certificate, "SSL_CTX_use_certificate"), all &= Get(SSL_CTX_use_PrivateKey, "SSL_CTX_use_PrivateKey");
        all &= Get(SSL_new, "SSL_new"), all &= Get(SSL_free, "SSL_free"), all &= Get(SSL_set_bio, "SSL_set_bio");
        all &= Get(SSL_set_connect_state, "SSL_set_connect_state"), all &= Get(SSL_set_accept_state, "SSL_set_accept_state");
        all &= Get(SSL_ctrl, "SSL_ctrl"), all &= Get(SSL_set1_host, "SSL_set1_host"), all &= Get(SSL_do_handshake, "SSL_do_handshake");
        all &= Get(SSL_get_error, "SSL_get_error"), all &= Get(SSL_read, "SSL_read"), all &= Get(SSL_write, "SSL_write");
        all &= Get(SSL_get_verify_result, "SSL_get_verify_result"), all &= Get(BIO_s_mem, "BIO_s_mem"), all &= Get(BIO_new, "BIO_new");
        all &= Get(BIO_new_mem_buf, "BIO_new_mem_buf"), all &= Get(BIO_free, "BIO_free"), all &= Get(BIO_write, "BIO_write");
        all &= Get(BIO_read, "BIO_read"), all &= Get(BIO_ctrl_pending, "BIO_ctrl_pending"), all &= Get(PEM_read_bio_X509, "PEM_read_bio_X509");
        all &= Get(PEM_read_bio_PrivateKey, "PEM_read_bio_PrivateKey"), all &= Get(X509_STORE_add_cert, "X509_STORE_add_cert");
        all &= Get(X509_free, "X509_free"), all &= Get(EVP_PKEY_free, "EVP_PKEY_free");
        all &= Get(X509_verify_cert_error_string, "X509_verify_cert_error_string"), all &= Get(ERR_get_error, "ERR_get_error");
        all &= Get(ERR_error_string_n, "ERR_error_string_n"), all &= Get(OpenSSL_version, "OpenSSL_version");
        if (!all) { return; }
        OPENSSL_init_ssl(0, nullptr);
        version = OpenSSL_version(0);
        ok = true;
    }
};

Api& OpenSsl() {
    static Api api; // (thread-safe static init; loaded on the first TLS connection)
    return api;
}

constexpr int kVerifyPeer = 1, kWantRead = 2, kWantWrite = 3, kZeroReturn = 6;
constexpr int kCtrlSetMinProto = 123, kCtrlSetHostName = 55, kTls12 = 0x0303;

class OpenSslSession final : public Session {
public:
    OpenSslSession(Api& api) : a(api) {}
    ~OpenSslSession() override {
        if (m_ssl) { a.SSL_free(m_ssl); } // (frees both BIOs too)
        if (m_ctx) { a.SSL_CTX_free(m_ctx); }
    }
    bool Init(const Options& o, std::string& error) {
        m_ctx = a.SSL_CTX_new(o.server ? a.TLS_server_method() : a.TLS_client_method());
        if (!m_ctx) { error = LastError("SSL_CTX_new"); return false; }
        a.SSL_CTX_ctrl(m_ctx, kCtrlSetMinProto, kTls12, nullptr);
        if (o.server) {
            if (o.certPem.empty() || o.keyPem.empty()) { error = "server certificate / key: missing"; return false; }
            void* certBio = a.BIO_new_mem_buf(o.certPem.data(), int(o.certPem.size()));
            void* cert = certBio ? a.PEM_read_bio_X509(certBio, nullptr, nullptr, nullptr) : nullptr;
            if (certBio) { a.BIO_free(certBio); }
            void* keyBio = a.BIO_new_mem_buf(o.keyPem.data(), int(o.keyPem.size()));
            void* key = keyBio ? a.PEM_read_bio_PrivateKey(keyBio, nullptr, nullptr, nullptr) : nullptr;
            if (keyBio) { a.BIO_free(keyBio); }
            const bool used = cert && key && a.SSL_CTX_use_certificate(m_ctx, cert) == 1 && a.SSL_CTX_use_PrivateKey(m_ctx, key) == 1;
            if (cert) { a.X509_free(cert); }
            if (key) { a.EVP_PKEY_free(key); }
            if (!used) { error = LastError("server certificate / key"); return false; }
        } else {
            a.SSL_CTX_set_default_verify_paths(m_ctx);
            a.SSL_CTX_set_verify(m_ctx, kVerifyPeer, nullptr);
            if (!o.extraCaPem.empty()) {
                void* bio = a.BIO_new_mem_buf(o.extraCaPem.data(), int(o.extraCaPem.size()));
                for (void* cert; bio && (cert = a.PEM_read_bio_X509(bio, nullptr, nullptr, nullptr)) != nullptr;) {
                    a.X509_STORE_add_cert(a.SSL_CTX_get_cert_store(m_ctx), cert), a.X509_free(cert);
                }
                if (bio) { a.BIO_free(bio); }
                while (a.ERR_get_error() != 0) {} // (the end of the PEM list reads as an error)
            }
        }
        m_ssl = a.SSL_new(m_ctx);
        m_in = a.BIO_new(a.BIO_s_mem()), m_out = a.BIO_new(a.BIO_s_mem());
        if (!m_ssl || !m_in || !m_out) { error = LastError("SSL_new"); return false; }
        a.SSL_set_bio(m_ssl, m_in, m_out);
        if (o.server) {
            a.SSL_set_accept_state(m_ssl);
        } else {
            const std::string host(o.host);
            a.SSL_ctrl(m_ssl, kCtrlSetHostName, 0, const_cast<char*>(host.c_str())); // SNI
            a.SSL_set1_host(m_ssl, host.c_str());                                      // certificate must name it
            a.SSL_set_connect_state(m_ssl);
        }
        return true;
    }
    Progress Handshake() override {
        if (m_done) { return Progress::Done; }
        const int r = a.SSL_do_handshake(m_ssl);
        if (r == 1) { m_done = true; return Progress::Done; }
        const int e = a.SSL_get_error(m_ssl, r);
        if (e == kWantRead || e == kWantWrite) { return Progress::Working; }
        const long verify = a.SSL_get_verify_result(m_ssl);
        m_error = verify != 0 ? std::string("certificate: ") + a.X509_verify_cert_error_string(verify) : LastError("handshake");
        return Progress::Failed;
    }
    void PutCipher(std::span<const std::byte> bytes) override { if (!bytes.empty()) { a.BIO_write(m_in, bytes.data(), int(bytes.size())); } }
    void TakeCipher(std::string& out) override {
        for (std::size_t n; (n = a.BIO_ctrl_pending(m_out)) > 0;) {
            const std::size_t at = out.size();
            out.resize(at + n);
            const int got = a.BIO_read(m_out, out.data() + at, int(n));
            out.resize(at + std::size_t(std::max(got, 0)));
            if (got <= 0) { break; }
        }
    }
    bool Write(std::span<const std::byte> plain) override {
        std::size_t at = 0;
        while (at < plain.size()) {
            const int n = a.SSL_write(m_ssl, plain.data() + at, int(plain.size() - at));
            if (n <= 0) { m_error = LastError("write"); return false; }
            at += std::size_t(n);
        }
        return true;
    }
    bool Read(std::string& out) override {
        char buffer[16384];
        for (;;) {
            const int n = a.SSL_read(m_ssl, buffer, int(sizeof buffer));
            if (n > 0) { out.append(buffer, std::size_t(n)); continue; }
            const int e = a.SSL_get_error(m_ssl, n);
            if (e == kWantRead || e == kWantWrite) { return true; }
            if (e != kZeroReturn) { m_error = LastError("read"); }
            return false;
        }
    }
    std::string Error() const override { return m_error; }
private:
    std::string LastError(const char* what) {
        std::string s = what;
        for (unsigned long e; (e = a.ERR_get_error()) != 0;) {
            char text[256];
            a.ERR_error_string_n(e, text, sizeof text);
            s += std::string(": ") + text;
        }
        return s;
    }
    Api& a;
    void* m_ctx = nullptr;
    void* m_ssl = nullptr;
    void* m_in = nullptr;
    void* m_out = nullptr;
    bool m_done = false;
    std::string m_error;
};

} // namespace

std::unique_ptr<Session> Create(const Options& options, std::string& error) {
    Api& api = OpenSsl();
    if (!api.ok) { error = api.error; return nullptr; }
    auto s = std::make_unique<OpenSslSession>(api);
    if (!s->Init(options, error)) { return nullptr; }
    return s;
}

std::string Library() { Api& api = OpenSsl(); return api.ok ? api.version : std::string(); }
bool ServerSupported() { return OpenSsl().ok; }

} // namespace macro::net::tls

#elif !defined(__APPLE__) && !defined(_WIN32) // (Apple: TlsApple.cpp, Windows: TlsWindows.cpp)
namespace macro::net::tls {
std::unique_ptr<Session> Create(const Options&, std::string& error) {
    error = "TLS is not available on this platform yet (planned: SChannel on Windows, Secure Transport on macOS, fetch in browsers)";
    return nullptr;
}
std::string Library() { return {}; }
bool ServerSupported() { return false; }
} // namespace macro::net::tls
#endif
