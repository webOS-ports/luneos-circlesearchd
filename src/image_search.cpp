// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford

#include "image_search.h"

#include "base64.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <fcntl.h>
#include <mutex>
#include <unistd.h>

using nlohmann::json;

namespace
{
// Not on the media partition: it holds a piece of the screen, and /tmp does
// not outlive a reboot.
constexpr const char *kPagePath = "/tmp/circlesearch-image.html";
constexpr long kTimeoutSeconds  = 20;

// Pages are written on the worker thread and removed by a timer on the main
// loop. The number of the page that is there, 0 for none.
std::mutex pageMutex;
unsigned pageNumber = 0;
unsigned pagesWritten = 0;

// Leaves nothing that means something in an address or in HTML.
std::string percentEncoded(const std::string &text)
{
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : text)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
            out += static_cast<char>(c);
        else
            (((out += '%') += hex[c >> 4]) += hex[c & 15]);
    }
    return out;
}

// A page that sends the form as soon as it is opened. The browser has to be
// the one to send it: Google shows the results only to the session that
// uploaded the picture.
std::string formPage(const ImageSearchEngine &engine, const std::vector<uint8_t> &jpeg, const std::string &terms)
{
    const bool asFile = engine.upload == ImageSearchEngine::Upload::File;
    std::string page =
        "<!DOCTYPE html>\n<meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">"
        "<title>Image Search</title>\n<body style=\"font-family:sans-serif\"><p id=\"state\">Searching\xE2\x80\xA6</p>\n"
        "<form id=\"form\" method=\"post\" enctype=\"multipart/form-data\" action=\"";
    page += engine.action; // from the table below, nothing in it to escape
    if (engine.terms && !terms.empty())
        page += engine.terms + percentEncoded(terms);
    page += "\"><input id=\"image\" hidden type=\"";
    page += asFile ? "file" : "text";
    page += "\" name=\"";
    page += engine.field;
    page += "\"></form>\n<script>\nvar data = \"" + b64::encode(jpeg) + "\";\ntry {\n";
    if (asFile)
        page += "    var text = atob(data), bytes = new Uint8Array(text.length);\n"
                "    for (var i = 0; i < text.length; i++) bytes[i] = text.charCodeAt(i);\n"
                "    var files = new DataTransfer();\n"
                "    files.items.add(new File([bytes], \"image.jpg\", { type: \"image/jpeg\" }));\n"
                "    document.getElementById(\"image\").files = files.files;\n";
    else
        page += "    document.getElementById(\"image\").value = data;\n";
    page += "    document.getElementById(\"form\").submit();\n} catch (e) {\n"
            "    document.getElementById(\"state\").textContent = \"This browser can't search for pictures.\";\n"
            "}\n</script>\n";
    return page;
}

bool writePage(const std::string &page)
{
    // Anyone can write to /tmp: never through a file or link that is there.
    unlink(kPagePath);
    const int fd = open(kPagePath, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;

    size_t done = 0;
    while (done < page.size())
    {
        const ssize_t n = write(fd, page.data() + done, page.size() - done);
        if (n <= 0)
            break;
        done += static_cast<size_t>(n);
    }
    if (close(fd) == 0 && done == page.size())
        return true;
    unlink(kPagePath);
    return false;
}

size_t appendBody(char *data, size_t size, size_t nmemb, void *out)
{
    static_cast<std::string *>(out)->append(data, size * nmemb);
    return size * nmemb;
}

// Yandex answers the upload with an id, good for a results page in any session.
// Its form only works with a script of its own around it.
ImageSearchResult uploadToYandex(const ImageSearchEngine &engine, const std::vector<uint8_t> &jpeg)
{
    ImageSearchResult out;
    CURL *curl = curl_easy_init();
    if (!curl)
    {
        out.errorText = "curl init failed";
        return out;
    }

    curl_mime *form     = curl_mime_init(curl);
    curl_mimepart *part = curl_mime_addpart(form);
    curl_mime_name(part, engine.field);
    curl_mime_filename(part, "image.jpg");
    curl_mime_type(part, "image/jpeg");
    curl_mime_data(part, reinterpret_cast<const char *>(jpeg.data()), jpeg.size());

    std::string body;
    curl_easy_setopt(curl, CURLOPT_URL, engine.action);
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, form);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, appendBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kTimeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "luneos-circlesearchd");
    const CURLcode rc = curl_easy_perform(curl);
    curl_mime_free(form);

    if (rc != CURLE_OK)
        out.errorText = "Image search could not be reached.";
    else
        try
        {
            const json params       = json::parse(body).at("blocks").at(0).at("params");
            const std::string id    = params.at("cbirId").get<std::string>();
            const std::string image = params.at("originalImageUrl").get<std::string>();
            char *idText            = curl_easy_escape(curl, id.c_str(), 0);
            char *imageText         = curl_easy_escape(curl, image.c_str(), 0);
            if (idText && imageText)
            {
                out.url = std::string("https://yandex.com/images/search?rpt=imageview&cbir_id=") + idText + "&url=" + imageText;
                out.ok  = true;
            }
            curl_free(idText);
            curl_free(imageText);
        }
        catch (const json::exception &)
        {
            out.errorText = "Image search did not accept the picture.";
        }
    curl_easy_cleanup(curl);
    return out;
}
} // namespace

const std::vector<ImageSearchEngine> &imageSearchEngines()
{
    using Upload = ImageSearchEngine::Upload;
    static const std::vector<ImageSearchEngine> engines{
        {"google", "Google Lens", Upload::File, "https://lens.google.com/v3/upload?ep=ccm", "encoded_image",
         "&amp;q="},
        {"bing", "Bing", Upload::Base64,
         "https://www.bing.com/images/search?view=detailv2&amp;iss=sbiupload&amp;FORM=SBIHMP&amp;sbisrc=ImgPicker",
         "imageBin", nullptr},
        {"yandex", "Yandex", Upload::Yandex,
         "https://yandex.com/images/touch/search?rpt=imageview&format=json&request="
         "%7B%22blocks%22%3A%5B%7B%22block%22%3A%22cbir-uploader__get-cbir-id%22%7D%5D%7D",
         "upfile", nullptr},
        {"saucenao", "SauceNAO", Upload::File, "https://saucenao.com/search.php", "file", nullptr},
    };
    return engines;
}

ImageSearchResult startImageSearch(const std::string &engineId, const std::vector<uint8_t> &jpeg,
                                   const std::string &terms)
{
    const ImageSearchEngine *engine = &imageSearchEngines().front();
    for (const ImageSearchEngine &e : imageSearchEngines())
        if (engineId == e.id)
            engine = &e;

    if (engine->upload == ImageSearchEngine::Upload::Yandex)
        return uploadToYandex(*engine, jpeg);

    ImageSearchResult out;
    const std::string page = formPage(*engine, jpeg, terms);
    const std::lock_guard<std::mutex> lock(pageMutex);
    out.ok = out.isPage = writePage(page);
    if (out.ok)
    {
        if (++pagesWritten == 0) // 0 is no page
            ++pagesWritten;
        out.page = pageNumber = pagesWritten;
        out.url  = std::string("file://") + kPagePath;
    }
    else
    {
        pageNumber    = 0; // writePage() took the old one away
        out.errorText = "Could not prepare the image search.";
    }
    return out;
}

void removeImageSearchPage(unsigned page)
{
    const std::lock_guard<std::mutex> lock(pageMutex);
    if (page == 0 || page != pageNumber)
        return;
    unlink(kPagePath);
    pageNumber = 0;
}

void removeImageSearchPage()
{
    const std::lock_guard<std::mutex> lock(pageMutex);
    unlink(kPagePath);
    pageNumber = 0;
}
