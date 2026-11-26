#include "engine/authenticator.h"

#include "engine/json.h"
#include "engine/sha256.h"

#include <ctime>

namespace engine {

namespace {

long long nowSeconds() {
    return static_cast<long long>(std::time(nullptr));
}

}  // namespace

Authenticator::Authenticator() : secret_(crypto::randomHex(32)) {}

Authenticator::~Authenticator() {}

void Authenticator::setSecret(const std::string& secret) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!secret.empty()) {
        secret_ = secret;
    }
}

std::string Authenticator::secret() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return secret_;
}

void Authenticator::addAPIKey(const std::string& api_key) {
    std::lock_guard<std::mutex> lock(mutex_);
    api_keys_[api_key] = api_key;
}

bool Authenticator::validateAPIKey(const std::string& api_key) {
    if (api_key.size() <= 10) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::map<std::string, std::string>::const_iterator it = api_keys_.begin();
         it != api_keys_.end(); ++it) {
        if (crypto::constantTimeEquals(it->first, api_key)) {
            return true;
        }
    }
    return false;
}

std::string Authenticator::generateJWT(const std::string& payload) {
    std::string header = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";

    std::string encoded_header = crypto::base64UrlEncode(header);
    std::string encoded_payload = crypto::base64UrlEncode(payload);
    std::string signing_input = encoded_header + "." + encoded_payload;

    std::string signature = crypto::hmacSha256Hex(secret(), signing_input);
    return signing_input + "." + crypto::base64UrlEncode(signature);
}

TokenClaims Authenticator::inspectJWT(const std::string& token) {
    TokenClaims claims;

    size_t first = token.find('.');
    if (first == std::string::npos) {
        claims.error = "malformed token";
        return claims;
    }
    size_t second = token.find('.', first + 1);
    if (second == std::string::npos) {
        claims.error = "malformed token";
        return claims;
    }

    std::string header_b64 = token.substr(0, first);
    std::string payload_b64 = token.substr(first + 1, second - first - 1);
    std::string signature_b64 = token.substr(second + 1);

    // Verify the header algorithm.
    std::string header_json;
    if (!crypto::base64UrlDecode(header_b64, header_json)) {
        claims.error = "invalid header encoding";
        return claims;
    }
    engine::json::Value header;
    std::string json_error;
    if (!engine::json::Value::parse(header_json, header, json_error)) {
        claims.error = "invalid header json";
        return claims;
    }
    if (header.get("alg").asString() != "HS256") {
        claims.error = "unsupported algorithm";
        return claims;
    }

    // Recompute the signature in constant time.
    std::string expected = crypto::hmacSha256Hex(secret(), header_b64 + "." + payload_b64);
    std::string provided;
    if (!crypto::base64UrlDecode(signature_b64, provided)) {
        // Compare against the raw hex form: tokens may carry a hex signature.
        provided = signature_b64;
    }

    std::string provided_hex = provided;
    if (provided.size() == 32) {
        static const char* digits = "0123456789abcdef";
        provided_hex.clear();
        for (size_t i = 0; i < provided.size(); ++i) {
            unsigned char byte = static_cast<unsigned char>(provided[i]);
            provided_hex.push_back(digits[(byte >> 4) & 0x0f]);
            provided_hex.push_back(digits[byte & 0x0f]);
        }
    }

    if (!crypto::constantTimeEquals(expected, provided_hex)) {
        claims.error = "signature mismatch";
        return claims;
    }

    std::string payload_json;
    if (!crypto::base64UrlDecode(payload_b64, payload_json)) {
        claims.error = "invalid payload encoding";
        return claims;
    }
    engine::json::Value payload;
    if (!engine::json::Value::parse(payload_json, payload, json_error)) {
        claims.error = "invalid payload json";
        return claims;
    }

    long long now = nowSeconds();

    if (payload.find("nbf") != nullptr) {
        long long nbf = payload.get("nbf").asInt(0);
        if (nbf > now) {
            claims.error = "token not yet valid";
            return claims;
        }
    }

    if (payload.find("exp") != nullptr) {
        long long exp = payload.get("exp").asInt(0);
        if (exp != 0 && exp < now) {
            claims.error = "token expired";
            return claims;
        }
    }

    claims.valid = true;
    claims.subject = payload.get("sub").asString();
    return claims;
}

bool Authenticator::validateJWT(const std::string& token) {
    return inspectJWT(token).valid;
}

std::string Authenticator::buildPayload(const std::string& subject,
                                        long long issued_at,
                                        long long expires_at) {
    engine::json::Value payload;
    payload.set("sub", subject);
    payload.set("iat", static_cast<long long>(issued_at));
    payload.set("exp", static_cast<long long>(expires_at));
    return payload.dump();
}

Authorizer::Authorizer() {}

Authorizer::~Authorizer() {}

void Authorizer::addRole(const std::string& role) {
    if (role_permissions_.find(role) == role_permissions_.end()) {
        role_permissions_[role] = std::vector<std::string>();
    }
}

void Authorizer::assignPermission(const std::string& role,
                                  const std::string& resource,
                                  const std::string& action) {
    role_permissions_[role].push_back(resource + ":" + action);
}

bool Authorizer::checkPermission(const std::string& user,
                                 const std::string& resource,
                                 const std::string& action) {
    std::string required = resource + ":" + action;
    for (std::map<std::string, std::vector<std::string>>::const_iterator role =
             role_permissions_.begin();
         role != role_permissions_.end(); ++role) {
        const std::vector<std::string>& permissions = role->second;
        for (size_t i = 0; i < permissions.size(); ++i) {
            if (permissions[i] == required || permissions[i] == resource + ":*") {
                return true;
            }
        }
    }
    return false;
}

}  // namespace engine