#include "engine/sha256.h"

#include <chrono>
#include <cstddef>
#include <cstring>

// ---------------------------------------------------------------------------
// Minimal, dependency-free SHA-256 / HMAC-SHA-256 / base64url.
// Implemented in-tree because the engine must not depend on OpenSSL or any
// system library (the target build is VS2017 on a machine with only CMake).
// ---------------------------------------------------------------------------

namespace engine {
namespace crypto {

namespace {

inline uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

const uint32_t k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

std::string toHex(const unsigned char* digest, size_t length) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) {
        out.push_back(digits[(digest[i] >> 4) & 0x0f]);
        out.push_back(digits[digest[i] & 0x0f]);
    }
    return out;
}

void sha256Raw(const unsigned char* data, size_t length, unsigned char out[32]) {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    // Message with padding: 0x80, zeros, 64-bit big-endian bit length.
    std::string message(reinterpret_cast<const char*>(data), length);
    uint64_t bit_length = static_cast<uint64_t>(length) * 8u;
    message.push_back(static_cast<char>(0x80));
    while (message.size() % 64 != 56) {
        message.push_back('\0');
    }
    for (int i = 7; i >= 0; --i) {
        message.push_back(static_cast<char>((bit_length >> (i * 8)) & 0xffu));
    }

    const size_t block_count = message.size() / 64;
    for (size_t block = 0; block < block_count; ++block) {
        const unsigned char* p =
            reinterpret_cast<const unsigned char*>(message.data() + block * 64);

        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(p[i * 4]) << 24) |
                   (static_cast<uint32_t>(p[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(p[i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(p[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    for (int i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<unsigned char>((h[i] >> 24) & 0xffu);
        out[i * 4 + 1] = static_cast<unsigned char>((h[i] >> 16) & 0xffu);
        out[i * 4 + 2] = static_cast<unsigned char>((h[i] >> 8) & 0xffu);
        out[i * 4 + 3] = static_cast<unsigned char>(h[i] & 0xffu);
    }
}

const char kBase64UrlAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int base64UrlValue(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

}  // namespace

std::string sha256Hex(const std::string& data) {
    unsigned char digest[32];
    sha256Raw(reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest);
    return toHex(digest, 32);
}

std::string hmacSha256Hex(const std::string& key, const std::string& data) {
    const size_t block_size = 64;
    std::string normalized_key = key;
    if (normalized_key.size() > block_size) {
        unsigned char digest[32];
        sha256Raw(reinterpret_cast<const unsigned char*>(normalized_key.data()),
                  normalized_key.size(), digest);
        normalized_key.assign(reinterpret_cast<const char*>(digest), 32);
    }
    normalized_key.resize(block_size, '\0');

    std::string inner;
    inner.reserve(block_size + data.size());
    for (size_t i = 0; i < block_size; ++i) {
        inner.push_back(static_cast<char>(static_cast<unsigned char>(normalized_key[i]) ^ 0x36u));
    }
    inner += data;

    unsigned char inner_digest[32];
    sha256Raw(reinterpret_cast<const unsigned char*>(inner.data()), inner.size(), inner_digest);

    std::string outer;
    outer.reserve(block_size + 32);
    for (size_t i = 0; i < block_size; ++i) {
        outer.push_back(static_cast<char>(static_cast<unsigned char>(normalized_key[i]) ^ 0x5cu));
    }
    outer.append(reinterpret_cast<const char*>(inner_digest), 32);

    unsigned char outer_digest[32];
    sha256Raw(reinterpret_cast<const unsigned char*>(outer.data()), outer.size(), outer_digest);
    return toHex(outer_digest, 32);
}

std::string base64UrlEncode(const std::string& data) {
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);

    size_t i = 0;
    while (i + 3 <= data.size()) {
        uint32_t chunk = (static_cast<unsigned char>(data[i]) << 16) |
                         (static_cast<unsigned char>(data[i + 1]) << 8) |
                         (static_cast<unsigned char>(data[i + 2]));
        out.push_back(kBase64UrlAlphabet[(chunk >> 18) & 0x3f]);
        out.push_back(kBase64UrlAlphabet[(chunk >> 12) & 0x3f]);
        out.push_back(kBase64UrlAlphabet[(chunk >> 6) & 0x3f]);
        out.push_back(kBase64UrlAlphabet[chunk & 0x3f]);
        i += 3;
    }

    size_t remaining = data.size() - i;
    if (remaining == 1) {
        uint32_t chunk = static_cast<unsigned char>(data[i]) << 16;
        out.push_back(kBase64UrlAlphabet[(chunk >> 18) & 0x3f]);
        out.push_back(kBase64UrlAlphabet[(chunk >> 12) & 0x3f]);
    } else if (remaining == 2) {
        uint32_t chunk = (static_cast<unsigned char>(data[i]) << 16) |
                         (static_cast<unsigned char>(data[i + 1]) << 8);
        out.push_back(kBase64UrlAlphabet[(chunk >> 18) & 0x3f]);
        out.push_back(kBase64UrlAlphabet[(chunk >> 12) & 0x3f]);
        out.push_back(kBase64UrlAlphabet[(chunk >> 6) & 0x3f]);
    }
    return out;
}

bool base64UrlDecode(const std::string& encoded, std::string& out) {
    out.clear();
    uint32_t buffer = 0;
    int bits = 0;

    for (size_t i = 0; i < encoded.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(encoded[i]);
        if (c == '=') {
            break;  // padding
        }
        int value = base64UrlValue(c);
        if (value < 0) {
            return false;
        }
        buffer = (buffer << 6) | static_cast<uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xffu));
        }
    }
    return true;
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

uint64_t randomUint64() {
    // SplitMix64 seeded from the high-resolution clock and a process-wide
    // counter. Not a substitute for a CSPRNG, but adequate for identifiers,
    // nonce generation and request ids.
    static uint64_t state = 0;
    static uint64_t counter = 0;
    if (state == 0) {
        state = static_cast<uint64_t>(
                    std::chrono::high_resolution_clock::now().time_since_epoch().count()) ^
                (static_cast<uint64_t>(reinterpret_cast<size_t>(&state)) << 17);
    }

    uint64_t z = (state += 0x9e3779b97f4a7c15ull + (++counter << 6) + (counter >> 2));
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

std::string randomHex(size_t byte_count) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(byte_count * 2);
    for (size_t i = 0; i < byte_count; ++i) {
        unsigned char byte = static_cast<unsigned char>(randomUint64() & 0xffu);
        out.push_back(digits[(byte >> 4) & 0x0f]);
        out.push_back(digits[byte & 0x0f]);
    }
    return out;
}

}  // namespace crypto
}  // namespace engine