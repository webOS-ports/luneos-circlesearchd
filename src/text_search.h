// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford
//
// The search engines for circled text, for the shell to search with and for
// Settings to list, so that the two agree. Only the shell opens them.

#pragma once

#include <vector>

struct TextSearchEngine
{
    const char *id;   // what the circleSearchTextEngine preference holds
    const char *name; // shown to the user
    const char *url;  // #{searchTerms} is the text, as in Just Type's engines;
                      // empty is the engine Just Type uses
};

// The engines to pick from; the first is the default.
const std::vector<TextSearchEngine> &textSearchEngines();
