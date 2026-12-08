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

// curl_easy_escape wrapper that never leaks and copes with a null return.
std::string urlEscape(CURL *curl, const std::string &in)
{
    char *esc = curl_easy_escape(curl, in.c_str(), static_cast<int>(in.size()));
    if (!esc)
        return {};
    std::string out(esc);
    curl_free(esc);
    return out;
}

// Google v2 returns text with a few HTML entities even when format=text (it
// encodes the markup-significant characters). Decode the handful it uses so the
// result is the plain text the user circled, not "it&#39;s".
std::string decodeHtmlEntities(std::string s)
{
    static const std::pair<const char *, const char *> kEntities[] = {
        {"&#39;", "'"}, {"&#34;", "\""}, {"&quot;", "\""}, {"&apos;", "'"},
        {"&lt;", "<"},  {"&gt;", ">"},   {"&amp;", "&"}}; // &amp; last, on purpose
    for (const auto &e : kEntities)
    {
        const std::string from = e.first;
        const std::string to   = e.second;
        for (size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size()))
            s.replace(pos, from.size(), to);
    }
    return s;
}

// POST a prepared request and return the body, filling errorText on transport or
// HTTP failure. headers is consumed (freed) here.
bool httpPost(CURL *curl, const std::string &url, const std::string &payload,
              curl_slist *headers, std::string &response, std::string &errorText)
{
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "luneos-circlesearchd");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    const CURLcode rc = curl_easy_perform(curl);
    long httpCode     = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_slist_free_all(headers);

    if (rc != CURLE_OK)
    {
        errorText = std::string("request failed: ") + curl_easy_strerror(rc);
        return false;
    }
    if (httpCode < 200 || httpCode >= 300)
    {
        // Google returns {"error":{"message":"..."}}; surface it when present.
        std::string detail;
        try
        {
            const json j = json::parse(response);
            if (j.contains("error") && j["error"].is_object())
                detail = j["error"].value("message", "");
        }
        catch (const std::exception &)
        {
        }
        errorText = "translate backend returned HTTP " + std::to_string(httpCode);
        if (!detail.empty())
            errorText += ": " + detail;
        return false;
    }
    return true;
}

TranslateResult translateLibre(CURL *curl, const TranslateConfig &cfg, const std::string &text,
                               const std::string &source, const std::string &target)
{
    TranslateResult out;

    json body{{"q", text},
              {"source", source.empty() ? "auto" : source},
              {"target", target.empty() ? "en" : target},
              {"format", "text"}};
    if (!cfg.apiKey.empty())
        body["api_key"] = cfg.apiKey;
    const std::string payload = body.dump();

    curl_slist *headers = nullptr;
    headers             = curl_slist_append(headers, "Content-Type: application/json");

    std::string response;
    if (!httpPost(curl, cfg.url, payload, headers, response, out.errorText))
        return out;

    try
    {
        const json j       = json::parse(response);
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

TranslateResult translateGoogle(CURL *curl, const TranslateConfig &cfg, const std::string &text,
                                const std::string &source, const std::string &target)
{
    TranslateResult out;
    if (cfg.apiKey.empty())
    {
        out.errorText = "google translate requires an apiKey";
        return out;
    }

    // Key goes in the query string; the rest is a form-encoded POST body. A
    // source of "auto" (or empty) is omitted so Google auto-detects it.
    const std::string sep = cfg.url.find('?') == std::string::npos ? "?" : "&";
    const std::string url = cfg.url + sep + "key=" + urlEscape(curl, cfg.apiKey);

    std::string payload = "q=" + urlEscape(curl, text) +
                          "&target=" + urlEscape(curl, target.empty() ? "en" : target) +
                          "&format=text";
    if (!source.empty() && source != "auto")
        payload += "&source=" + urlEscape(curl, source);

    curl_slist *headers = nullptr;
    headers             = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");

    std::string response;
    if (!httpPost(curl, url, payload, headers, response, out.errorText))
        return out;

    try
    {
        const json j = json::parse(response);
        const json &tr =
            j.at("data").at("translations").at(0); // throws if the shape is wrong
        out.translatedText = decodeHtmlEntities(tr.value("translatedText", ""));
        out.detectedSource = tr.value("detectedSourceLanguage", "");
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

        const std::string provider = j.value("provider", "");
        if (provider == "google")
            cfg.provider = TranslateProvider::Google;
        else if (provider == "libretranslate")
            cfg.provider = TranslateProvider::LibreTranslate;
        else if (cfg.url.find("googleapis.com") != std::string::npos)
            cfg.provider = TranslateProvider::Google; // inferred from the host
        else
            cfg.provider = TranslateProvider::LibreTranslate;
    }
    catch (const std::exception &e)
    {
        g_warning("translate config %s: %s", path.c_str(), e.what());
        return cfg;
    }

    // Google cannot work without a key, so do not advertise it as configured
    // when one is missing - the UI keys its Translate action off this.
    cfg.configured = !cfg.url.empty() &&
                     (cfg.provider != TranslateProvider::Google || !cfg.apiKey.empty());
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

    out = cfg.provider == TranslateProvider::Google
              ? translateGoogle(curl, cfg, text, source, target)
              : translateLibre(curl, cfg, text, source, target);

    curl_easy_cleanup(curl);
    return out;
}
