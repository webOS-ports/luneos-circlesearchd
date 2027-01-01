// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// The reading engine on pictures drawn for the test. It needs Tesseract's
// English model, in TESSDATA_PREFIX or /usr/share/tessdata; without it the
// tests that read are skipped.

#include "ocr_engine.h"

#include <algorithm>
#include <cstdlib>
#include <string>

#include <gtest/gtest.h>
#include <opencv2/imgproc.hpp>

namespace
{
const char *const kLines[] = {"Circle Search reads this label", "Quick brown foxes jump over", "seven lazy dogs every morning",
                              "Settings Display Network Sound", "Translate picture search text"};

// Five lines of dark text on a light picture, turned clockwise by angle
cv::Mat textPicture(double angle)
{
    const cv::Scalar paper(245, 245, 245);
    cv::Mat picture(900, 720, CV_8UC3, paper);
    for (int i = 0; i < 5; ++i)
        cv::putText(picture, kLines[i], cv::Point(40, 300 + 60 * i), cv::FONT_HERSHEY_SIMPLEX, 1.0, cv::Scalar(20, 20, 20), 2,
                    cv::LINE_AA);
    if (angle == 0)
        return picture;
    cv::Mat turned;
    cv::warpAffine(picture, turned, cv::getRotationMatrix2D(cv::Point2f(360, 450), -angle, 1.0), picture.size(),
                   cv::INTER_LINEAR, cv::BORDER_CONSTANT, paper);
    return turned;
}

std::string allLines()
{
    std::string text;
    for (const char *line : kLines)
        text += (text.empty() ? "" : "\n") + std::string(line);
    return text;
}

OcrWord word(const char *text, int x, int y, int w = 50, int h = 20)
{
    OcrWord out;
    out.text       = text;
    out.confidence = 90;
    out.x          = x;
    out.y          = y;
    out.w          = w;
    out.h          = h;
    return out;
}

OcrWord turnedWord(const char *text, double angle, const cv::Rect &turned)
{
    OcrWord out = word(text, 0, 0);
    out.angle   = angle;
    out.turned  = turned;
    return out;
}

// --- putting words together, which needs no model -------------------------

TEST(TextOf, WordsOnALineAreApartByASpaceAndLinesByANewLine)
{
    EXPECT_EQ(textOf({}), "");
    EXPECT_EQ(textOf({word("one", 10, 10)}), "one");
    EXPECT_EQ(textOf({word("one", 10, 10), word("two", 70, 12), word("three", 10, 40), word("four", 80, 41)}),
              "one two\nthree four");
}

// Upside down, the level boxes run from right to left and from the bottom up:
// by those every word was a line of its own. Turned back they are in order.
TEST(TextOf, TurnedWordsAreOnLinesAsTheyAreWhenTurnedBack)
{
    std::vector<OcrWord> words{turnedWord("one", 180, cv::Rect(10, 10, 50, 20)), turnedWord("two", 180, cv::Rect(70, 12, 50, 20)),
                               turnedWord("three", 180, cv::Rect(10, 40, 50, 20)), turnedWord("four", 180, cv::Rect(80, 41, 50, 20))};
    // As they are in the picture
    words[0].x = 600, words[0].y = 800;
    words[1].x = 540, words[1].y = 798;
    words[2].x = 600, words[2].y = 770;
    words[3].x = 530, words[3].y = 769;
    EXPECT_EQ(textOf(words), "one two\nthree four");
}

TEST(TextOf, AWordThatIsTurnedIsNotOnTheLineOfOneThatIsNot)
{
    EXPECT_EQ(textOf({word("level", 10, 10), turnedWord("turned", 30, cv::Rect(70, 10, 50, 20))}), "level\nturned");
    EXPECT_EQ(textOf({turnedWord("one", 30, cv::Rect(10, 10, 50, 20)), turnedWord("other", 45, cv::Rect(70, 10, 50, 20))}),
              "one\nother");
}

// --- reading ---------------------------------------------------------------

class Reading : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const char *dir = std::getenv("TESSDATA_PREFIX");
        if (!engine.init(dir ? dir : "/usr/share/tessdata", "eng"))
            GTEST_SKIP() << "no English reading model";
    }

    OcrEngine engine;
};

TEST_F(Reading, LevelTextIsReadLineByLine)
{
    const OcrResult r = engine.recognise(textPicture(0));
    ASSERT_TRUE(r.ok) << r.errorText;
    EXPECT_EQ(r.text, allLines());
    EXPECT_EQ(r.words.size(), 23u);
    for (const OcrWord &w : r.words)
        EXPECT_EQ(w.angle, 0) << w.text;
}

TEST_F(Reading, TheBoxesAreWhereTheWordsAre)
{
    const OcrResult r = engine.recognise(textPicture(0));
    ASSERT_TRUE(r.ok);
    ASSERT_FALSE(r.words.empty());
    EXPECT_EQ(r.words.front().text, "Circle");
    // Drawn from x 40 with its baseline at y 300
    EXPECT_NEAR(r.words.front().x, 40, 12);
    EXPECT_NEAR(r.words.front().y + r.words.front().h, 300, 14);
}

TEST_F(Reading, ARegionIsReadAlone)
{
    // The second line only
    const OcrResult r = engine.recognise(textPicture(0), cv::Rect(20, 325, 680, 50));
    ASSERT_TRUE(r.ok) << r.errorText;
    EXPECT_EQ(r.text, kLines[1]);
    for (const OcrWord &w : r.words)
        EXPECT_TRUE(cv::Rect(20, 325, 680, 50).contains(cv::Point(w.x + w.w / 2, w.y + w.h / 2))) << w.text;
}

TEST_F(Reading, ARegionIsKeptWithinThePicture)
{
    const cv::Mat picture = textPicture(0);
    EXPECT_TRUE(engine.recognise(picture, cv::Rect(-50, -50, 400, 500)).ok);
    EXPECT_TRUE(engine.recognise(picture, cv::Rect(600, 800, 5000, 5000)).ok);
    const OcrResult outside = engine.recognise(picture, cv::Rect(5000, 5000, 10, 10));
    EXPECT_FALSE(outside.ok);
    EXPECT_EQ(outside.errorText, "region is outside the image");
    EXPECT_FALSE(engine.recognise(cv::Mat()).ok);
}

// Half of one pixel is none: a tall region one pixel wide threw in resize(),
// and nothing caught it.
TEST_F(Reading, APictureOfAnyShapeIsReadWithoutThrowing)
{
    const int shapes[][2] = {{1, 1}, {2, 2}, {1, 600}, {600, 1}, {400, 1}, {399, 1}, {800, 2}, {2000, 3}, {3, 2000}, {17, 17}, {401, 401}};
    cv::RNG noise(7);
    for (const auto &shape : shapes)
        for (const int type : {CV_8UC3, CV_8UC1, CV_8UC4})
        {
            cv::Mat picture(shape[0], shape[1], type);
            noise.fill(picture, cv::RNG::UNIFORM, 0, 256);
            OcrResult r;
            EXPECT_NO_THROW(r = engine.recognise(picture)) << shape[0] << " rows, " << shape[1] << " columns, type " << type;
            EXPECT_TRUE(r.ok) << shape[0] << " rows, " << shape[1] << " columns: " << r.errorText;
        }
    // And such a region of a picture that has text
    EXPECT_NO_THROW(engine.recognise(textPicture(0), cv::Rect(100, 100, 1, 700)));
    EXPECT_NO_THROW(engine.recognise(textPicture(15), cv::Rect(100, 0, 1, 900)));
}

TEST_F(Reading, APictureWithNothingOnItHasNoText)
{
    const OcrResult r = engine.recognise(cv::Mat(600, 600, CV_8UC3, cv::Scalar(255, 255, 255)));
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.text, "");
    EXPECT_TRUE(r.words.empty());
}

class Turned : public Reading, public ::testing::WithParamInterface<int>
{
};

TEST_P(Turned, TextThatIsNotLevelIsReadLineByLine)
{
    const OcrResult r = engine.recognise(textPicture(GetParam()));
    ASSERT_TRUE(r.ok) << r.errorText;
    EXPECT_EQ(r.text, allLines());
    ASSERT_EQ(r.words.size(), 23u);
    const cv::Rect picture(0, 0, 720, 900);
    for (const OcrWord &w : r.words)
    {
        EXPECT_NEAR(w.angle, GetParam(), 2.0) << w.text;
        // The level box around it is in the picture, where the word is
        EXPECT_GT((cv::Rect(w.x, w.y, w.w, w.h) & picture).area(), 0) << w.text;
    }
}
INSTANTIATE_TEST_SUITE_P(Angles, Turned, ::testing::Values(8, 15, 45, 135, 180, -30));

// --- the engines that are only there while reading ---------------------------

TEST_F(Reading, TheExtraEnginesComeWithTheFirstReadAndGoWhenTrimmed)
{
    EXPECT_TRUE(engine.ready());
    EXPECT_FALSE(engine.warm());
    engine.trim(); // nothing to let go of yet

    const std::string first = engine.recognise(textPicture(0)).text;
    EXPECT_TRUE(engine.warm());

    engine.trim();
    EXPECT_FALSE(engine.warm());
    EXPECT_TRUE(engine.ready());

    // And reads the same after
    EXPECT_EQ(engine.recognise(textPicture(0)).text, first);
    EXPECT_TRUE(engine.warm());
    EXPECT_EQ(engine.recognise(textPicture(15)).text, first);
}

// A grey picture is read by one of the two extra engines; turned text takes both
TEST_F(Reading, TurnedTextInAGreyPictureIsRead)
{
    cv::Mat grey;
    cv::cvtColor(textPicture(15), grey, cv::COLOR_BGR2GRAY);
    const OcrResult r = engine.recognise(grey);
    ASSERT_TRUE(r.ok) << r.errorText;
    EXPECT_EQ(r.text, allLines());
}

// Opened, read with, closed, over and over, as a day of use does
TEST_F(Reading, OpeningAndClosingOverAndOver)
{
    const std::string expected = allLines();
    for (int i = 0; i < 6; ++i)
    {
        EXPECT_EQ(engine.recognise(textPicture(i % 2 ? 15 : 0)).text, expected) << "round " << i;
        engine.trim();
    }
    OcrEngine other;
    ASSERT_TRUE(other.init(std::getenv("TESSDATA_PREFIX") ? std::getenv("TESSDATA_PREFIX") : "/usr/share/tessdata", "eng"));
    EXPECT_EQ(other.recognise(textPicture(0)).text, expected);
}

TEST(Engine, ThatCouldNotBeOpenedReadsNothing)
{
    OcrEngine engine;
    EXPECT_FALSE(engine.init("/nonexistent/tessdata", "eng"));
    EXPECT_FALSE(engine.ready());
    EXPECT_FALSE(engine.warm());
    engine.trim();
    const OcrResult r = engine.recognise(textPicture(0));
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.errorText, "");
}
} // namespace
