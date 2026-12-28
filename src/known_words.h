// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford
//
// Whether a text is made of words of one language, by the system's spelling
// dictionaries: for the shell to tell what a word or two are in, where that is
// too little to go by otherwise. Nothing leaves the device.

#pragma once

#include <string>

// language is a two-letter code. False also when there is no dictionary for it.
bool knownWords(const std::string &text, const std::string &language);
