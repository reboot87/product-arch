#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

namespace engine {

// A parsed HTTP request.
//
// This is the single canonical definition of the request/response types for
// the whole engine. It used to be duplicated in server.h and http_parser.h,
// which produced ODR violations; every component now includes this header.
struct HttpRequest {
    std::string method;
    std::string path;   // path only, query string removed
    std::string query;  // raw query string without the leading '?'
    std::string version = "HTTP/1.1";
    std::map<std::string, std::string> headers;
    std::string body;
    std::string client_ip;
    std::string request_id;

    size_t content_length = 0;
    bool keep_alive = true;
    bool has_body = false;

    // Case-insensitive header lookup (header names are stored lower-cased).
    std::string header(const std::string& name) const;
    bool hasHeader(const std::string& name) const;
};

// A response ready to be serialised on the wire.
struct HttpResponse {
    int status_code = 200;
    std::string status_message = "OK";
    std::map<std::string, std::string> headers;
    std::string body;
    std::string request_id;
    double duration_ms = 0.0;

    // Build a response with the usual Content-Type header already set.
    static HttpResponse make(int status,
                             const std::string& message,
                             const std::string& body,
                             const std::string& content_type = "text/plain; charset=utf-8");
};

// Generates a unique, sortable request identifier.
std::string generateRequestId();

}  // namespace engine
