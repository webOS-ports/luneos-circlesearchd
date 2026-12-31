// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "ocr_engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <future>

#include <malloc.h>

#include <glib.h>
#include <opencv2/imgproc.hpp>
#include <tesseract/baseapi.h>
#include <tesseract/ocrclass.h>
#include <tesseract/publictypes.h>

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

// --- text that is not level ----------------------------------------------

constexpr int kAngleSize       = 640;  // the longer side of what the angle is looked for in
constexpr int kLetterSize      = 80;   // at that size
constexpr double kLevel        = 4.0;  // degrees Tesseract reads well as they are
constexpr double kLeastLines   = 2.0;  // how far lines of text stand out from the other directions
constexpr double kClearLines   = 8.0;
constexpr double kMuchUnread   = 0.35; // of what could be text
constexpr float kTurnedSure    = 60.0f;
constexpr int kMaxTurnedSide   = 2200;

bool isSure(const OcrWord &word)
{
    const auto letters = std::count_if(word.text.begin(), word.text.end(),
                                       [](unsigned char c) { return c >= 0x80 || std::isalnum(c); });
    return word.confidence >= kTurnedSure && letters >= 3 && 2 * letters > static_cast<long>(word.text.size());
}

// How much of it is words: what is nonsense is short and unsure
double sense(const std::vector<OcrWord> &words)
{
    double sum = 0;
    for (const OcrWord &word : words)
        if (isSure(word))
            sum += word.text.size() * (word.confidence - 40.0);
    return sum;
}

// How much the rows of ink, turned by angle, differ from one to the next: most
// where they are lines of text and the gaps between them
double rowContrast(const std::vector<cv::Point2f> &ink, double angle, std::vector<float> &rows)
{
    const double s = std::sin(angle * CV_PI / 180), c = std::cos(angle * CV_PI / 180);
    std::fill(rows.begin(), rows.end(), 0.0f);
    const float middle = rows.size() / 2.0f;
    for (const cv::Point2f &p : ink)
        rows[static_cast<size_t>(middle - p.x * s + p.y * c)] += 1;
    double sum = 0;
    for (size_t i = 2; i < rows.size(); ++i)
        sum += (rows[i] - rows[i - 2]) * (rows[i] - rows[i - 2]);
    return sum;
}

// The direction of the lines of text, in degrees clockwise from level, from -90
// to 90, and how much they stand out. strength is 0 if there is little to go by;
// left is how much of all that could be text is not in leaveOut.
double lineAngle(const cv::Mat &gray, const std::vector<cv::Rect> &leaveOut, double &strength, double &left)
{
    strength = left = 0;
    const double scale = std::min(1.0, static_cast<double>(kAngleSize) / std::max(gray.cols, gray.rows));
    cv::Mat small, background, contrast;
    cv::resize(gray, small, cv::Size(), scale, scale, cv::INTER_AREA);
    if (std::min(small.cols, small.rows) < 16)
        return 0;
    cv::medianBlur(small, background, 15);
    cv::absdiff(small, background, contrast);
    const int all = cv::countNonZero(contrast > kLeastContrast);
    for (const cv::Rect &r : leaveOut)
        cv::rectangle(contrast, cv::Rect(static_cast<int>(r.x * scale) - 1, static_cast<int>(r.y * scale) - 1,
                                         static_cast<int>(r.width * scale) + 3, static_cast<int>(r.height * scale) + 3),
                      cv::Scalar(0), cv::FILLED);
    // Only what is the size of a letter or a short word: the edges of bars and
    // pictures are lines as well, and mostly level.
    cv::Mat labels, stats, middles;
    cv::connectedComponentsWithStats(contrast > kLeastContrast, labels, stats, middles);
    std::vector<cv::Point2f> ink;
    for (int y = 0; y < contrast.rows; ++y)
        for (int x = 0; x < contrast.cols; ++x)
        {
            const int label = labels.at<int>(y, x);
            if (label > 0 && stats.at<int>(label, cv::CC_STAT_AREA) >= 4
                && std::max(stats.at<int>(label, cv::CC_STAT_WIDTH), stats.at<int>(label, cv::CC_STAT_HEIGHT)) <= kLetterSize)
                ink.emplace_back(x - contrast.cols / 2.0f, y - contrast.rows / 2.0f);
        }
    left = static_cast<double>(ink.size()) / std::max(1, all);
    if (ink.size() < 150)
        return 0;

    std::vector<float> rows(static_cast<size_t>(std::hypot(contrast.cols, contrast.rows)) + 4);
    std::vector<double> scores;
    double best = 0, bestScore = -1;
    for (int angle = -90; angle < 90; angle += 2)
    {
        scores.push_back(rowContrast(ink, angle, rows));
        if (scores.back() > bestScore)
        {
            bestScore = scores.back();
            best      = angle;
        }
    }
    for (double angle = best - 1.5, middle = best; angle <= middle + 1.5; angle += 0.5)
    {
        const double score = rowContrast(ink, angle, rows);
        if (score > bestScore)
        {
            bestScore = score;
            best      = angle;
        }
    }
    std::nth_element(scores.begin(), scores.begin() + scores.size() / 2, scores.end());
    strength = bestScore / std::max(1.0, scores[scores.size() / 2]);
    return best;
}

cv::Point2d turnedAbout(const cv::Point2d &p, double angle)
{
    const double s = std::sin(angle * CV_PI / 180), c = std::cos(angle * CV_PI / 180);
    return {p.x * c - p.y * s, p.x * s + p.y * c};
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
    return true;
}

tesseract::TessBaseAPI *OcrEngine::alongside(std::unique_ptr<tesseract::TessBaseAPI> &mine)
{
    if (!mine)
        mine = open(dataDir_, languages_);
    return mine.get();
}

void OcrEngine::trim()
{
    if (!warm())
        return;
    for (auto *engine : {&plainApi_, &brightApi_})
        if (*engine)
        {
            (*engine)->End();
            engine->reset();
        }
    // Or the allocator keeps most of it for the next time
    malloc_trim(0);
}

std::string textOf(const std::vector<OcrWord> &words)
{
    std::string text;
    const OcrWord *before = nullptr;
    for (const OcrWord &word : words)
    {
        if (before)
        {
            // Two that are turned alike are compared as they are turned back,
            // where their line is level; one that is turned and one that is
            // not, or not alike, are not on one line.
            const bool alike = word.angle == before->angle;
            const cv::Rect a = before->angle != 0 ? before->turned : boxOf(*before);
            const cv::Rect b = word.angle != 0 ? word.turned : boxOf(word);
            text += alike && b.x > a.x && b.y < a.y + a.height ? ' ' : '\n';
        }
        text += word.text;
        before = &word;
    }
    return text;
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
    cv::Mat plain, bright, plainGray;
    if (region.channels() == 1)
        plain = plainGray = region;
    else
    {
        cv::cvtColor(region, plain, cv::COLOR_BGR2GRAY);
        plainGray = plain;
        cv::Mat channel;
        cv::extractChannel(region, bright, 0);
        for (int i = 1; i < 3; ++i)
        {
            cv::extractChannel(region, channel, i);
            cv::max(bright, channel, bright);
        }
    }
    std::vector<OcrWord> plainWords, brightWords;
    // The engines are opened here, one after the other, and not each by the
    // thread that reads with it: opening two at once is not known to be safe.
    const auto readAlongside = [this, &area](std::unique_ptr<tesseract::TessBaseAPI> &engine, cv::Mat &image,
                                             std::vector<OcrWord> &words) {
        tesseract::TessBaseAPI *api = image.empty() ? nullptr : alongside(engine);
        if (!api)
            return std::future<bool>();
        // Not a region one pixel wide: half of that is no picture at all
        if (image.rows >= kPhotoHalfFrom && image.cols >= 2)
            cv::resize(image, image, cv::Size(), 0.5, 0.5, cv::INTER_AREA);
        return std::async(std::launch::async, [api, &image, &area, &words]() {
            return read(*api, image, tesseract::PSM_SPARSE_TEXT, area, words);
        });
    };
    std::future<bool> plainRead  = readAlongside(plainApi_, plain, plainWords);
    std::future<bool> brightRead = readAlongside(brightApi_, bright, brightWords);

    // A region is a closer look at a line or a label, often in a frame, which
    // page layout analysis takes for a picture.
    const bool ok = read(*api_, preprocess(region),
                         area.size() == bgr.size() ? tesseract::PSM_AUTO : tesseract::PSM_SPARSE_TEXT,
                         area, out.words);
    if (plainRead.valid() && plainRead.get())
        combine(out.words, plainWords);
    if (brightRead.valid() && brightRead.get())
        combine(out.words, brightWords);
    readTurned(plainGray, area, out.words);
    if (!ok && out.words.empty())
    {
        out.errorText = "recognition failed";
        return out;
    }

    out.text     = textOf(out.words);
    out.language = languages_;
    out.ok       = true;
    return out;
}

void OcrEngine::readTurned(const cv::Mat &gray, const cv::Rect &area, std::vector<OcrWord> &words)
{
    std::vector<cv::Rect> known;
    for (const OcrWord &word : words)
        if (isSure(word))
            known.push_back(boxOf(word) - area.tl());
    double strength = 0, left = 0;
    const double lines = lineAngle(gray, known, strength, left);
    g_debug("lines at %.1f degrees, %.2f, %.2f left of %zu", lines, strength, left, known.size());
    if (strength < kLeastLines)
        return;
    // Level lines are upside down only where many of them could not be read
    if (std::abs(lines) < kLevel && (left < kMuchUnread || strength < kClearLines))
        return;

    // A grey picture was read by one engine only so far, and this takes both
    if (!alongside(plainApi_) || !alongside(brightApi_))
        return;

    // Turned back to level, with all of it still in the picture
    const double scale = std::min(1.0, kMaxTurnedSide / std::hypot(gray.cols, gray.rows));
    cv::Mat turn = cv::getRotationMatrix2D(cv::Point2f(gray.cols / 2.0f, gray.rows / 2.0f), lines, scale);
    const double s = std::abs(turn.at<double>(0, 1)), c = std::abs(turn.at<double>(0, 0));
    const cv::Size size(static_cast<int>(gray.rows * s + gray.cols * c), static_cast<int>(gray.rows * c + gray.cols * s));
    turn.at<double>(0, 2) += (size.width - gray.cols) / 2.0;
    turn.at<double>(1, 2) += (size.height - gray.rows) / 2.0;
    cv::Mat level, half;
    cv::warpAffine(gray, level, turn, size, cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::mean(gray));
    cv::resize(level, half, cv::Size(), 0.5, 0.5, cv::INTER_AREA);

    // Which way up it is shows in what can be read: a quick look both ways,
    // which reads large letters best, and then a good one.
    const cv::Rect whole(cv::Point(0, 0), size);
    std::vector<OcrWord> asIs, upsideDown;
    const bool isLevel = std::abs(lines) < kLevel; // was read as it is already
    const auto readBothWays = [&](const cv::Mat &image) {
        std::future<void> other;
        if (!isLevel)
            other = std::async(std::launch::async, [&]() { read(*plainApi_, image, tesseract::PSM_SPARSE_TEXT, whole, asIs); });
        cv::Mat over;
        cv::rotate(image, over, cv::ROTATE_180);
        read(*brightApi_, over, tesseract::PSM_SPARSE_TEXT, whole, upsideDown);
        if (other.valid())
            other.get();
    };
    readBothWays(half);
    level = preprocess(level);
    const bool quick = sense(asIs) + sense(upsideDown) > 0;
    if (!quick)
    {
        asIs.clear();
        upsideDown.clear();
        readBothWays(level);
    }
    const bool isOver = sense(upsideDown) > sense(asIs);
    std::vector<OcrWord> turned = isOver ? upsideDown : asIs;
    if (sense(turned) <= 0)
        return;
    if (quick)
    {
        if (isOver)
            cv::rotate(level, level, cv::ROTATE_180);
        std::vector<OcrWord> close;
        if (read(*api_, level, tesseract::PSM_SPARSE_TEXT, whole, close))
        {
            combine(close, turned);
            turned = std::move(close);
        }
    }
    turned.erase(std::remove_if(turned.begin(), turned.end(), [](const OcrWord &word) {
        return word.confidence < kTurnedSure || !isWord(word.text);
    }), turned.end());

    cv::Mat back;
    cv::invertAffineTransform(turn, back);
    double angle = isOver ? lines + 180 : lines;
    if (angle > 180)
        angle -= 360;
    for (OcrWord &word : turned)
    {
        // Its middle, back in the image; the rest is as it was read
        cv::Point2d middle(word.x + word.w / 2.0, word.y + word.h / 2.0);
        if (isOver)
            middle = cv::Point2d(size.width, size.height) - middle;
        const cv::Mat_<double> at = back * (cv::Mat_<double>(3, 1) << middle.x, middle.y, 1.0);
        const cv::Point2d inImage(at(0) + area.x, at(1) + area.y);
        const cv::Point2d m = turnedAbout(inImage, -angle);
        const double w = word.w / scale, h = word.h / scale;
        word.angle  = angle;
        word.turned = cv::Rect(cvRound(m.x - w / 2), cvRound(m.y - h / 2), cvRound(w), cvRound(h));
        const cv::Rect around = cv::RotatedRect(inImage, cv::Size2f(w, h), static_cast<float>(angle)).boundingRect();
        word.x = around.x;
        word.y = around.y;
        word.w = around.width;
        word.h = around.height;
    }

    // What was read there as level text goes, unless it is as good
    std::vector<OcrWord> kept, there;
    for (const OcrWord &word : words)
    {
        const cv::Point2d m = turnedAbout({word.x + word.w / 2.0, word.y + word.h / 2.0}, -angle);
        const bool covered  = std::any_of(turned.begin(), turned.end(), [&m](const OcrWord &other) {
            const int margin = other.turned.height * 6 / 10;
            return isSure(other) && m.x > other.turned.x - margin && m.x < other.turned.br().x + margin
                   && m.y > other.turned.y - margin && m.y < other.turned.br().y + margin;
        });
        (covered ? there : kept).push_back(word);
    }
    if (sense(there) >= sense(turned))
        return;
    // The level text around it is nonsense seen from here
    const size_t levelWords = kept.size();
    for (const OcrWord &word : turned)
    {
        const bool taken = std::any_of(kept.begin(), kept.begin() + levelWords, [&word](const OcrWord &other) {
            return (isSure(other) || other.confidence >= word.confidence) && (boxOf(word) & boxOf(other)).area() * 2 > std::min(boxOf(word).area(), boxOf(other).area());
        });
        if (!taken)
            kept.push_back(word);
    }
    words = std::move(kept);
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
            // Text on its side, which it can find by itself, is for readTurned()
            tesseract::Orientation orientation;
            tesseract::WritingDirection direction;
            tesseract::TextlineOrder order;
            float deskew = 0;
            it->Orientation(&orientation, &direction, &order, &deskew);
            if (orientation != tesseract::ORIENTATION_PAGE_UP)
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
