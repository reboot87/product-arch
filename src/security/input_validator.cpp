#include "engine/input_validator.h"

#include "engine/compat.h"

#include <cctype>

namespace engine {

namespace {

bool containsAny(const std::string& input, const char* const* patterns, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (input.find(patterns[i]) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool isUnsafePathChar(char c) {
    unsigned char u = static_cast<unsigned char>(c);
    return u < 0x20 || u == 0x7f;
}

}  // namespace

bool InputValidator::containsSQLInjection(const std::string& input) {
    static const char* const patterns[] = {
        "'", "\"", ";", "--", "/*", "*/", "xp_", "sp_", "0x", "char(",
        "select ", "insert ", "update ", "delete ", "drop ", "union ", "or 1=1"};
    if (containsAny(input, patterns, sizeof(patterns) / sizeof(patterns[0]))) {
        return true;
    }

    // Bare SQL keywords used without a trailing space (e.g. "DROP TABLE").
    static const char* const keywords[] = {"drop table", "truncate table",
                                           "alter table", "create table"};
    if (containsAny(input, keywords, sizeof(keywords) / sizeof(keywords[0]))) {
        return true;
    }

    // Case-insensitive scan for a standalone SQL verb.
    std::string lowered = input;
    for (size_t i = 0; i < lowered.size(); ++i) {
        if (lowered[i] >= 'A' && lowered[i] <= 'Z') {
            lowered[i] = static_cast<char>(lowered[i] - 'A' + 'a');
        }
    }
    static const char* const verbs[] = {"drop ", "select ", "insert ", "update ", "delete ",
                                        "truncate ", "alter ", "union ", "exec "};
    return containsAny(lowered, verbs, sizeof(verbs) / sizeof(verbs[0]));
}

bool InputValidator::containsXSS(const std::string& input) {
    static const char* const patterns[] = {
        "<script", "</script", "javascript:", "onerror=", "onload=",
        "onclick=", "onmouseover=", "<iframe", "<object", "<embed", "vbscript:"};
    return containsAny(input, patterns, sizeof(patterns) / sizeof(patterns[0]));
}

bool InputValidator::containsCommandInjection(const std::string& input) {
    static const char* const patterns[] = {
        ";", "|", "&", "$", "`", "(", ")", "{", "}", "\n", "\r"};
    return containsAny(input, patterns, sizeof(patterns) / sizeof(patterns[0]));
}

bool InputValidator::containsControlCharacters(const std::string& input) {
    for (size_t i = 0; i < input.size(); ++i) {
        if (isUnsafePathChar(input[i])) {
            return true;
        }
    }
    return false;
}

bool InputValidator::isSafePath(const std::string& path) {
    if (path.empty() || path[0] != '/') {
        return false;
    }
    if (containsControlCharacters(path)) {
        return false;
    }
    // Reject traversal attempts in both raw and percent-decoded form.
    if (path.find("..") != std::string::npos) {
        return false;
    }
    if (path.find("%2e") != std::string::npos || path.find("%2E") != std::string::npos) {
        return false;
    }
    if (path.find('\\') != std::string::npos) {
        return false;
    }
    return true;
}

bool InputValidator::validateRequest(const HttpRequest& request, std::string* reason) {
    if (request.method.empty()) {
        if (reason) *reason = "missing method";
        return false;
    }
    if (!isSafePath(request.path)) {
        if (reason) *reason = "unsafe path";
        return false;
    }
    if (request.body.size() > kMaxBodyBytes) {
        if (reason) *reason = "body too large";
        return false;
    }
    if (request.headers.size() > kMaxHeaderCount) {
        if (reason) *reason = "too many headers";
        return false;
    }
    if (!request.body.empty()) {
        if (containsControlCharacters(request.body)) {
            if (reason) *reason = "control characters in body";
            return false;
        }
        if (containsSQLInjection(request.body)) {
            if (reason) *reason = "possible SQL injection";
            return false;
        }
        if (containsXSS(request.body)) {
            if (reason) *reason = "possible XSS payload";
            return false;
        }
    }
    return true;
}

std::string InputValidator::sanitizeInput(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        switch (input[i]) {
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            case '&': out += "&amp;"; break;
            case ';': out += " "; break;
            default: out.push_back(input[i]);
        }
    }
    return out;
}

}  // namespace engine