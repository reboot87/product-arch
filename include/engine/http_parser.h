#pragma once

// HTTP/1.1 request parsing and response serialisation.
//
// The request/response types live in engine/types.h - they are declared in a
// single place so no two translation units can disagree about their layout.

#include <string>

#include "engine/types.h"

namespace engine {

class HttpParser {
public:
    // Parse a raw request head + body. Returns false and fills `error` when
    // the payload is malformed or exceeds the configured limits.
    static bool parse(const std::string& raw_request, HttpRequest& out, std::string& error);

    // Convenience overload: never fails, returns a request with an empty
    // method when the payload is malformed.
    static HttpRequest parse(const std::string& raw_request);

    // Serialise a response (status line, headers, Content-Length, body).
    static std::string buildResponse(const HttpResponse& response);

    // Split "path?query" into its two components.
    static void splitPath(const std::string& target, std::string& path, std::string& query);

    // Normalise a concrete path into a bounded-cardinality route template.
    static std::string normalizeRoute(const std::string& path);
};

}  // namespace engine
