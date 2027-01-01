// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// The page that makes the browser upload a picture. It is written to /tmp,
// where the service writes it: these tests do so too.

#include "image_search.h"
#include "text_search.h"

#include <fstream>
#include <set>
#include <sstream>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>

namespace
{
constexpr const char *kPage = "/tmp/circlesearch-image.html";
const std::vector<uint8_t> kJpeg{0xFF, 0xD8, 0xFF, 0xD9};

std::string pageText()
{
    std::stringstream text;
    text << std::ifstream(kPage).rdbuf();
    return text.str();
}

bool pageIsThere()
{
    return access(kPage, F_OK) == 0;
}

class ImageSearch : public ::testing::Test
{
protected:
    void TearDown() override { removeImageSearchPage(); }
};

TEST_F(ImageSearch, ThePageUploadsToTheEngine)
{
    const ImageSearchResult r = startImageSearch("google", kJpeg, "");
    ASSERT_TRUE(r.ok) << r.errorText;
    EXPECT_TRUE(r.isPage);
    EXPECT_NE(r.page, 0u);
    EXPECT_EQ(r.url, std::string("file://") + kPage);
    const std::string page = pageText();
    EXPECT_NE(page.find("action=\"https://lens.google.com/v3/upload?ep=ccm\""), std::string::npos);
    EXPECT_NE(page.find("name=\"encoded_image\""), std::string::npos);
    EXPECT_NE(page.find("/9j/2Q=="), std::string::npos); // the picture, base64
}

TEST_F(ImageSearch, AnUnknownEngineIsTheDefault)
{
    ASSERT_TRUE(startImageSearch("no-such-engine", kJpeg, "").ok);
    EXPECT_NE(pageText().find("lens.google.com"), std::string::npos);
    ASSERT_TRUE(startImageSearch("", kJpeg, "").ok);
    EXPECT_NE(pageText().find("lens.google.com"), std::string::npos);
}

// The words go into an address inside an attribute inside a page
TEST_F(ImageSearch, SearchWordsCannotBreakOutOfThePage)
{
    ASSERT_TRUE(startImageSearch("google", kJpeg, "\"><script>alert(1)</script> a&b 'c' \xC3\xA9").ok);
    const std::string page = pageText();
    EXPECT_EQ(page.find("<script>alert"), std::string::npos);
    EXPECT_EQ(page.find("a&b"), std::string::npos);
    EXPECT_NE(page.find("&amp;q=%22%3E%3Cscript%3Ealert%281%29%3C%2Fscript%3E%20a%26b%20%27c%27%20%C3%A9\""),
              std::string::npos);
}

TEST_F(ImageSearch, AnEngineThatTakesNoWordsGetsNone)
{
    ASSERT_TRUE(startImageSearch("saucenao", kJpeg, "somewords").ok);
    const std::string page = pageText();
    EXPECT_EQ(page.find("somewords"), std::string::npos);
    EXPECT_NE(page.find("action=\"https://saucenao.com/search.php\""), std::string::npos);
}

// Anyone can make a link in /tmp. It is not written through.
TEST_F(ImageSearch, ALinkThatIsInThePagesPlaceIsNotFollowed)
{
    const std::string victim = std::string("/tmp/circlesearch-test-victim-") + std::to_string(getpid());
    unlink(kPage);
    unlink(victim.c_str());
    ASSERT_EQ(symlink(victim.c_str(), kPage), 0);

    ASSERT_TRUE(startImageSearch("google", kJpeg, "").ok);
    struct stat st{};
    ASSERT_EQ(lstat(kPage, &st), 0);
    EXPECT_TRUE(S_ISREG(st.st_mode));
    EXPECT_NE(access(victim.c_str(), F_OK), 0) << "written through the link";
    unlink(victim.c_str());
}

TEST_F(ImageSearch, ThePageGoesWhenItsTimeIsUp)
{
    const ImageSearchResult r = startImageSearch("google", kJpeg, "");
    ASSERT_TRUE(r.ok);
    removeImageSearchPage(r.page);
    EXPECT_FALSE(pageIsThere());
    removeImageSearchPage(r.page); // and once more does no harm
}

// The timer of one search fires after the next search has written its page
TEST_F(ImageSearch, AnEarlierSearchDoesNotRemoveALaterPage)
{
    const ImageSearchResult first  = startImageSearch("google", kJpeg, "");
    const ImageSearchResult second = startImageSearch("saucenao", kJpeg, "");
    ASSERT_TRUE(first.ok && second.ok);
    EXPECT_NE(first.page, second.page);

    removeImageSearchPage(first.page);
    ASSERT_TRUE(pageIsThere());
    EXPECT_NE(pageText().find("saucenao.com"), std::string::npos);

    removeImageSearchPage(0); // no page at all
    EXPECT_TRUE(pageIsThere());

    removeImageSearchPage(second.page);
    EXPECT_FALSE(pageIsThere());
}

TEST_F(ImageSearch, StoppingRemovesWhateverPageThereIs)
{
    ASSERT_TRUE(startImageSearch("google", kJpeg, "").ok);
    removeImageSearchPage();
    EXPECT_FALSE(pageIsThere());
}

TEST(SearchEngines, EachHasAnIdOfItsOwnAndAName)
{
    std::set<std::string> ids;
    for (const ImageSearchEngine &e : imageSearchEngines())
    {
        EXPECT_TRUE(ids.insert(e.id).second) << e.id;
        EXPECT_STRNE(e.name, "");
        EXPECT_STRNE(e.action, "");
        EXPECT_STRNE(e.field, "");
    }
    EXPECT_STREQ(imageSearchEngines().front().id, "google");

    ids.clear();
    for (const TextSearchEngine &e : textSearchEngines())
    {
        EXPECT_TRUE(ids.insert(e.id).second) << e.id;
        EXPECT_STRNE(e.name, "");
        // Its address takes the text, or it is the engine Just Type uses
        const std::string url = e.url;
        EXPECT_TRUE(url.empty() || url.find("#{searchTerms}") != std::string::npos) << e.id;
        EXPECT_TRUE(url.empty() || url.rfind("https://", 0) == 0) << e.id;
    }
    EXPECT_STREQ(textSearchEngines().front().id, "duckduckgo");
}
} // namespace
