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
} // namespace b64
