#include "http.h"
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

namespace http {

static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n); }
    return w;
}

bool available(std::string& why) { return true; }

bool get(const std::string& url, const std::string& userAgent, std::vector<uint8_t>& body, std::string& err) {
    body.clear();
    std::wstring wurl = widen(url);
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[2048];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        err = "bad URL";
        return false;
    }
    HINTERNET ses = WinHttpOpen(widen(userAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { ses = WinHttpOpen(widen(userAgent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0); }
    if (!ses) {
        err = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(ses, 10000, 10000, 15000, 15000);
    bool ok = false;
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                            WINHTTP_NO_HEADER_INDEX);
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(req, &avail) || !avail) { break; }
            size_t at = body.size();
            body.resize(at + avail);
            DWORD got = 0;
            if (!WinHttpReadData(req, &body[at], avail, &got)) { break; }
            body.resize(at + got);
        }
        ok = status == 200 && !body.empty();
        if (!ok) { err = "HTTP " + std::to_string(status); }
    }
    else { err = "request failed (" + std::to_string(GetLastError()) + ")"; }
    if (req) { WinHttpCloseHandle(req); }
    if (con) { WinHttpCloseHandle(con); }
    WinHttpCloseHandle(ses);
    return ok;
}

} // namespace http

#else
#include <dlfcn.h>

namespace http {

// The handful of libcurl entry points and option values used here (stable libcurl ABI)
namespace {
typedef void CURL;
typedef size_t (*WriteFn)(char*, size_t, size_t, void*);
enum : int {
    OPT_WRITEDATA = 10001,
    OPT_URL = 10002,
    OPT_USERAGENT = 10018,
    OPT_TIMEOUT = 13,
    OPT_FOLLOWLOCATION = 52,
    OPT_CONNECTTIMEOUT = 78,
    OPT_NOSIGNAL = 99,
    OPT_WRITEFUNCTION = 20011,
    INFO_RESPONSE_CODE = 0x200002,
};

struct Curl {
    void* lib = nullptr;
    int (*global_init)(long) = nullptr;
    CURL* (*init)() = nullptr;
    int (*setopt)(CURL*, int, ...) = nullptr;
    int (*perform)(CURL*) = nullptr;
    int (*getinfo)(CURL*, int, ...) = nullptr;
    void (*cleanup)(CURL*) = nullptr;
    const char* (*strerror)(int) = nullptr;
    std::string why;

    Curl() {
        const char* names[] = {
#ifdef __APPLE__
            "libcurl.4.dylib", "libcurl.dylib", "/usr/lib/libcurl.4.dylib",
#else
            "libcurl.so.4", "libcurl.so", "libcurl-gnutls.so.4", "libcurl-nss.so.4",
#endif
        };
        for (const char* n : names) {
            if ((lib = dlopen(n, RTLD_NOW | RTLD_LOCAL))) { break; }
        }
        if (!lib) {
            why = "libcurl not found (install curl to see map tiles)";
            return;
        }
        global_init = (int (*)(long))dlsym(lib, "curl_global_init");
        init = (CURL * (*)()) dlsym(lib, "curl_easy_init");
        setopt = (int (*)(CURL*, int, ...))dlsym(lib, "curl_easy_setopt");
        perform = (int (*)(CURL*))dlsym(lib, "curl_easy_perform");
        getinfo = (int (*)(CURL*, int, ...))dlsym(lib, "curl_easy_getinfo");
        cleanup = (void (*)(CURL*))dlsym(lib, "curl_easy_cleanup");
        strerror = (const char* (*)(int))dlsym(lib, "curl_easy_strerror");
        if (!global_init || !init || !setopt || !perform || !getinfo || !cleanup || !strerror) {
            why = "libcurl is incomplete";
            lib = nullptr;
            return;
        }
        global_init(3);   // CURL_GLOBAL_DEFAULT
    }
};

Curl& curl() {
    static Curl c;   // thread-safe initialisation, runs on the first tile fetch
    return c;
}

size_t collect(char* p, size_t sz, size_t n, void* ud) {
    auto* v = (std::vector<uint8_t>*)ud;
    v->insert(v->end(), (uint8_t*)p, (uint8_t*)p + sz * n);
    return sz * n;
}
} // namespace

bool available(std::string& why) {
    why = curl().why;
    return curl().lib != nullptr;
}

bool get(const std::string& url, const std::string& userAgent, std::vector<uint8_t>& body, std::string& err) {
    body.clear();
    Curl& c = curl();
    if (!c.lib) {
        err = c.why;
        return false;
    }
    CURL* h = c.init();
    if (!h) {
        err = "curl_easy_init failed";
        return false;
    }
    c.setopt(h, OPT_URL, url.c_str());
    c.setopt(h, OPT_USERAGENT, userAgent.c_str());
    c.setopt(h, OPT_FOLLOWLOCATION, 1L);
    c.setopt(h, OPT_NOSIGNAL, 1L);
    c.setopt(h, OPT_CONNECTTIMEOUT, 10L);
    c.setopt(h, OPT_TIMEOUT, 20L);
    c.setopt(h, OPT_WRITEFUNCTION, (WriteFn)collect);
    c.setopt(h, OPT_WRITEDATA, (void*)&body);
    int rc = c.perform(h);
    long status = 0;
    c.getinfo(h, INFO_RESPONSE_CODE, &status);
    c.cleanup(h);
    if (rc != 0) {
        err = c.strerror(rc);
        return false;
    }
    if (status != 200 || body.empty()) {
        err = "HTTP " + std::to_string(status);
        return false;
    }
    return true;
}

} // namespace http
#endif
