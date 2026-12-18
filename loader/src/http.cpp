#include <windows.h>
#include <winhttp.h>
#include <cstdio>
#include <mutex>
#include <set>
#include "http.h"
#include "log.h"
#include "runtime.h"

#pragma comment(lib, "winhttp.lib")

namespace cucu::http {

namespace {

// Request handles in flight: abortAll() closes them (WinHTTP's way to cancel a blocking call from another thread); the
// owner then must not close them again.
std::mutex g_lock;
std::set<HINTERNET> g_open;
bool g_aborted = false;

struct Handle {
    HINTERNET h = nullptr;
    bool tracked = false;
    explicit Handle(HINTERNET x, bool track = false) : h(x)
    {
        if (!h || !track) return;
        std::lock_guard<std::mutex> g(g_lock);
        if (g_aborted) { WinHttpCloseHandle(h); h = nullptr; return; }
        g_open.insert(h);
        tracked = true;
    }
    ~Handle()
    {
        if (!h) return;
        if (tracked) {
            std::lock_guard<std::mutex> g(g_lock);
            if (!g_open.erase(h)) return;   // abortAll() closed it
        }
        WinHttpCloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

std::wstring wide(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string describe(DWORD err)
{
    switch (err) {
    case ERROR_WINHTTP_TIMEOUT: return "timed out";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "could not resolve the server name";
    case ERROR_WINHTTP_CANNOT_CONNECT: return "could not connect";
    case ERROR_WINHTTP_CONNECTION_ERROR: return "the connection was reset";
    case ERROR_WINHTTP_SECURE_FAILURE: return "secure connection failed (certificate or TLS)";
    case ERROR_WINHTTP_OPERATION_CANCELLED: return "cancelled";
    case ERROR_WINHTTP_REDIRECT_FAILED: return "redirect refused";
    case ERROR_WINHTTP_INVALID_URL: return "invalid URL";
    case ERROR_WINHTTP_AUTO_PROXY_SERVICE_ERROR:
    case ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT:
    case ERROR_WINHTTP_BAD_AUTO_PROXY_SCRIPT: return "proxy configuration failed";
    }
    char b[48];
    snprintf(b, sizeof b, "network error %lu", err);
    return b;
}

std::string queryHeader(HINTERNET req, const std::string& name)
{
    std::wstring w = wide(name);
    DWORD size = 0;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, w.c_str(), WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) return {};
    std::wstring v(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, w.c_str(), v.data(), &size, WINHTTP_NO_HEADER_INDEX)) return {};
    v.resize(size / sizeof(wchar_t));
    return narrow(v);
}

std::string lowerAscii(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

} // namespace

std::string userAgent() { return std::string("Cubays/") + coreVersion() + " (Windows)"; }

void abortAll()
{
    std::lock_guard<std::mutex> g(g_lock);
    g_aborted = true;
    for (HINTERNET h : g_open) WinHttpCloseHandle(h);
    g_open.clear();
}

Response get(const Request& r)
{
    Response out;
    auto fail = [&](const std::string& what) { out.error = what; return out; };
    auto failLast = [&]() {
        DWORD e = GetLastError();
        out.cancelled = e == ERROR_WINHTTP_OPERATION_CANCELLED || e == ERROR_INVALID_HANDLE || (r.cancel && *r.cancel);
        out.error = out.cancelled ? "cancelled" : describe(e);
        return out;
    };
    if (r.url.rfind("https://", 0) != 0) return fail("only https URLs are fetched");
    {
        std::lock_guard<std::mutex> g(g_lock);
        if (g_aborted) { out.cancelled = true; return fail("cancelled"); }
    }

    std::wstring url = wide(r.url);
    URL_COMPONENTS uc{ sizeof uc };
    uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) return fail("invalid URL");
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (path.empty()) path = L"/";

    std::wstring ua = wide(userAgent());
    // Windows 8.1+: the system proxy (static, PAC or WPAD); the default-proxy type only reads the static WinHTTP setting.
    Handle session(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0), true);
    if (!session.h) {
        Handle fallback(WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0), true);
        std::swap(session.h, fallback.h);
        std::swap(session.tracked, fallback.tracked);
        if (!session.h) return failLast();
    }
    WinHttpSetTimeouts(session.h, r.resolveTimeoutMs, r.connectTimeoutMs, r.sendTimeoutMs, r.receiveTimeoutMs);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;   // a Windows without TLS 1.3 in WinHTTP
        WinHttpSetOption(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(session.h, WINHTTP_OPTION_DECOMPRESSION, &decompress, sizeof decompress);

    Handle connect(WinHttpConnect(session.h, host.c_str(), uc.nPort, 0), true);
    if (!connect.h) return failLast();
    Handle req(WinHttpOpenRequest(connect.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), true);
    if (!req.h) return failLast();
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);

    std::wstring headers;
    for (auto& [k, v] : r.headers) headers += wide(k) + L": " + wide(v) + L"\r\n";
    if (!WinHttpSendRequest(req.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            headers.empty() ? 0 : (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr))
        return failLast();

    DWORD status = 0, size = sizeof status;
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &size, WINHTTP_NO_HEADER_INDEX))
        return failLast();
    out.status = (int)status;
    for (const std::string& name : r.readHeaders) {
        std::string v = queryHeader(req.h, name);
        if (!v.empty()) out.headers[lowerAscii(name)] = v;
    }
    if (status < 200 || status >= 300) {
        // Error bodies are small (GitHub: a JSON message); keep some for the log, never write them to saveTo.
        char buf[2048];
        DWORD got = 0;
        if (WinHttpReadData(req.h, buf, sizeof buf, &got) && got) out.body.assign(buf, got);
        return out;
    }

    HANDLE file = INVALID_HANDLE_VALUE;
    if (!r.saveTo.empty()) {
        file = CreateFileW(r.saveTo.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            out.status = 0;
            return fail("could not create " + narrow(r.saveTo));
        }
    }
    auto finish = [&](const std::string& error) {
        if (file != INVALID_HANDLE_VALUE) {
            bool ok = error.empty() && FlushFileBuffers(file);
            CloseHandle(file);
            if (!ok) DeleteFileW(r.saveTo.c_str());
        }
        if (!error.empty()) { out.status = 0; out.error = error; out.body.clear(); }
        return out;
    };
    std::vector<char> buf(64 * 1024);
    if (r.progress) *r.progress = 0;
    for (;;) {
        if (r.cancel && *r.cancel) { out.cancelled = true; return finish("cancelled"); }
        DWORD got = 0;
        if (!WinHttpReadData(req.h, buf.data(), (DWORD)buf.size(), &got)) {
            Response tmp = failLast();
            out.cancelled = tmp.cancelled;
            return finish(tmp.error);
        }
        if (got == 0) break;
        out.bytes += got;
        if (r.progress) *r.progress = out.bytes;
        if (out.bytes > r.maxBytes) return finish("the answer is larger than expected");
        if (file != INVALID_HANDLE_VALUE) {
            DWORD put = 0;
            if (!WriteFile(file, buf.data(), got, &put, nullptr) || put != got) return finish("could not write " + narrow(r.saveTo));
        } else {
            out.body.append(buf.data(), got);
        }
    }
    return finish({});
}

} // namespace cucu::http
