#include "engine/types.h"

#include "engine/sha256.h"

#include <atomic>
#include <sstream>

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

}  // namespace

std::string HttpRequest::header(const std::string& name) const {
    std::map<std::string, std::string>::const_iterator it = headers.find(toLower(name));
    if (it == headers.end()) {
        return std::string();
    }
    return it->second;
}

bool HttpRequest::hasHeader(const std::string& name) const {
    return headers.find(toLower(name)) != headers.end();
}

HttpResponse HttpResponse::make(int status,
                                const std::string& message,
                                const std::string& body,
                                const std::string& content_type) {
    HttpResponse response;
    response.status_code = status;
    response.status_message = message;
    response.body = body;
    response.headers["Content-Type"] = content_type;
    return response;
}

std::string generateRequestId() {
    // A monotonic counter keeps ids sortable; the random suffix keeps them
    // unique across processes and restarts.
    static std::atomic<unsigned long long> counter(0);
    unsigned long long sequence = ++counter;
    std::string suffix = crypto::randomHex(6);

    std::ostringstream ss;
    ss << std::hex << sequence << '-' << suffix;
    return ss.str();
}

}  // namespace engine