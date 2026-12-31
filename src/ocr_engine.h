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
    // Text that is not level: how far it is turned clockwise, in degrees, and
    // its box as it is with the image turned back about its top left corner.
    // x, y, w and h are then of the level box around it.
    double angle = 0;
    cv::Rect turned;
};

// The words as one text: a space between two on a line, a new line otherwise.
// Words that are not level are put on lines by how they are when turned back.
std::string textOf(const std::vector<OcrWord> &words);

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

    // Reading takes two more engines than the one init() opens, about 38 MB
    // on a phone. They are opened by the first recognise() that needs them,
    // which takes that one about a third of a second longer.
    // warm() says that there are any, and trim() lets them go again, for when
    // nothing has been read for a while. Same thread as recognise().
    bool warm() const { return plainApi_ != nullptr || brightApi_ != nullptr; }
    void trim();
    const std::string &languages() const { return languages_; }

    // Recognise text in a decoded BGR image. If roi is non-empty it is clamped
    // to the image and only that region is read; word boxes are returned in the
    // coordinates of the original image regardless.
    OcrResult recognise(const cv::Mat &bgr, const cv::Rect &roi = cv::Rect());

private:
    static cv::Mat preprocess(const cv::Mat &bgr);

    // The words in a prepared image, scaled to where they are in area. False
    // if it could not be read.
    static bool read(tesseract::TessBaseAPI &api, const cv::Mat &image, int segMode,
                     const cv::Rect &area, std::vector<OcrWord> &words);

    // The text that is not level, of which words, which were read as if all of
    // it was, have nothing or nonsense: replaces that.
    void readTurned(const cv::Mat &gray, const cv::Rect &area, std::vector<OcrWord> &words);

    // The engine in mine, opened if it is not yet. Null if that fails.
    tesseract::TessBaseAPI *alongside(std::unique_ptr<tesseract::TessBaseAPI> &mine);

    std::unique_ptr<tesseract::TessBaseAPI> api_;
    // These read alongside api_, and are only there while warm()
    std::unique_ptr<tesseract::TessBaseAPI> plainApi_;
    std::unique_ptr<tesseract::TessBaseAPI> brightApi_;
    std::string dataDir_;
    std::string languages_;
};
