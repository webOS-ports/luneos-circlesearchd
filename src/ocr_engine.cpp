// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "ocr_engine.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <future>

#include <glib.h>
#include <opencv2/imgproc.hpp>
#include <tesseract/baseapi.h>
#include <tesseract/ocrclass.h>

namespace
{
// Tesseract's LSTM engine likes roughly 30px-tall text. Screenshot crops are
// often smaller, so scale up (never down) to give it something to work with.
constexpr int kMinWorkHeight = 900;
constexpr double kMaxUpscale = 3.0; // a line of text across the screen is wide
constexpr double kLeastContrast = 24.0; // of 255
constexpr int kMaxWorkHeight = 2600; // don't blow a huge crop up past this
// Reported DPI. Tesseract only uses it as a hint; a sensible value silences its
// "Invalid resolution 0 dpi" warning and nudges heuristics.
constexpr int kSourceDpi = 300;
// Text on photos is large or plain enough at half size, and faster to read.
constexpr int kPhotoHalfFrom = 400; // rows
constexpr float kPhotoConfidence = 70.0f;
constexpr float kMuchSurer       = 10.0f;

std::unique_ptr<tesseract::TessBaseAPI> open(const std::string &dataDir, const std::string &languages)
{
    auto api = std::make_unique<tesseract::TessBaseAPI>();
    // OEM_LSTM_ONLY is the modern engine; the traineddata for it ships in
    // tesseract-lang. Passing the data dir explicitly avoids depending on
    // TESSDATA_PREFIX being exported in the service's environment.
    if (api->Init(dataDir.c_str(), languages.c_str(), tesseract::OEM_LSTM_ONLY) != 0)
        return nullptr;
    return api;
}

cv::Rect boxOf(const OcrWord &word)
{
    return cv::Rect(word.x, word.y, word.w, word.h);
}

bool isWord(const std::string &text)
{
    return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x80 || std::isalnum(c); });
}

// Adds what was read off the plain picture: in place of the words that are
// where it is, if it was read with more confidence than those, and otherwise
// after the last word that is above it or before it on its line.
void combine(std::vector<OcrWord> &words, const std::vector<OcrWord> &plain)
{
    for (const OcrWord &word : plain)
    {
        if (word.confidence < kPhotoConfidence || !isWord(word.text))
            continue;
        const auto there = [&word](const OcrWord &other) {
            const cv::Rect both = boxOf(word) & boxOf(other);
            return both.area() * 5 > std::min(boxOf(word).area(), boxOf(other).area());
        };
        float best = -1;
        cv::Rect covered;
        size_t at = words.size(), after = 0;
        for (size_t i = 0; i < words.size(); ++i)
        {
            const OcrWord &other = words[i];
            if (there(other))
            {
                // A symbol is no match for a word, however sure
                best = std::max(best, isWord(other.text) ? other.confidence : 0.0f);
                at   = std::min(at, i);
                covered |= boxOf(other);
            }
            const bool sameLine = std::abs((other.y + other.h / 2) - (word.y + word.h / 2)) < 0.6 * std::max(other.h, word.h);
            if (sameLine ? other.x < word.x : other.y < word.y)
                after = i + 1;
        }
        if (best >= word.confidence)
            continue;
        // Nor is a part of a word that was read well, such as "us" of "usage"
        if (best > word.confidence - kMuchSurer && word.w < 0.92 * covered.width)
            continue;
        if (best < 0)
            at = after;
        else
            words.erase(std::remove_if(words.begin(), words.end(), there), words.end());
        words.insert(words.begin() + std::min(at, words.size()), word);
    }
}
} // namespace

OcrEngine::OcrEngine()  = default;
OcrEngine::~OcrEngine()
{
    if (api_)
        api_->End();
    if (plainApi_)
        plainApi_->End();
    if (brightApi_)
        brightApi_->End();
}

bool OcrEngine::init(const std::string &dataDir, const std::string &languages)
{
    dataDir_   = dataDir;
    languages_ = languages.empty() ? "eng" : languages;

    api_ = open(dataDir_, languages_);
    if (!api_)
    {
        g_warning("OcrEngine: Tesseract init failed for languages '%s' in '%s'",
                  languages_.c_str(), dataDir_.c_str());
        return false;
    }
    plainApi_  = open(dataDir_, languages_);
    brightApi_ = open(dataDir_, languages_);
    return true;
}

cv::Mat OcrEngine::preprocess(const cv::Mat &bgr)
{
    cv::Mat gray;
    if (bgr.channels() == 1)
        gray = bgr;
    else
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);

    // A screen has light text on dark and dark text on light side by side, and
    // text greyed out so far that one threshold for all of it loses it. So take
    // each pixel's difference from the background around it, either way, and
    // stretch that to the strongest difference nearby: dark text on white. The
    // background is a median over little more than a letter, on a quarter-size
    // copy: any wider, and a heading loses the bar it is on.
    cv::Mat small, background, contrast, strongest;
    cv::resize(gray, small, cv::Size(std::max(1, gray.cols / 4), std::max(1, gray.rows / 4)), 0, 0, cv::INTER_AREA);
    cv::medianBlur(small, background, 9);
    cv::resize(background, background, gray.size(), 0, 0, cv::INTER_LINEAR);
    cv::absdiff(gray, background, contrast);
    cv::resize(contrast, small, small.size(), 0, 0, cv::INTER_AREA);
    cv::dilate(small, strongest, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(25, 9)));
    cv::blur(strongest, strongest, cv::Size(9, 5));
    cv::resize(strongest, strongest, gray.size(), 0, 0, cv::INTER_LINEAR);
    cv::max(strongest, kLeastContrast, strongest); // or noise becomes text
    cv::Mat text;
    cv::divide(contrast, strongest, text, 255.0);
    cv::bitwise_not(text, text);

    // Scale small text up (and very large text down) to a comfortable height,
    // keeping aspect. Cubic up, area down.
    double scale = 1.0;
    if (text.rows < kMinWorkHeight)
        scale = std::min(kMaxUpscale, static_cast<double>(kMinWorkHeight) / std::max(1, text.rows));
    else if (text.rows > kMaxWorkHeight)
        scale = static_cast<double>(kMaxWorkHeight) / text.rows;
    if (scale == 1.0)
        return text;

    cv::Mat scaled;
    cv::resize(text, scaled, cv::Size(), scale, scale, scale > 1.0 ? cv::INTER_CUBIC : cv::INTER_AREA);
    return scaled;
}

OcrResult OcrEngine::recognise(const cv::Mat &bgr, const cv::Rect &roi)
{
    OcrResult out;
    if (!api_)
    {
        out.errorText = "OCR engine not initialised";
        return out;
    }
    if (bgr.empty())
    {
        out.errorText = "empty image";
        return out;
    }

    // Clamp the ROI to the image. An empty ROI means the whole image.
    cv::Rect area(0, 0, bgr.cols, bgr.rows);
    if (roi.area() > 0)
        area &= roi;
    if (area.area() <= 0)
    {
        out.errorText = "region is outside the image";
        return out;
    }

    const cv::Mat region = bgr(area);

    // The contrast that brings out a screen's text makes noise of a photo and
    // hollows out large letters. So the plain picture is read as well, at the
    // same time, for the text in pictures. And once more by the brightest
    // colour of each pixel: in grey, red text on a dark photo is dark as well.
    cv::Mat plain, bright;
    if (region.channels() == 1)
        plain = region;
    else
    {
        cv::cvtColor(region, plain, cv::COLOR_BGR2GRAY);
        cv::Mat channel;
        cv::extractChannel(region, bright, 0);
        for (int i = 1; i < 3; ++i)
        {
            cv::extractChannel(region, channel, i);
            cv::max(bright, channel, bright);
        }
    }
    std::vector<OcrWord> plainWords, brightWords;
    const auto readAlongside = [&area](tesseract::TessBaseAPI *api, cv::Mat &image, std::vector<OcrWord> &words) {
        if (!api || image.empty())
            return std::future<bool>();
        if (image.rows >= kPhotoHalfFrom)
            cv::resize(image, image, cv::Size(), 0.5, 0.5, cv::INTER_AREA);
        return std::async(std::launch::async, [api, &image, &area, &words]() {
            return read(*api, image, tesseract::PSM_SPARSE_TEXT, area, words);
        });
    };
    std::future<bool> plainRead  = readAlongside(plainApi_.get(), plain, plainWords);
    std::future<bool> brightRead = readAlongside(brightApi_.get(), bright, brightWords);

    // A region is a closer look at a line or a label, often in a frame, which
    // page layout analysis takes for a picture.
    const bool ok = read(*api_, preprocess(region),
                         area.size() == bgr.size() ? tesseract::PSM_AUTO : tesseract::PSM_SPARSE_TEXT,
                         area, out.words);
    if (plainRead.valid() && plainRead.get())
        combine(out.words, plainWords);
    if (brightRead.valid() && brightRead.get())
        combine(out.words, brightWords);
    if (!ok && out.words.empty())
    {
        out.errorText = "recognition failed";
        return out;
    }

    const OcrWord *before = nullptr;
    for (const OcrWord &word : out.words)
    {
        if (before)
            out.text += word.x > before->x && word.y < before->y + before->h ? ' ' : '\n';
        out.text += word.text;
        before = &word;
    }
    out.language = languages_;
    out.ok       = true;
    return out;
}

bool OcrEngine::read(tesseract::TessBaseAPI &api, const cv::Mat &image, int segMode,
                     const cv::Rect &area, std::vector<OcrWord> &words)
{
    // Map a box in the prepared image back to original-image pixels.
    const double sx = static_cast<double>(area.width) / std::max(1, image.cols);
    const double sy = static_cast<double>(area.height) / std::max(1, image.rows);

    api.SetImage(image.data, image.cols, image.rows, 1, static_cast<int>(image.step));
    api.SetSourceResolution(kSourceDpi);
    api.SetPageSegMode(static_cast<tesseract::PageSegMode>(segMode));
    if (api.Recognize(nullptr) != 0)
    {
        api.Clear();
        return false;
    }

    const std::unique_ptr<tesseract::ResultIterator> it(api.GetIterator());
    const tesseract::PageIteratorLevel level = tesseract::RIL_WORD;
    if (it)
    {
        do
        {
            std::unique_ptr<char[]> text(it->GetUTF8Text(level));
            if (!text || std::string(text.get()).find_first_not_of(" \t\n") == std::string::npos)
                continue;
            int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            if (!it->BoundingBox(level, &x1, &y1, &x2, &y2))
                continue;
            OcrWord word;
            word.text       = text.get();
            word.confidence = it->Confidence(level);
            word.x          = area.x + static_cast<int>(x1 * sx);
            word.y          = area.y + static_cast<int>(y1 * sy);
            word.w          = static_cast<int>((x2 - x1) * sx);
            word.h          = static_cast<int>((y2 - y1) * sy);
            words.push_back(std::move(word));
        } while (it->Next(level));
    }
    api.Clear();
    return true;
}
