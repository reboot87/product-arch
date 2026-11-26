#include "engine/http_parser.h"

#include "engine/compat.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace engine {

namespace {

std::string toLower(std::string text) {
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c >= 'A' && c <= 'Z') {
            text[i] = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

std::string trim(const std::string& value) {
    size_t begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return std::string();
    }
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(begin, end - begin + 1);
}

std::string reasonPhrase(int status_code) {
    switch (status_code) {
        case 100: return "Continue";
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 413: return "Payload Too Large";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        default: return status_code >= 200 && status_code < 300 ? "OK" : "Unknown";
    }
}

}  // namespace

void HttpParser::splitPath(const std::string& target, std::string& path, std::string& query) {
    size_t question = target.find('?');
    if (question == std::string::npos) {
        path = target;
        query.clear();
    } else {
        path = target.substr(0, question);
        query = target.substr(question + 1);
    }
}

bool HttpParser::parse(const std::string& raw_request, HttpRequest& out, std::string& error) {
    out = HttpRequest();
    error.clear();

    // Separate head from body at the first blank line.
    std::string head;
    size_t header_end = raw_request.find("\r\n\r\n");
    size_t body_start = std::string::npos;

    if (header_end != std::string::npos) {
        head = raw_request.substr(0, header_end);
        body_start = header_end + 4;
    } else {
        size_t lf_end = raw_request.find("\n\n");
        if (lf_end != std::string::npos) {
            head = raw_request.substr(0, lf_end);
            body_start = lf_end + 2;
        } else {
            head = raw_request;
        }
    }

    std::istringstream stream(head);
    std::string request_line;
    if (!std::getline(stream, request_line)) {
        error = "empty request";
        return false;
    }
    if (!request_line.empty() && request_line[request_line.size() - 1] == '\r') {
        request_line.erase(request_line.size() - 1);
    }

    std::istringstream line_stream(request_line);
    std::string method;
    std::string target;
    std::string version;
    if (!(line_stream >> method >> target >> version)) {
        error = "malformed request line";
        return false;
    }

    out.method = method;
    out.version = version;
    splitPath(target, out.path, out.query);

    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line[line.size() - 1] == '\r') {
            line.erase(line.size() - 1);
        }
        if (line.empty()) {
            continue;
        }

        size_t colon = line.find(':');
        if (colon == std::string::npos) {
            error = "malformed header line";
            return false;
        }

        std::string name = toLower(trim(line.substr(0, colon)));
        std::string value = trim(line.substr(colon + 1));

        if (name.empty()) {
            error = "empty header name";
            return false;
        }
        if (out.headers.size() >= kMaxHeaderCount) {
            error = "too many headers";
            return false;
        }
        out.headers[name] = value;

        if (name == "content-length") {
            long long parsed = std::strtoll(value.c_str(), nullptr, 10);
            if (parsed < 0) {
                error = "negative content-length";
                return false;
            }
            out.content_length = static_cast<size_t>(parsed);
        } else if (name == "connection") {
            std::string lower = toLower(value);
            if (lower.find("close") != std::string::npos) {
                out.keep_alive = false;
            }
        } else if (name == "transfer-encoding") {
            std::string lower = toLower(value);
            if (lower.find("chunked") != std::string::npos) {
                error = "chunked transfer-encoding is not supported";
                return false;
            }
        }
    }

    if (out.content_length > kMaxBodyBytes) {
        error = "body too large";
        return false;
    }

    if (body_start != std::string::npos && body_start < raw_request.size()) {
        std::string body = raw_request.substr(body_start);
        if (body.size() > kMaxBodyBytes) {
            error = "body too large";
            return false;
        }
        out.body = body;
        out.has_body = !body.empty();
    }

    if (out.version == "HTTP/1.0") {
        out.keep_alive = false;
    }

    return true;
}

HttpRequest HttpParser::parse(const std::string& raw_request) {
    HttpRequest request;
    std::string error;
    if (!parse(raw_request, request, error)) {
        return HttpRequest();
    }
    return request;
}

std::string HttpParser::buildResponse(const HttpResponse& response) {
    std::ostringstream out;
    out << "HTTP/1.1 " << response.status_code << ' '
        << (response.status_message.empty() ? reasonPhrase(response.status_code)
                                            : response.status_message)
        << "\r\n";

    bool has_content_type = false;
    bool has_content_length = false;
    for (std::map<std::string, std::string>::const_iterator it = response.headers.begin();
         it != response.headers.end(); ++it) {
        std::string name = toLower(it->first);
        if (name == "content-type") has_content_type = true;
        if (name == "content-length") has_content_length = true;
        out << it->first << ": " << it->second << "\r\n";
    }

    if (!has_content_type) {
        out << "Content-Type: text/plain; charset=utf-8\r\n";
    }
    if (!has_content_length) {
        out << "Content-Length: " << response.body.size() << "\r\n";
    }
    out << "\r\n";
    out << response.body;
    return out.str();
}

std::string HttpParser::normalizeRoute(const std::string& path) {
    if (path.empty()) {
        return "/";
    }

    std::vector<std::string> segments;
    std::string current;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (!current.empty()) {
                segments.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(path[i]);
        }
    }

    std::string route;
    for (size_t i = 0; i < segments.size(); ++i) {
        const std::string& segment = segments[i];
        bool numeric = !segment.empty();
        for (size_t j = 0; j < segment.size(); ++j) {
            if (segment[j] < '0' || segment[j] > '9') {
                numeric = false;
                break;
            }
        }
        route += '/';
        route += numeric ? ":id" : segment;
    }
    if (route.empty()) {
        return "/";
    }
    return route;
}

}  // namespace engine