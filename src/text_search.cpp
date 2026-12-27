// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford

#include "text_search.h"

const std::vector<TextSearchEngine> &textSearchEngines()
{
    static const std::vector<TextSearchEngine> engines{
        {"duckduckgo", "DuckDuckGo", "https://duckduckgo.com/?q=#{searchTerms}"},
        {"justtype", "Same as Just Type", ""},
        {"bing", "Bing", "https://www.bing.com/search?q=#{searchTerms}"},
        {"brave", "Brave", "https://search.brave.com/search?q=#{searchTerms}"},
        {"ecosia", "Ecosia", "https://www.ecosia.org/search?q=#{searchTerms}"},
        {"google", "Google", "https://www.google.com/search?q=#{searchTerms}"},
        {"mojeek", "Mojeek", "https://www.mojeek.com/search?q=#{searchTerms}"},
        {"qwant", "Qwant", "https://www.qwant.com/?q=#{searchTerms}"},
        {"startpage", "Startpage", "https://www.startpage.com/do/search?q=#{searchTerms}"},
        {"wikipedia", "Wikipedia", "https://en.wikipedia.org/w/index.php?search=#{searchTerms}"},
        {"yahoo", "Yahoo", "https://search.yahoo.com/search?p=#{searchTerms}"},
        {"yandex", "Yandex", "https://yandex.com/search/?text=#{searchTerms}"},
    };
    return engines;
}
