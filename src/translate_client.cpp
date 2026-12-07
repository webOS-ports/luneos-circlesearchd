// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "translate_client.h"

#include <fstream>
#include <sstream>

#include <curl/curl.h>
#include <glib.h>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace
{
constexpr long kTimeoutSeconds = 15;

size_t writeToString(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *out            = static_cast<std::string *>(userdata);
    const size_t written = size * nmemb;
    out->append(ptr, written);
    return written;
}
} // namespace

TranslateConfig loadTranslateConfig(const std::string &path)
{
    TranslateConfig cfg;
    std::ifstream in(path);
    if (!in)
        return cfg; // configured=false

    try
    {
        json j;
        in >> j;
        cfg.url    = j.value("url", "");
        cfg.apiKey = j.value("apiKey", "");
    }
    catch (const std::exception &e)
    {
        g_warning("translate config %s: %s", path.c_str(), e.what());
        return cfg;
    }

    cfg.configured = !cfg.url.empty();
    return cfg;
}

TranslateResult translateText(const TranslateConfig &cfg, const std::string &text,
                              const std::string &source, const std::string &target)
{
    TranslateResult out;
    if (!cfg.configured)
    {
        out.errorText = "translate backend not configured";
        return out;
    }
    if (text.empty())
    {
        out.errorText = "nothing to translate";
        return out;
    }

    CURL *curl = curl_easy_init();
    if (!curl)
    {
        out.errorText = "curl init failed";
        return out;
    }

    json body{{"q", text},
              {"source", source.empty() ? "auto" : source},
              {"target", target.empty() ? "en" : target},
              {"format", "text"}};
    if (!cfg.apiKey.empty())
        body["api_key"] = cfg.apiKey;
    const std::string payload = body.dump();

    std::string response;
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, cfg.url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "luneos-circlesearchd");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    const CURLcode rc = curl_easy_perform(curl);
    long httpCode      = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK)
    {
        out.errorText = std::string("request failed: ") + curl_easy_strerror(rc);
        return out;
    }
    if (httpCode < 200 || httpCode >= 300)
    {
        out.errorText = "translate backend returned HTTP " + std::to_string(httpCode);
        return out;
    }

    try
    {
        const json j      = json::parse(response);
        out.translatedText = j.value("translatedText", "");
        if (j.contains("detectedLanguage") && j["detectedLanguage"].is_object())
            out.detectedSource = j["detectedLanguage"].value("language", "");
    }
    catch (const std::exception &e)
    {
        out.errorText = std::string("bad response from translate backend: ") + e.what();
        return out;
    }

    if (out.translatedText.empty())
    {
        out.errorText = "translate backend returned no text";
        return out;
    }

    out.ok = true;
    return out;
}
