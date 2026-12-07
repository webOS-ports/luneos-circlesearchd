// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Translation backend client. The only backend for now is LibreTranslate (FOSS,
// self-hostable), reached over its POST /translate JSON API. The endpoint and
// optional api key come from a config file the user sets in Settings - nothing
// is sent anywhere until the user has pointed this at an instance they chose,
// which keeps the "nothing leaves the device unless you turn it on" promise.
//
// Deliberately a thin, replaceable client: object/visual search will be a second
// backend behind the same idea, so the service can grow an identifyImage method
// without this file changing.

#pragma once

#include <string>

struct TranslateConfig
{
    std::string url;    // e.g. "https://libretranslate.example/translate"
    std::string apiKey; // optional
    bool configured = false;
};

// Loads {"url": "...", "apiKey": "..."} from path. Missing file is not an error:
// it yields configured=false, and translate() then refuses cleanly.
TranslateConfig loadTranslateConfig(const std::string &path);

struct TranslateResult
{
    bool ok = false;
    std::string errorText;
    std::string translatedText;
    std::string detectedSource; // language code LibreTranslate detected, if any
};

// Blocking HTTP call - run it off the main loop. source may be "auto".
TranslateResult translateText(const TranslateConfig &cfg, const std::string &text,
                              const std::string &source, const std::string &target);
