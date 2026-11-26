#pragma once

// Input validation and sanitisation.
//
// The checks are intentionally conservative literal pattern matching instead
// of regular expressions: they are predictable, allocation free and cheap
// enough to run on every request.

#include <string>

#include "engine/types.h"

namespace engine {

class InputValidator {
public:
    // Validate a request. Returns true when the request is considered safe.
    // When `reason` is supplied it receives a short explanation on failure.
    static bool validateRequest(const HttpRequest& request, std::string* reason = nullptr);

    // Replace characters that are dangerous in HTML/attribute contexts.
    static std::string sanitizeInput(const std::string& input);

    // Reject traversal attempts and control characters in a path.
    static bool isSafePath(const std::string& path);

    // Individual detectors (public so the self-test can exercise them).
    static bool containsSQLInjection(const std::string& input);
    static bool containsXSS(const std::string& input);
    static bool containsCommandInjection(const std::string& input);

    // True when the string contains a NUL byte or other control characters.
    static bool containsControlCharacters(const std::string& input);
};

}  // namespace engine
