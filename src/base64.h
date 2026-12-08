// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Minimal base64 decode, for accepting a cropped image inline over LS2 instead
// of via a temp file. Keeping the frozen screen out of the filesystem is the
// privacy-correct default (a screenshot may hold a bank balance), so the inline
// path is the one the shell is expected to use.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace b64
{
inline bool decode(const std::string &in, std::vector<uint8_t> &out)
{
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z')
            return c - 'A';
        if (c >= 'a' && c <= 'z')
            return c - 'a' + 26;
        if (c >= '0' && c <= '9')
            return c - '0' + 52;
        if (c == '+')
            return 62;
        if (c == '/')
            return 63;
        return -1; // whitespace, padding and anything else
    };

    out.clear();
    out.reserve(in.size() * 3 / 4);

    int bits = 0;      // accumulated bits
    int count = 0;     // how many 6-bit groups are buffered
    uint32_t acc = 0;
    for (char c : in)
    {
        if (c == '=')
            break;
        const int v = value(c);
        if (v < 0)
            continue; // skip whitespace and newlines
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        ++count;
        if (bits >= 8)
        {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
        }
    }
    // A valid stream has count % 4 in {0,2,3}; 1 leftover group is malformed.
    return (count % 4) != 1;
}

// Encode raw bytes to standard base64 (with '=' padding). Used to hand a JPEG
// crop to an image-analysis backend (Google Vision wants image.content base64).
inline std::string encode(const uint8_t *data, size_t len)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((len + 2) / 3 * 4);

    size_t i = 0;
    for (; i + 3 <= len; i += 3)
    {
        const uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out.push_back(tbl[(n >> 18) & 0x3F]);
        out.push_back(tbl[(n >> 12) & 0x3F]);
        out.push_back(tbl[(n >> 6) & 0x3F]);
        out.push_back(tbl[n & 0x3F]);
    }
    if (i < len) // 1 or 2 bytes left
    {
        const bool two   = (i + 1 < len);
        const uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                           (two ? static_cast<uint32_t>(data[i + 1]) << 8 : 0u);
        out.push_back(tbl[(n >> 18) & 0x3F]);
        out.push_back(tbl[(n >> 12) & 0x3F]);
        out.push_back(two ? tbl[(n >> 6) & 0x3F] : '=');
        out.push_back('=');
    }
    return out;
}

inline std::string encode(const std::vector<uint8_t> &in)
{
    return encode(in.data(), in.size());
}
} // namespace b64
