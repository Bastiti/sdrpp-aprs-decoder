#pragma once
// HTTPS GET for map tiles without a build-time dependency: WinHTTP on Windows (part of the OS), and on Linux and
// macOS the system libcurl, loaded at run time. If libcurl is missing the map just shows no tiles.
#include <cstdint>
#include <string>
#include <vector>

namespace http {

// Blocking; returns true on HTTP 200 with the body in `body`, otherwise false with a reason in `err`
bool get(const std::string& url, const std::string& userAgent, std::vector<uint8_t>& body, std::string& err);

// False when no HTTPS backend could be loaded (reason in `why`)
bool available(std::string& why);

} // namespace http
