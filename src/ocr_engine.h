// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// OCR engine: OpenCV pre-processing feeding Tesseract. Accuracy on a phone
// screenshot crop is almost entirely about pre-processing (greyscale, scale up
// small text, binarise), so that lives here rather than being left to Tesseract
// defaults. One engine instance is reused across calls; Tesseract is not
// thread-safe, so the service serialises OCR onto a single worker thread.

#pragma once

#include <memory>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace tesseract
{
class TessBaseAPI;
}

struct OcrWord
{
    std::string text;
    float confidence; // 0..100, as Tesseract reports it
    int x, y, w, h;   // in the coordinates of the image that was handed in
};

struct OcrResult
{
    bool ok = false;
    std::string errorText;
    std::string text;           // full recognised text, newline-joined
    std::string language;       // the traineddata actually used
    std::vector<OcrWord> words; // per-word boxes, in input-image pixels
};

class OcrEngine
{
public:
    OcrEngine();
    ~OcrEngine();

    OcrEngine(const OcrEngine &)            = delete;
    OcrEngine &operator=(const OcrEngine &) = delete;

    // dataDir is the tessdata directory; languages is a Tesseract spec such as
    // "eng" or "eng+jpn". Returns false (and leaves ready() false) if the
    // traineddata is missing.
    bool init(const std::string &dataDir, const std::string &languages);

    bool ready() const { return api_ != nullptr; }
    const std::string &languages() const { return languages_; }

    // Recognise text in a decoded BGR image. If roi is non-empty it is clamped
    // to the image and only that region is read; word boxes are returned in the
    // coordinates of the original image regardless.
    OcrResult recognise(const cv::Mat &bgr, const cv::Rect &roi = cv::Rect());

private:
    static cv::Mat preprocess(const cv::Mat &bgr);

    std::unique_ptr<tesseract::TessBaseAPI> api_;
    std::string dataDir_;
    std::string languages_;
};
