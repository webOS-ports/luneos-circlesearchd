// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// A bus callback has nothing around it that catches. Whatever a caller sends,
// reading it must not throw.

#include "payload.h"

#include <cmath>

#include <gtest/gtest.h>

using json = nlohmann::json;

TEST(Payload, AnObjectIsRead)
{
    json j;
    ASSERT_TRUE(payload::parse(R"({"text":"hello","deleteAfter":true,"x":12})", j));
    EXPECT_EQ(payload::text(j, "text"), "hello");
    EXPECT_TRUE(payload::flag(j, "deleteAfter"));
    EXPECT_EQ(payload::number(j, "x"), 12);
}

TEST(Payload, NoTextIsAnEmptyObject)
{
    json j;
    EXPECT_TRUE(payload::parse(nullptr, j));
    EXPECT_TRUE(j.is_object());
    EXPECT_TRUE(payload::parse("", j));
    EXPECT_TRUE(j.is_object());
    EXPECT_TRUE(payload::parse("{}", j));
    EXPECT_EQ(payload::text(j, "text", "none"), "none");
}

TEST(Payload, WhatIsNoObjectIsRefused)
{
    json j;
    for (const char *text : {"[]", "[1,2]", "\"x\"", "5", "true", "null"})
    {
        EXPECT_FALSE(payload::parse(text, j)) << text;
        EXPECT_FALSE(j.is_discarded()) << text; // it is JSON, only no object
    }
}

TEST(Payload, WhatIsNoJsonIsRefused)
{
    json j;
    for (const char *text : {"{", "{\"text\":}", "hello", "{\"a\":\"\xff\"}"})
    {
        EXPECT_FALSE(payload::parse(text, j)) << text;
        EXPECT_TRUE(j.is_discarded()) << text;
    }
}

// value() throws type_error.302 for each of these
TEST(Payload, AFieldOfTheWrongTypeIsAFieldThatIsNotThere)
{
    json j;
    ASSERT_TRUE(payload::parse(R"({"text":5,"engine":null,"path":["a"],"flag":"true","x":"12","y":{}})", j));
    EXPECT_NO_THROW({
        EXPECT_EQ(payload::text(j, "text"), "");
        EXPECT_EQ(payload::text(j, "engine", "google"), "google");
        EXPECT_EQ(payload::text(j, "path"), "");
        EXPECT_FALSE(payload::flag(j, "flag"));
        EXPECT_TRUE(payload::flag(j, "flag", true));
        EXPECT_EQ(payload::number(j, "x"), 0);
        EXPECT_EQ(payload::number(j, "y", 7), 7);
    });
}

// And type_error.306 for these, which parse() refuses but a nested field can be
TEST(Payload, ReadingFromWhatIsNoObjectGivesTheFallback)
{
    for (const json &j : {json::array(), json("x"), json(5), json(nullptr), json()})
        EXPECT_NO_THROW({
            EXPECT_EQ(payload::text(j, "text", "none"), "none");
            EXPECT_TRUE(payload::flag(j, "flag", true));
            EXPECT_EQ(payload::number(j, "x", 3), 3);
        });
}

// A rectangle is added up; numbers that run over an int would be undefined
TEST(Payload, ANumberStaysWithinWhatAPictureCanBe)
{
    json j;
    ASSERT_TRUE(payload::parse(R"({"big":1e300,"small":-1e300,"long":99999999999999,"half":12.9,"minus":-3.5})", j));
    EXPECT_EQ(payload::number(j, "big"), 1000000);
    EXPECT_EQ(payload::number(j, "small"), -1000000);
    EXPECT_EQ(payload::number(j, "long"), 1000000);
    EXPECT_EQ(payload::number(j, "half"), 12);
    EXPECT_EQ(payload::number(j, "minus"), -3);

    // Not from a payload, which cannot hold them, but a number all the same
    const json odd{{"nan", std::nan("")}, {"inf", HUGE_VAL}};
    EXPECT_EQ(payload::number(odd, "nan", 5), 5);
    EXPECT_EQ(payload::number(odd, "inf", 5), 5);
}
