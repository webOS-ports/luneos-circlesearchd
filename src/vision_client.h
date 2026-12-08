// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Visual-search backend client - the "what is this / find similar" half that
// complements OCR. Given the JPEG of a circled region it asks Google Cloud
// Vision (v1 images:annotate, WEB_DETECTION + LABEL_DETECTION) to identify it
// and (for the richer UI later) find matching images and pages.
//
// Two auth modes, chosen by the config file's shape:
//   * Service account (the usual, because the Vision API often does not offer an
//     API key): the config IS a service-account JSON. The daemon signs a JWT
//     with its private key (RS256) and exchanges it for a short-lived OAuth
//     token, cached until it nears expiry; the token goes in Authorization.
//   * API key: {"apiKey": "..."} - sent as ?key=, like the Google translate
//     backend. Kept as a simple fallback for projects that do offer one.
//
// Nothing is sent anywhere until the user configures a key in Settings, keeping
// the "nothing leaves the device unless you turn it on" promise. Mirrors
// translate_client: a thin, replaceable client behind one method.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

enum class VisionAuth
{
    ApiKey,
    ServiceAccount,
};

struct VisionConfig
{
    std::string endpoint; // images:annotate URL (defaulted)
    VisionAuth auth = VisionAuth::ApiKey;

    // ApiKey mode
    std::string apiKey;

    // ServiceAccount mode (from the service-account JSON)
    std::string saClientEmail;
    std::string saPrivateKey; // PEM
    std::string saTokenUri;   // e.g. https://oauth2.googleapis.com/token

    bool configured = false;
};

// Loads the Vision config from path. The file is either a service-account JSON
// (has "private_key" + "client_email") or {"apiKey": "..."}. A missing file is
// not an error: it yields configured=false and identifyImage() refuses cleanly,
// so the UI never offers an Identify action that is bound to fail.
VisionConfig loadVisionConfig(const std::string &path);

struct VisionMatch
{
    std::string title;
    std::string url;
};

struct VisionResult
{
    bool ok = false;
    std::string errorText;
    std::string label;                      // best guess, e.g. "Eiffel Tower" (Phase 1)
    std::vector<std::string> entities;      // web entity descriptions, best first
    std::vector<std::string> similarImages; // visually-similar image URLs (Phase 2)
    std::vector<VisionMatch> pages;         // pages with matching images (Phase 2)
};

// Blocking HTTP call(s) - run off the main loop. jpeg is the encoded crop.
VisionResult identifyImage(const VisionConfig &cfg, const std::vector<uint8_t> &jpeg);
