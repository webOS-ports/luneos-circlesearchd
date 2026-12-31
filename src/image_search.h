// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford
//
// Image search without a key: hands the JPEG of a circled region to the upload
// form of a search engine the user picked, and says what the browser is to
// open for the results. None of these is a documented interface, so any may
// stop working. The picture leaves the device, so the shell only asks for this
// for a tap on its button.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ImageSearchEngine
{
    enum class Upload
    {
        File,   // the browser sends the form, with the picture as a file
        Base64, // the browser sends the form, with the picture as base64 text
        Yandex, // sent from here; the reply names the results page
    };

    const char *id;   // what the circleSearchImageEngine preference holds
    const char *name; // shown to the user
    Upload upload;
    const char *action; // the form's address
    const char *field;  // the form's field for the picture
    const char *terms;  // goes after action, before search words to go with the
                        // picture; null if it takes none
};

// The engines to pick from; the first is the default.
const std::vector<ImageSearchEngine> &imageSearchEngines();

struct ImageSearchResult
{
    bool ok = false;
    std::string errorText;
    std::string url;
    bool isPage = false; // url is our own page: see removeImageSearchPage()
    unsigned page = 0;   // which one, if so
};

// May block on the network - run off the main loop. An unknown engine id is
// the default engine. terms are words to go with the picture, or empty; an
// engine that takes none leaves them out.
ImageSearchResult startImageSearch(const std::string &engineId, const std::vector<uint8_t> &jpeg,
                                   const std::string &terms);

// To be called once the browser has had time to read the page, with the page
// of the result: a later search writes its own page in the same place, and
// that one is then left alone.
void removeImageSearchPage(unsigned page);
// Whatever page there is, for when the service stops.
void removeImageSearchPage();
