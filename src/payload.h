// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Reading what a caller sent. nlohmann's value() throws when the payload is not
// an object or a field is not of the type asked for, and nothing between a bus
// callback and the main loop catches: one call with "[]" or {"text":5} would
// end the service. These never throw: a field of the wrong type is a field
// that is not there.

#pragma once

#include <cmath>
#include <string>

#include <nlohmann/json.hpp>

namespace payload
{
// The payload as an object. False if it is not JSON, or JSON but no object.
// No text at all is an empty object, as the bus sends for "{}".
inline bool parse(const char *text, nlohmann::json &out)
{
    if (!text || !*text)
    {
        out = nlohmann::json::object();
        return true;
    }
    out = nlohmann::json::parse(text, nullptr, false);
    return out.is_object();
}

inline std::string text(const nlohmann::json &j, const char *key, const char *fallback = "")
{
    if (!j.is_object())
        return fallback;
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string(fallback);
}

inline bool flag(const nlohmann::json &j, const char *key, bool fallback = false)
{
    if (!j.is_object())
        return fallback;
    const auto it = j.find(key);
    return it != j.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

// A whole number, for a place or a size in a picture. Kept within a million
// either way, which no picture reaches: a rectangle of such numbers can be
// added up without running over.
inline int number(const nlohmann::json &j, const char *key, int fallback = 0)
{
    constexpr double kMost = 1000000.0;
    if (!j.is_object())
        return fallback;
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number())
        return fallback;
    const double value = it->get<double>();
    if (!std::isfinite(value))
        return fallback;
    return static_cast<int>(value < -kMost ? -kMost : value > kMost ? kMost : value);
}
} // namespace payload
