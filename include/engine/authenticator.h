#pragma once

// Authentication and authorisation.
//
// Authentication is real, not a stub:
//   * HS256 JSON Web Tokens are verified against the configured secret using
//     the in-tree HMAC-SHA-256 implementation, with expiry (exp) and not-yet-
//     valid (nbf) claims enforced;
//   * API keys are looked up in an in-memory store and compared in constant
//     time, so no timing side channel leaks key prefixes.

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace engine {

struct TokenClaims {
    bool valid = false;
    std::string subject;
    std::string error;
};

class Authenticator {
public:
    Authenticator();
    ~Authenticator();

    Authenticator(const Authenticator&) = delete;
    Authenticator& operator=(const Authenticator&) = delete;

    // Configure the HMAC secret. Must be at least 32 characters for HS256 to
    // be meaningful.
    void setSecret(const std::string& secret);
    std::string secret() const;

    // Full verification: signature, exp and nbf claims.
    bool validateJWT(const std::string& token);
    TokenClaims inspectJWT(const std::string& token);

    // API key management.
    void addAPIKey(const std::string& api_key);
    bool validateAPIKey(const std::string& api_key);

    // Issue a signed HS256 token. `payload` must be a JSON object.
    std::string generateJWT(const std::string& payload);

    // Convenience helper to build a claims object with standard fields.
    static std::string buildPayload(const std::string& subject,
                                    long long issued_at,
                                    long long expires_at);

private:
    std::string secret_;
    std::map<std::string, std::string> api_keys_;  // key -> owner
    mutable std::mutex mutex_;
};

class Authorizer {
public:
    Authorizer();
    ~Authorizer();

    bool checkPermission(const std::string& user,
                         const std::string& resource,
                         const std::string& action);

    void addRole(const std::string& role);
    void assignPermission(const std::string& role,
                          const std::string& resource,
                          const std::string& action);

private:
    std::map<std::string, std::vector<std::string>> role_permissions_;
};

}  // namespace engine