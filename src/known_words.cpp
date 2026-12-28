// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford

#include "known_words.h"

#include <memory>
#include <vector>

#include <glib.h>
#include <hunspell/hunspell.h>

namespace
{
constexpr char kDictionaries[] = "/usr/share/hunspell/";

struct Closer
{
    void operator()(Hunhandle *dictionary) const { Hunspell_destroy(dictionary); }
};
using Dictionary = std::unique_ptr<Hunhandle, Closer>;

// Where the file is not called after the language alone
std::vector<std::string> dictionariesFor(const std::string &language)
{
    if (language == "en")
        return {"en_US", "en_GB"};
    if (language == "no")
        return {"nb", "nn"};
    return {language};
}

// The words without the marks around them. None at all when one has a digit in
// it, which makes it no word of any language.
std::vector<std::string> wordsOf(const std::string &text)
{
    std::vector<std::string> words;
    std::string word;
    size_t letters = 0;
    const auto done = [&]
    {
        while (!word.empty() && word.back() == '\'')
            word.pop_back();
        if (!word.empty())
            words.push_back(word);
        word.clear();
    };

    if (!g_utf8_validate(text.c_str(), -1, nullptr))
        return {};
    for (const char *at = text.c_str(); *at; at = g_utf8_next_char(at))
    {
        const gunichar c = g_utf8_get_char(at);
        if (g_unichar_isdigit(c))
            return {};
        if (g_unichar_isalpha(c) || g_unichar_ismark(c) || (!word.empty() && (c == '\'' || c == 0x2019)))
        {
            word += c == 0x2019 ? std::string("'") : std::string(at, g_utf8_next_char(at) - at);
            letters += g_unichar_isalpha(c);
        }
        else
            done();
    }
    done();
    // A letter or two is an abbreviation as often as a word
    return letters >= 3 ? words : std::vector<std::string>();
}

bool spells(Hunhandle *dictionary, const std::string &word)
{
    const char *encoding = Hunspell_get_dic_encoding(dictionary);
    std::unique_ptr<gchar, decltype(&g_free)> converted(
        g_convert(word.c_str(), -1, encoding, "UTF-8", nullptr, nullptr, nullptr), g_free);
    return converted && Hunspell_spell(dictionary, converted.get()) != 0;
}
} // namespace

bool knownWords(const std::string &text, const std::string &language)
{
    if (language.size() != 2 || !g_ascii_isalpha(language[0]) || !g_ascii_isalpha(language[1]))
        return false;
    const std::vector<std::string> words = wordsOf(text);
    if (words.empty())
        return false;

    for (const std::string &name : dictionariesFor(language))
    {
        const std::string base = kDictionaries + name;
        if (!g_file_test((base + ".dic").c_str(), G_FILE_TEST_EXISTS))
            continue;
        const Dictionary dictionary(Hunspell_create((base + ".aff").c_str(), (base + ".dic").c_str()));
        bool all = dictionary != nullptr;
        for (const std::string &word : words)
            all = all && spells(dictionary.get(), word);
        if (all)
            return true;
    }
    return false;
}
