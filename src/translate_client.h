// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Translation backend client. Two backends are supported, chosen by the
// "provider" field of the config (or inferred from the URL):
//
//   * LibreTranslate (FOSS, self-hostable) - POST /translate JSON API.
//   * Google Cloud Translation API v2 - POST form-encoded, API key in the query
//     string. v2 is the only Google version that accepts an API key; v3 needs a
//     service account.
//
// The endpoint and (for Google, required) api key come from a config file the
// user sets in Settings - nothing is sent anywhere until the user has pointed
// this at a backend they chose, which keeps the "nothing leaves the device
// unless you turn it on" promise.
//
// Deliberately a thin, replaceable client: object/visual search will be a second
// backend behind the same idea, so the service can grow an identifyImage method
// without this file changing.

#pragma once

#include <string>

enum class TranslateProvider
{
    LibreTranslate,
    Google,
};

struct TranslateConfig
{
    std::string url;    // LibreTranslate: ".../translate"; Google v2:
                        // "https://translation.googleapis.com/language/translate/v2"
    std::string apiKey; // LibreTranslate: optional; Google: required
    TranslateProvider provider = TranslateProvider::LibreTranslate;
    bool configured = false;
};

// Loads {"url": "...", "apiKey": "...", "provider": "google"|"libretranslate"}
// from path. "provider" is optional: when absent it is inferred from the URL (a
// googleapis.com host means Google, otherwise LibreTranslate). A missing file is
// not an error: it yields configured=false, and translate() then refuses
// cleanly. For Google, configured stays false unless an apiKey is also present,
// so the UI never offers a Translate action that is bound to fail.
TranslateConfig loadTranslateConfig(const std::string &path);

struct TranslateResult
{
    bool ok = false;
    std::string errorText;
    std::string translatedText;
    std::string detectedSource; // source language the backend detected, if any
};

// Blocking HTTP call - run it off the main loop. source may be "auto", which is
// sent to LibreTranslate as "auto" and, for Google, omitted so it auto-detects.
TranslateResult translateText(const TranslateConfig &cfg, const std::string &text,
                              const std::string &source, const std::string &target);
