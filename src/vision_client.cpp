// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "vision_client.h"

#include "base64.h"

#include <ctime>
#include <fstream>
#include <mutex>

#include <curl/curl.h>
#include <glib.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/pem.h>

using json = nlohmann::json;

namespace
{
constexpr long kTimeoutSeconds         = 20;
constexpr const char *kDefaultEndpoint = "https://vision.googleapis.com/v1/images:annotate";
constexpr const char *kDefaultTokenUri = "https://oauth2.googleapis.com/token";
constexpr const char *kScope           = "https://www.googleapis.com/auth/cloud-vision";

size_t writeToString(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *out            = static_cast<std::string *>(userdata);
    const size_t written = size * nmemb;
    out->append(ptr, written);
    return written;
}

std::string urlEscape(CURL *curl, const std::string &in)
{
    char *esc = curl_easy_escape(curl, in.c_str(), static_cast<int>(in.size()));
    if (!esc)
        return {};
    std::string out(esc);
    curl_free(esc);
    return out;
}

// base64url without padding, as JWT wants.
std::string base64url(const std::string &in)
{
    std::string s =
        b64::encode(reinterpret_cast<const uint8_t *>(in.data()), in.size());
    for (char &c : s)
    {
        if (c == '+')
            c = '-';
        else if (c == '/')
            c = '_';
    }
    const size_t pad = s.find('=');
    if (pad != std::string::npos)
        s.erase(pad);
    return s;
}

// RS256 sign (RSA-SHA256, PKCS#1 v1.5) with an OpenSSL EVP private key (PEM).
bool signRS256(const std::string &pem, const std::string &msg, std::string &sigOut,
               std::string &errorText)
{
    BIO *bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    if (!bio)
    {
        errorText = "openssl BIO alloc failed";
        return false;
    }
    EVP_PKEY *pkey = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!pkey)
    {
        errorText = "service-account private key is not valid PEM";
        return false;
    }

    bool ok          = false;
    EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
    if (mdctx && EVP_DigestSignInit(mdctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
        EVP_DigestSignUpdate(mdctx, msg.data(), msg.size()) == 1)
    {
        size_t len = 0;
        if (EVP_DigestSignFinal(mdctx, nullptr, &len) == 1)
        {
            std::vector<unsigned char> sig(len);
            if (EVP_DigestSignFinal(mdctx, sig.data(), &len) == 1)
            {
                sigOut.assign(reinterpret_cast<char *>(sig.data()), len);
                ok = true;
            }
        }
    }
    if (mdctx)
        EVP_MD_CTX_free(mdctx);
    EVP_PKEY_free(pkey);
    if (!ok)
        errorText = "JWT signing failed";
    return ok;
}

// POST a prepared request and return the body, filling errorText on failure.
// headers is consumed (freed) here.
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
        std::string detail;
        try
        {
            const json j = json::parse(response);
            if (j.contains("error"))
            {
                if (j["error"].is_object())
                    detail = j["error"].value("message", "");
                else if (j["error"].is_string())
                    detail = j["error"].get<std::string>() + ": " +
                             j.value("error_description", "");
            }
        }
        catch (const std::exception &)
        {
        }
        errorText = "vision backend returned HTTP " + std::to_string(httpCode);
        if (!detail.empty())
            errorText += ": " + detail;
        return false;
    }
    return true;
}

// Cached OAuth access token for the service account (worker thread only touches
// it, but guard anyway). Returns a bearer token or fills errorText.
std::string fetchAccessToken(const VisionConfig &cfg, std::string &errorText)
{
    static std::mutex mtx;
    static std::string cachedToken;
    static time_t cachedExpiry = 0;

    std::lock_guard<std::mutex> lock(mtx);
    const time_t now = time(nullptr);
    if (!cachedToken.empty() && now < cachedExpiry - 60)
        return cachedToken;

    const std::string header = R"({"alg":"RS256","typ":"JWT"})";
    const json claims{{"iss", cfg.saClientEmail},
                      {"scope", kScope},
                      {"aud", cfg.saTokenUri},
                      {"iat", static_cast<int64_t>(now)},
                      {"exp", static_cast<int64_t>(now + 3600)}};
    const std::string signingInput = base64url(header) + "." + base64url(claims.dump());

    std::string sig;
    if (!signRS256(cfg.saPrivateKey, signingInput, sig, errorText))
        return {};
    const std::string assertion = signingInput + "." + base64url(sig);

    CURL *curl = curl_easy_init();
    if (!curl)
    {
        errorText = "curl init failed";
        return {};
    }
    const std::string body =
        "grant_type=" + urlEscape(curl, "urn:ietf:params:oauth:grant-type:jwt-bearer") +
        "&assertion=" + urlEscape(curl, assertion);

    curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");

    std::string response;
    const bool ok = httpPost(curl, cfg.saTokenUri, body, headers, response, errorText);
    curl_easy_cleanup(curl);
    if (!ok)
        return {};

    try
    {
        const json j      = json::parse(response);
        cachedToken       = j.value("access_token", "");
        const int expires = j.value("expires_in", 3600);
        cachedExpiry      = now + expires;
    }
    catch (const std::exception &e)
    {
        errorText = std::string("bad token response: ") + e.what();
        return {};
    }
    if (cachedToken.empty())
    {
        errorText = "token endpoint returned no access_token";
        return {};
    }
    return cachedToken;
}
} // namespace

VisionConfig loadVisionConfig(const std::string &path)
{
    VisionConfig cfg;
    cfg.endpoint = kDefaultEndpoint;

    std::ifstream in(path);
    if (!in)
        return cfg; // configured=false

    try
    {
        json j;
        in >> j;

        if (j.contains("private_key") && j.contains("client_email"))
        {
            cfg.auth          = VisionAuth::ServiceAccount;
            cfg.saClientEmail = j.value("client_email", "");
            cfg.saPrivateKey  = j.value("private_key", "");
            cfg.saTokenUri    = j.value("token_uri", kDefaultTokenUri);
            cfg.configured    = !cfg.saClientEmail.empty() && !cfg.saPrivateKey.empty();
        }
        else
        {
            cfg.auth   = VisionAuth::ApiKey;
            cfg.apiKey = j.value("apiKey", "");
            if (!j.value("url", "").empty())
                cfg.endpoint = j.value("url", cfg.endpoint);
            cfg.configured = !cfg.apiKey.empty();
        }
    }
    catch (const std::exception &e)
    {
        g_warning("vision config %s: %s", path.c_str(), e.what());
        cfg.configured = false;
    }
    return cfg;
}

VisionResult identifyImage(const VisionConfig &cfg, const std::vector<uint8_t> &jpeg)
{
    VisionResult out;
    if (!cfg.configured)
    {
        out.errorText = "vision backend not configured";
        return out;
    }
    if (jpeg.empty())
    {
        out.errorText = "nothing to identify";
        return out;
    }

    // Decide auth: a bearer token (service account) or an ?key= URL (API key).
    std::string url = cfg.endpoint;
    std::string bearer;
    if (cfg.auth == VisionAuth::ServiceAccount)
    {
        bearer = fetchAccessToken(cfg, out.errorText);
        if (bearer.empty())
            return out; // errorText set
    }

    CURL *curl = curl_easy_init();
    if (!curl)
    {
        out.errorText = "curl init failed";
        return out;
    }

    if (cfg.auth == VisionAuth::ApiKey)
    {
        const std::string sep = url.find('?') == std::string::npos ? "?" : "&";
        url += sep + "key=" + urlEscape(curl, cfg.apiKey);
    }

    const json body{
        {"requests",
         json::array({json{
             {"image", {{"content", b64::encode(jpeg)}}},
             {"features",
              json::array({json{{"type", "WEB_DETECTION"}, {"maxResults", 10}},
                           json{{"type", "LABEL_DETECTION"}, {"maxResults", 5}}})}}})}};
    const std::string payload = body.dump();

    curl_slist *headers = nullptr;
    headers             = curl_slist_append(headers, "Content-Type: application/json");
    if (!bearer.empty())
    {
        const std::string auth = "Authorization: Bearer " + bearer;
        headers                = curl_slist_append(headers, auth.c_str());
    }

    std::string response;
    const bool okHttp = httpPost(curl, url, payload, headers, response, out.errorText);
    curl_easy_cleanup(curl);
    if (!okHttp)
        return out;

    try
    {
        const json j  = json::parse(response);
        const json &r = j.at("responses").at(0); // throws if the shape is wrong
        if (r.contains("error") && r["error"].is_object())
        {
            out.errorText = "vision: " + r["error"].value("message", "image not accepted");
            return out;
        }

        if (r.contains("webDetection") && r["webDetection"].is_object())
        {
            const json &wd = r["webDetection"];
            if (wd.contains("bestGuessLabels") && wd["bestGuessLabels"].is_array() &&
                !wd["bestGuessLabels"].empty())
                out.label = wd["bestGuessLabels"][0].value("label", "");

            if (wd.contains("webEntities") && wd["webEntities"].is_array())
                for (const json &e : wd["webEntities"])
                {
                    const std::string d = e.value("description", "");
                    if (!d.empty())
                        out.entities.push_back(d);
                }

            if (wd.contains("visuallySimilarImages") && wd["visuallySimilarImages"].is_array())
                for (const json &im : wd["visuallySimilarImages"])
                {
                    const std::string u = im.value("url", "");
                    if (!u.empty())
                        out.similarImages.push_back(u);
                }

            if (wd.contains("pagesWithMatchingImages") && wd["pagesWithMatchingImages"].is_array())
                for (const json &p : wd["pagesWithMatchingImages"])
                {
                    VisionMatch m;
                    m.title = p.value("pageTitle", "");
                    m.url   = p.value("url", "");
                    if (!m.url.empty())
                        out.pages.push_back(std::move(m));
                }
        }

        // Fall back to the top label annotation when web detection had no guess.
        if (out.label.empty() && !out.entities.empty())
            out.label = out.entities.front();
        if (out.label.empty() && r.contains("labelAnnotations") &&
            r["labelAnnotations"].is_array() && !r["labelAnnotations"].empty())
            out.label = r["labelAnnotations"][0].value("description", "");
    }
    catch (const std::exception &e)
    {
        out.errorText = std::string("bad response from vision backend: ") + e.what();
        return out;
    }

    if (out.label.empty())
    {
        out.errorText = "couldn't identify that";
        return out;
    }
    out.ok = true;
    return out;
}
