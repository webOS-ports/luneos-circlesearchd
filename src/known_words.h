// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford
//
// Whether a text is made of words of one language, by the system's spelling
// dictionaries: for the shell to tell what a word or two are in, where that is
// too little to go by otherwise. Nothing leaves the device.

#pragma once

#include <string>

// language is a two-letter code. False also when there is no dictionary for it.
// dictionaries is where the .aff and .dic files are, with a slash at its end;
// the tests have their own. The last few dictionaries used stay open: opening
// one takes longer than looking words up in it.
bool knownWords(const std::string &text, const std::string &language,
                const std::string &dictionaries = "/usr/share/hunspell/");

// Whether any dictionaries are open, and to close them: they are megabytes
// each, and of no use once nothing has been asked for a while.
bool dictionariesOpen();
void closeDictionaries();
