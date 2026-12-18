#pragma once
// Minimal HTTPS GET over WinHTTP for the update check (update.cpp). Proxy: the system's (WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY:
// the Windows proxy settings, a PAC script or WPAD, as the browser uses them), no endpoint of our own and none per region.
// Every phase has a timeout; redirects are followed (never from https to http); only https URLs are fetched. Blocking:
// call it on a worker thread. abortAll() (shutdown) cancels requests in flight and refuses new ones.
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cucu::http {

struct Request {
    std::string url;                                            // https only
    std::vector<std::pair<std::string, std::string>> headers;   // extra request headers
    std::vector<std::string> readHeaders;                       // response headers wanted in Response::headers
    uint64_t maxBytes = 4ULL * 1024 * 1024;                     // larger bodies fail the request
    std::wstring saveTo;                                        // non-empty: the body goes to this file, not to body
    const std::atomic<bool>* cancel = nullptr;                  // checked between reads
    std::atomic<uint64_t>* progress = nullptr;                  // set to the body bytes received so far after each read (0 at the start)
    int resolveTimeoutMs = 10000, connectTimeoutMs = 10000, sendTimeoutMs = 15000, receiveTimeoutMs = 30000;
};

struct Response {
    int status = 0;                                  // 0: no HTTP answer (see error)
    std::string body;
    std::map<std::string, std::string> headers;      // lower-case names from Request::readHeaders, when present
    uint64_t bytes = 0;                              // body bytes received
    std::string error;                               // transport failure ("timed out", "could not connect", ...); empty when an answer arrived
    bool cancelled = false;
};

Response get(const Request& req);
void abortAll();                                     // shutdown: close requests in flight; later get() calls fail at once
std::string userAgent();                             // "Cubays/<core version> (Windows)"

} // namespace cucu::http
