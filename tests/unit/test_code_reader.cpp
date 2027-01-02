// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// Finding QR codes, in a picture drawn for the test.

#include "code_reader.h"

#include <gtest/gtest.h>
#include <opencv2/imgproc.hpp>

namespace
{
const char *const kText = "https://www.example.com/circle/search";
constexpr int kModules  = 29;
const char *const kCode[kModules] = {
    "#######......#..#####.#######",
    "#.....#...##...##...#.#.....#",
    "#.###.#.#.#........##.#.###.#",
    "#.###.#.#.#.#..#.###..#.###.#",
    "#.###.#.##.#.#..#####.#.###.#",
    "#.....#.##.#.###.#..#.#.....#",
    "#######.#.#.#.#.#.#.#.#######",
    "........#..#.#.....#.........",
    "#.#####..##...####....#####..",
    "###........##...#.#######...#",
    "##..###.#...#..####..........",
    "...##.....###.##...##..#.#.#.",
    "##..#########..#.#.#.....##..",
    ".#..##.#..#.###.####..#.#...#",
    "#.##.##...#..####.#.####.##..",
    "#..#.#.#.#####.##...##.##..#.",
    "#.#..####..##.##.#.....#.##..",
    "###......###....#..######.#.#",
    "#.#####.##.##..####..#.#..#..",
    "#..#.#....##..#...#.#..##..#.",
    "#..####....#...###.######.###",
    "........#...###.#.#.#...#####",
    "#######....#.########.#.###..",
    "#.....#.#..#.#..#..##...#....",
    "#.###.#.##.#..#..#..#####.#..",
    "#.###.#.####.#...##....#.####",
    "#.###.#.##.....##....#######.",
    "#.....#...#..####.###.##.#.#.",
    "#######.#..#.###.#.#...####.."};

// The code on a page of its own colour, each module that many pixels wide
cv::Mat page(int module, cv::Point at, cv::Size size = cv::Size(1080, 1920), bool inverted = false)
{
    const cv::Scalar paper = inverted ? cv::Scalar(20, 20, 20) : cv::Scalar(245, 245, 245);
    const cv::Scalar ink   = inverted ? cv::Scalar(235, 235, 235) : cv::Scalar(10, 10, 10);
    cv::Mat picture(size, CV_8UC3, paper);
    for (int y = 0; y < kModules; ++y)
        for (int x = 0; x < kModules; ++x)
            if (kCode[y][x] == '#')
                cv::rectangle(picture, cv::Rect(at.x + x * module, at.y + y * module, module, module), ink, cv::FILLED);
    return picture;
}

void expectAt(const FoundCode &code, cv::Point at, int size, int slack)
{
    EXPECT_NEAR(code.box.x, at.x, slack);
    EXPECT_NEAR(code.box.y, at.y, slack);
    EXPECT_NEAR(code.box.width, size, 2 * slack);
    EXPECT_NEAR(code.box.height, size, 2 * slack);
}
} // namespace

TEST(CodeReader, FindsACodeOnAScreen)
{
    const auto codes = readCodes(page(8, {300, 700}));
    ASSERT_EQ(codes.size(), 1u);
    EXPECT_EQ(codes[0].text, kText);
    expectAt(codes[0], {300, 700}, 8 * kModules, 12);
}

TEST(CodeReader, FindsLightOnDark)
{
    const auto codes = readCodes(page(8, {300, 700}, {1080, 1920}, true));
    ASSERT_EQ(codes.size(), 1u);
    EXPECT_EQ(codes[0].text, kText);
}

TEST(CodeReader, FindsTwo)
{
    cv::Mat picture = page(8, {100, 200});
    page(8, {20, 20}, {400, 400}).copyTo(picture(cv::Rect(500, 1000, 400, 400)));
    EXPECT_EQ(readCodes(picture).size(), 2u);
}

// Where it is comes back in the whole picture, also when it was enlarged
TEST(CodeReader, ReadsARegionOnly)
{
    const cv::Mat picture = page(8, {300, 700});
    EXPECT_TRUE(readCodes(picture, cv::Rect(0, 0, 1080, 500)).empty());
    const auto codes = readCodes(picture, cv::Rect(250, 650, 400, 400));
    ASSERT_EQ(codes.size(), 1u);
    expectAt(codes[0], {300, 700}, 8 * kModules, 12);
}

TEST(CodeReader, FindsASmallCodeInARegion)
{
    const auto codes = readCodes(page(2, {300, 700}), cv::Rect(280, 680, 120, 120));
    ASSERT_EQ(codes.size(), 1u);
    EXPECT_EQ(codes[0].text, kText);
    expectAt(codes[0], {300, 700}, 2 * kModules, 6);
}

TEST(CodeReader, AnyRegionIsSafe)
{
    const cv::Mat picture = page(8, {300, 700});
    for (const cv::Rect &r : {cv::Rect(5000, 5000, 10, 10), cv::Rect(-50, -50, 60, 60), cv::Rect(0, 0, 1, 1900),
                              cv::Rect(0, 0, 1080, 1), cv::Rect(10, 10, -5, 20)})
        EXPECT_NO_THROW(readCodes(picture, r));
    EXPECT_TRUE(readCodes(cv::Mat()).empty());
}

TEST(CodeReader, TextIsNoCode)
{
    cv::Mat picture(1920, 1080, CV_8UC3, cv::Scalar(245, 245, 245));
    for (int i = 0; i < 30; ++i)
        cv::putText(picture, "||| Quick brown foxes #|| 0123456789 |||", {20, 50 + 60 * i}, cv::FONT_HERSHEY_SIMPLEX, 1.2, {10, 10, 10}, 3);
    EXPECT_TRUE(readCodes(picture).empty());
}
