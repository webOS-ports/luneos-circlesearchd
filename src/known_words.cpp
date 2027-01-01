// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford

#include "known_words.h"

#include <algorithm>
#include <list>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <glib.h>
#include <hunspell/hunspell.h>

namespace
{
// A dictionary is a few megabytes open, and the shell asks about one text in
// one language after another: enough for those it asks about most.
constexpr size_t kOpenDictionaries = 4;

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

// The dictionary of the files that start with base, opened once and then
// kept, the last used first. Null if it cannot be opened. To be called and
// used with the mutex held: a Hunhandle is not for two threads at once.
std::mutex dictionaryMutex;
std::list<std::pair<std::string, Dictionary>> kept;

Hunhandle *dictionaryAt(const std::string &base)
{
    const auto found = std::find_if(kept.begin(), kept.end(),
                                    [&base](const std::pair<std::string, Dictionary> &entry) { return entry.first == base; });
    if (found != kept.end())
    {
        kept.splice(kept.begin(), kept, found);
        return kept.front().second.get();
    }
    Dictionary dictionary(Hunspell_create((base + ".aff").c_str(), (base + ".dic").c_str()));
    if (!dictionary)
        return nullptr;
    kept.emplace_front(base, std::move(dictionary));
    if (kept.size() > kOpenDictionaries)
        kept.pop_back();
    return kept.front().second.get();
}

// word, which is UTF-8, in Latin-1. False if it has a letter that Latin-1 lacks.
bool toLatin1(const std::string &word, std::string &out)
{
    out.clear();
    for (const char *at = word.c_str(); *at; at = g_utf8_next_char(at))
    {
        const gunichar c = g_utf8_get_char(at);
        if (c > 0xFF)
            return false;
        out += static_cast<char>(c);
    }
    return true;
}

bool spells(Hunhandle *dictionary, const std::string &word)
{
    const char *encoding = Hunspell_get_dic_encoding(dictionary);
    if (g_ascii_strcasecmp(encoding, "UTF-8") == 0)
        return Hunspell_spell(dictionary, word.c_str()) != 0;
    // What a dictionary is in that does not say: done here, as an image need
    // not have the converter for it, and then no word of it was ever known.
    if (g_ascii_strcasecmp(encoding, "ISO8859-1") == 0 || g_ascii_strcasecmp(encoding, "ISO-8859-1") == 0)
    {
        std::string latin1;
        return toLatin1(word, latin1) && Hunspell_spell(dictionary, latin1.c_str()) != 0;
    }
    std::unique_ptr<gchar, decltype(&g_free)> converted(
        g_convert(word.c_str(), -1, encoding, "UTF-8", nullptr, nullptr, nullptr), g_free);
    return converted && Hunspell_spell(dictionary, converted.get()) != 0;
}
} // namespace

bool knownWords(const std::string &text, const std::string &language, const std::string &dictionaries)
{
    if (language.size() != 2 || !g_ascii_isalpha(language[0]) || !g_ascii_isalpha(language[1]))
        return false;
    const std::vector<std::string> words = wordsOf(text);
    if (words.empty())
        return false;

    const std::lock_guard<std::mutex> lock(dictionaryMutex);
    for (const std::string &name : dictionariesFor(language))
    {
        const std::string base = dictionaries + name;
        if (!g_file_test((base + ".dic").c_str(), G_FILE_TEST_EXISTS))
            continue;
        Hunhandle *dictionary = dictionaryAt(base);
        bool all              = dictionary != nullptr;
        for (const std::string &word : words)
            all = all && spells(dictionary, word);
        if (all)
            return true;
    }
    return false;
}

bool dictionariesOpen()
{
    const std::lock_guard<std::mutex> lock(dictionaryMutex);
    return !kept.empty();
}

void closeDictionaries()
{
    const std::lock_guard<std::mutex> lock(dictionaryMutex);
    kept.clear();
}
