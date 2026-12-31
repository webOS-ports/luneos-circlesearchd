// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// knownWords() against small dictionaries written for the test, so that it
// does not depend on which ones a device has.

#include "known_words.h"

#include <fstream>
#include <string>

#include <glib.h>
#include <glib/gstdio.h>
#include <gtest/gtest.h>

namespace
{
class KnownWords : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        gchar *made = g_dir_make_tmp("circlesearch-words-XXXXXX", nullptr);
        ASSERT_NE(made, nullptr);
        dir = std::string(made) + "/";
        g_free(made);

        write("en_US", "UTF-8", {"hello", "world", "color", "don't", "worry"});
        write("en_GB", "UTF-8", {"hello", "world", "colour"});
        write("fr", "UTF-8", {"bonjour", "monde"});
        // Latin-1, which is also what a dictionary is in that does not say.
        // An image need not be able to convert to it.
        write("de", "ISO8859-1", {"\xFC" "ber", "die", "Br\xFC" "cke"});
        write("nb", "UTF-8", {"hei", "verden"});
        write("nn", "UTF-8", {"heim"});
        // One that takes the system's converter, if it has one
        write("ru", "KOI8-R", {"\xD0\xD2\xC9\xD7\xC5\xD4"});
        for (const char *name : {"aa", "bb", "cc", "dd", "ee", "ff"})
            write(name, "UTF-8", {std::string("word") + name});
    }

    static void TearDownTestSuite()
    {
        GDir *all = g_dir_open(dir.c_str(), 0, nullptr);
        if (!all)
            return;
        while (const gchar *name = g_dir_read_name(all))
            g_remove((dir + name).c_str());
        g_dir_close(all);
        g_rmdir(dir.c_str());
    }

    static void write(const std::string &name, const char *encoding, const std::vector<std::string> &words)
    {
        std::ofstream(dir + name + ".aff") << "SET " << encoding << "\n";
        std::ofstream dic(dir + name + ".dic");
        dic << words.size() << "\n";
        for (const std::string &word : words)
            dic << word << "\n";
    }

    static bool known(const std::string &text, const std::string &language) { return knownWords(text, language, dir); }

    static std::string dir;
};
std::string KnownWords::dir;

TEST_F(KnownWords, TextOfTheLanguageIsKnown)
{
    EXPECT_TRUE(known("hello world", "en"));
    EXPECT_TRUE(known("Bonjour, monde!", "fr"));
    EXPECT_FALSE(known("bonjour monde", "en"));
    EXPECT_FALSE(known("hello bonjour", "en")); // every word, not some
}

TEST_F(KnownWords, EnglishIsEitherSpelling)
{
    EXPECT_TRUE(known("color", "en"));
    EXPECT_TRUE(known("colour", "en"));
    EXPECT_FALSE(known("color colour", "en")); // but of one dictionary
}

TEST_F(KnownWords, NorwegianIsEitherForm)
{
    EXPECT_TRUE(known("hei verden", "no"));
    EXPECT_TRUE(known("heim", "no"));
}

TEST_F(KnownWords, ADictionaryThatIsNotUtf8IsAskedInItsOwnEncoding)
{
    EXPECT_TRUE(known("\xC3\xBC" "ber die Br\xC3\xBC" "cke", "de"));
    // No such letter in that encoding: not a word of it, and no crash
    EXPECT_FALSE(known("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", "de"));
}

TEST_F(KnownWords, ATypographicApostropheIsAPlainOne)
{
    EXPECT_TRUE(known("don\xE2\x80\x99t worry", "en"));
    EXPECT_TRUE(known("don't worry", "en"));
}

// Quotation marks around a word are not part of it
TEST_F(KnownWords, AnApostropheAfterAWordIsNotPartOfIt)
{
    EXPECT_TRUE(known("'hello' world'", "en"));
    EXPECT_TRUE(known("hello\xE2\x80\x99 world\xE2\x80\x99", "en"));
}

// Whether the image can convert to it or not, it is an answer and no crash;
// and a word of another dictionary is not known either way.
TEST_F(KnownWords, AnEncodingTheSystemMayNotHave)
{
    const std::string privet = "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82";
    gchar *converted = g_convert(privet.c_str(), -1, "KOI8-R", "UTF-8", nullptr, nullptr, nullptr);
    EXPECT_EQ(known(privet, "ru"), converted != nullptr);
    g_free(converted);
    EXPECT_FALSE(known("hello", "ru"));
}

TEST_F(KnownWords, WhatIsNoTextOfALanguageIsNotKnown)
{
    EXPECT_FALSE(known("", "en"));
    EXPECT_FALSE(known("   ", "en"));
    EXPECT_FALSE(known("hello 101", "en"));   // a digit
    EXPECT_FALSE(known("ok", "en"));          // too short to say
    EXPECT_FALSE(known("\xff\xfe hello", "en")); // not UTF-8
}

TEST_F(KnownWords, OnlyATwoLetterLanguageIsLookedUp)
{
    for (const char *language : {"", "e", "eng", "..", "./", "e/", "/e", "1n", "en_US"})
        EXPECT_FALSE(known("hello world", language)) << language;
    EXPECT_FALSE(known("hello world", "xx")); // no such dictionary
}

// More languages than are kept open, round and round: each is still right
TEST_F(KnownWords, DictionariesThatWereClosedAgainAreOpenedAgain)
{
    for (int round = 0; round < 3; ++round)
        for (const char *name : {"aa", "bb", "cc", "dd", "ee", "ff"})
        {
            EXPECT_TRUE(known(std::string("word") + name, name)) << name;
            EXPECT_FALSE(known("wordzz", name)) << name;
        }
}

// It is not read again for every call: what the file says later is not seen,
// until the dictionaries are closed, as they are when nothing was asked for a
// while.
TEST_F(KnownWords, ADictionaryIsOpenedOnceAndClosedWhenToldTo)
{
    closeDictionaries();
    EXPECT_FALSE(dictionariesOpen());
    ASSERT_TRUE(known("bonjour monde", "fr"));
    EXPECT_TRUE(dictionariesOpen());

    write("fr", "UTF-8", {"salut"});
    EXPECT_TRUE(known("bonjour monde", "fr"));
    EXPECT_FALSE(known("salut", "fr"));

    closeDictionaries();
    EXPECT_FALSE(dictionariesOpen());
    EXPECT_TRUE(known("salut", "fr"));
    EXPECT_FALSE(known("bonjour monde", "fr"));
    closeDictionaries();
    closeDictionaries(); // with none open
}
} // namespace
