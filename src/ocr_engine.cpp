// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "ocr_engine.h"

#include <algorithm>

#include <glib.h>
#include <opencv2/imgproc.hpp>
#include <tesseract/baseapi.h>
#include <tesseract/ocrclass.h>

namespace
{
// Tesseract's LSTM engine likes roughly 30px-tall text. Screenshot crops are
// often smaller, so scale up (never down) to give it something to work with.
constexpr int kMinWorkHeight = 900;
constexpr int kMaxWorkHeight = 2600; // don't blow a huge crop up past this
// Reported DPI. Tesseract only uses it as a hint; a sensible value silences its
// "Invalid resolution 0 dpi" warning and nudges heuristics.
constexpr int kSourceDpi = 300;
} // namespace

OcrEngine::OcrEngine()  = default;
OcrEngine::~OcrEngine()
{
    if (api_)
        api_->End();
}

bool OcrEngine::init(const std::string &dataDir, const std::string &languages)
{
    dataDir_   = dataDir;
    languages_ = languages.empty() ? "eng" : languages;

    auto api = std::make_unique<tesseract::TessBaseAPI>();
    // OEM_LSTM_ONLY is the modern engine; the traineddata for it ships in
    // tesseract-lang. Passing the data dir explicitly avoids depending on
    // TESSDATA_PREFIX being exported in the service's environment.
    if (api->Init(dataDir_.c_str(), languages_.c_str(), tesseract::OEM_LSTM_ONLY) != 0)
    {
        g_warning("OcrEngine: Tesseract init failed for languages '%s' in '%s'",
                  languages_.c_str(), dataDir_.c_str());
        return false;
    }
    // A screenshot crop is usually a block or a line of text, not a page.
    api->SetPageSegMode(tesseract::PSM_AUTO);
    api_ = std::move(api);
    return true;
}

cv::Mat OcrEngine::preprocess(const cv::Mat &bgr)
{
    cv::Mat gray;
    if (bgr.channels() == 1)
        gray = bgr;
    else
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);

    // Scale small text up (and very large text down) to a comfortable height,
    // keeping aspect. Cubic up, area down.
    double scale = 1.0;
    if (gray.rows < kMinWorkHeight)
        scale = static_cast<double>(kMinWorkHeight) / std::max(1, gray.rows);
    else if (gray.rows > kMaxWorkHeight)
        scale = static_cast<double>(kMaxWorkHeight) / gray.rows;

    cv::Mat scaled;
    if (scale != 1.0)
        cv::resize(gray, scaled, cv::Size(), scale, scale,
                   scale > 1.0 ? cv::INTER_CUBIC : cv::INTER_AREA);
    else
        scaled = gray;

    // Otsu binarisation. Tesseract does its own thresholding, but giving it a
    // clean bi-level image of upscaled text is consistently better on the
    // low-contrast, anti-aliased text a UI screenshot is made of.
    cv::Mat bw;
    cv::threshold(scaled, bw, 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);

    // Tesseract wants dark text on light. If Otsu left us mostly black, invert.
    if (cv::mean(bw)[0] < 127.0)
        cv::bitwise_not(bw, bw);

    return bw;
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
    cv::Mat prepped       = preprocess(region);

    // Map a box in the pre-processed image back to original-image pixels.
    const double sx = static_cast<double>(region.cols) / std::max(1, prepped.cols);
    const double sy = static_cast<double>(region.rows) / std::max(1, prepped.rows);

    // SetImage copies the pixels, so `prepped` may go out of scope after.
    api_->SetImage(prepped.data, prepped.cols, prepped.rows, 1,
                   static_cast<int>(prepped.step));
    api_->SetSourceResolution(kSourceDpi);

    if (api_->Recognize(nullptr) != 0)
    {
        out.errorText = "recognition failed";
        api_->Clear();
        return out;
    }

    std::unique_ptr<char[]> utf8(api_->GetUTF8Text());
    if (utf8)
    {
        out.text = utf8.get();
        // Trim one trailing newline Tesseract always appends.
        while (!out.text.empty() && (out.text.back() == '\n' || out.text.back() == '\f'))
            out.text.pop_back();
    }

    if (tesseract::ResultIterator *it = api_->GetIterator())
    {
        const tesseract::PageIteratorLevel level = tesseract::RIL_WORD;
        do
        {
            std::unique_ptr<char[]> wordText(it->GetUTF8Text(level));
            if (!wordText || !wordText[0])
                continue;
            int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            if (!it->BoundingBox(level, &x1, &y1, &x2, &y2))
                continue;
            OcrWord word;
            word.text       = wordText.get();
            word.confidence = it->Confidence(level);
            word.x          = area.x + static_cast<int>(x1 * sx);
            word.y          = area.y + static_cast<int>(y1 * sy);
            word.w          = static_cast<int>((x2 - x1) * sx);
            word.h          = static_cast<int>((y2 - y1) * sy);
            out.words.push_back(std::move(word));
        } while (it->Next(level));
    }

    api_->Clear();
    out.language = languages_;
    out.ok       = true;
    return out;
}
