// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "code_reader.h"

#include <algorithm>

#include <opencv2/imgproc.hpp>
#include <zbar.h>

namespace
{
// A region up to this wide and high is read at twice its size as well, when
// nothing was found at its own: a code in a corner of a picture has modules of
// only a pixel or two.
constexpr int kSmall = 800;

std::vector<FoundCode> scan(const cv::Mat &gray)
{
    std::vector<FoundCode> found;

    // ZBar reads the pixels as one block
    const cv::Mat block = gray.isContinuous() ? gray : gray.clone();

    zbar::ImageScanner scanner;
    // QR codes only: the lines of a barcode are found in text and in frames too
    scanner.set_config(zbar::ZBAR_NONE, zbar::ZBAR_CFG_ENABLE, 0);
    scanner.set_config(zbar::ZBAR_QRCODE, zbar::ZBAR_CFG_ENABLE, 1);

    zbar::Image image(block.cols, block.rows, "Y800", block.data, block.total());
    if (scanner.scan(image) <= 0)
        return found;

    for (auto symbol = image.symbol_begin(); symbol != image.symbol_end(); ++symbol)
    {
        const int points = symbol->get_location_size();
        if (symbol->get_data().empty() || points < 1)
            continue;
        int left = block.cols, top = block.rows, right = 0, bottom = 0;
        for (int i = 0; i < points; ++i)
        {
            left   = std::min(left, symbol->get_location_x(i));
            right  = std::max(right, symbol->get_location_x(i));
            top    = std::min(top, symbol->get_location_y(i));
            bottom = std::max(bottom, symbol->get_location_y(i));
        }
        found.push_back({symbol->get_data(), cv::Rect(left, top, right - left + 1, bottom - top + 1)});
    }
    image.set_data(nullptr, 0);
    return found;
}

// Dark on light as they should be, or else the other way around
std::vector<FoundCode> scanBoth(const cv::Mat &gray)
{
    std::vector<FoundCode> found = scan(gray);
    if (found.empty())
    {
        cv::Mat inverted;
        cv::bitwise_not(gray, inverted);
        found = scan(inverted);
    }
    return found;
}
} // namespace

std::vector<FoundCode> readCodes(const cv::Mat &bgr, const cv::Rect &roi)
{
    cv::Rect area(0, 0, bgr.cols, bgr.rows);
    if (roi.width > 0 && roi.height > 0)
        area &= roi;
    if (area.width <= 0 || area.height <= 0)
        return {};

    cv::Mat gray;
    if (bgr.channels() == 1)
        gray = bgr(area);
    else
        cv::cvtColor(bgr(area), gray, cv::COLOR_BGR2GRAY);

    int scale                    = 1;
    std::vector<FoundCode> found = scanBoth(gray);
    if (found.empty() && std::max(area.width, area.height) <= kSmall)
    {
        scale = 2;
        cv::Mat larger;
        cv::resize(gray, larger, cv::Size(), scale, scale, cv::INTER_CUBIC);
        found = scanBoth(larger);
    }

    for (FoundCode &code : found)
    {
        code.box = cv::Rect(code.box.x / scale + area.x, code.box.y / scale + area.y,
                            std::max(1, code.box.width / scale), std::max(1, code.box.height / scale)) &
                   area;
    }
    return found;
}
