// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Finds the QR codes in a picture, and what is in them. On the device, by
// ZBar: a code's link is shown without anything having been sent anywhere.

#pragma once

#include <string>
#include <vector>

#include <opencv2/core.hpp>

struct FoundCode
{
    std::string text;
    cv::Rect box; // in the coordinates of the image that was handed in
};

// The codes in a decoded BGR image, or in that region of it when roi is not
// empty. Light on dark codes are found too.
std::vector<FoundCode> readCodes(const cv::Mat &bgr, const cv::Rect &roi = cv::Rect());
