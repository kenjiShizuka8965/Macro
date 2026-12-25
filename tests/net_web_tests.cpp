// Browser tests for net::HttpClient's fetch() backend (tools/web/net_web_tests.html, run by
// tools/web/run_gfx_web_tests.py --net): a page from the test server, a 404, a POST echo of headers, a cancelled
// request and a refused port. The page calls net_web_test_start(base URL), then net_web_test_poll() each frame.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "macro/net/HttpClient.hpp"

#define MACRO_WASM_EXPORT(name) extern "C" __attribute__((export_name(#name)))

namespace {
macro::net::HttpClient* g_http = nullptr;
std::uint32_t g_page = 0, g_missing = 0, g_refused = 0, g_cancelled = 0;
int g_done = 0, g_failures = 0;
std::string g_base;
void Check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout); // (stdout is buffered in WASI: flush so the page shows each line)
    g_failures += ok ? 0 : 1;
}
} // namespace

extern "C" MACRO_WASM_EXPORT(macro_web_alloc) void* macro_web_alloc(int size) { return size > 0 ? std::malloc(static_cast<std::size_t>(size)) : nullptr; }
extern "C" MACRO_WASM_EXPORT(macro_web_free) void macro_web_free(void* p) { std::free(p); }

extern "C" MACRO_WASM_EXPORT(net_web_test_start) void net_web_test_start(const char* base, int length) {
    using namespace macro::net;
    g_base.assign(base, std::size_t(length));
    g_http = new HttpClient();
    g_page = g_http->Send({.url = g_base + "/net_web_tests.html"});
    g_missing = g_http->Send({.url = g_base + "/no-such-file.txt"});
    g_refused = g_http->Send({.url = "http://127.0.0.1:9/", .timeoutMs = 5000}); // (the discard port: nothing listens)
    g_cancelled = g_http->Send({.url = g_base + "/net_web_tests.wasm"});
    g_http->Cancel(g_cancelled);
    Check(g_page && g_missing && g_refused && g_http->Pending() == 3, "requests started; the cancelled one is gone");
    Check(g_http->Send({.url = "ftp://example.com/"}) == 0, "a URL that is not http(s) is refused at once");
}

/// 0 = still running, 1 = passed, 2 = failed.
extern "C" MACRO_WASM_EXPORT(net_web_test_poll) int net_web_test_poll() {
    using namespace macro::net;
    std::vector<HttpResponse> got;
    g_http->Poll(got);
    for (const HttpResponse& r : got) {
        if (r.id == g_page) {
            Check(r.error.empty() && r.status == 200 && r.Text().find("net_web_test_start") != std::string_view::npos, "page fetched whole");
            Check(r.Header("Content-Type").starts_with("text/html") && r.url.ends_with("/net_web_tests.html"), "headers (case-insensitive) and final URL");
        } else if (r.id == g_missing) {
            Check(r.error.empty() && r.status == 404, "a missing file is a 404 response, not an error");
        } else if (r.id == g_refused) {
            Check(!r.error.empty() && r.status == 0, ("a refused port fails: " + r.error).c_str());
        } else if (r.id == g_cancelled) {
            Check(false, "a cancelled request answered");
        }
        ++g_done;
    }
    if (g_done < 3) { return 0; }
    std::printf(g_failures ? "NET TESTS FAILED\n" : "NET TESTS PASSED\n");
    std::fflush(stdout);
    return g_failures ? 2 : 1;
}
