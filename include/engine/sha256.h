#pragma once

// Dependency-free cryptographic primitives.
//
// Only what the engine actually needs: SHA-256, HMAC-SHA-256 and base64url.
// Implemented in-tree so the engine has no OpenSSL / Boost / system library
// dependency and builds identically on VS2017 and modern GCC/Clang.

#include <cstddef>
#include <cstdint>
#include <string>

namespace engine {
namespace crypto {

// SHA-256 of `data`, returned as a lowercase hexadecimal string.
std::string sha256Hex(const std::string& data);

// HMAC-SHA-256 of `data` keyed with `key`, lowercase hexadecimal.
std::string hmacSha256Hex(const std::string& key, const std::string& data);

// base64url encoding without padding.
std::string base64UrlEncode(const std::string& data);

// base64url decoding (padding optional). Returns false on invalid input.
bool base64UrlDecode(const std::string& encoded, std::string& out);

// Length-safe string comparison (does not leak timing information).
bool constantTimeEquals(const std::string& a, const std::string& b);

// Cryptographically-seeded random helpers.
uint64_t randomUint64();
std::string randomHex(size_t byte_count);

}  // namespace crypto
}  // namespace engine
