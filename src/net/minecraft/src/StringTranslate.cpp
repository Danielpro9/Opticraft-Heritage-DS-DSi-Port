#include "Achievement.h"
#include <cstring>
#include "StringTranslate.h"

#include "GameResources.h"
#include "platform/Log.h"
#include <algorithm>
#include <memory>

#if defined(DSI_NTR_BUILD)
void CompactLangTable::clear()
{
    std::string().swap(blob);
    std::vector<unsigned int>().swap(offsets);
    std::string().swap(pendingBlob);
    std::vector<unsigned int>().swap(pending);
}

void CompactLangTable::put(const std::string &key, const std::string &value)
{
    if (pending.empty() && !offsets.empty())
    {
        // Entries already finished stay underneath the new ones.
        for (unsigned int off : offsets)
        {
            pending.push_back(static_cast<unsigned int>(pendingBlob.size()));
            const char *k = blob.c_str() + off;
            const std::size_t kl = std::strlen(k);
            pendingBlob.append(k, kl + 1);
            const char *v = k + kl + 1;
            pendingBlob.append(v, std::strlen(v) + 1);
        }
        std::string().swap(blob);
        std::vector<unsigned int>().swap(offsets);
    }
    pending.push_back(static_cast<unsigned int>(pendingBlob.size()));
    pendingBlob.append(key.c_str(), key.size() + 1);
    pendingBlob.append(value.c_str(), value.size() + 1);
}

void CompactLangTable::finish()
{
    if (pending.empty())
        return;
    const char *base = pendingBlob.c_str();
    // By key, then by put() order, so the last of equal keys ends each run.
    std::sort(pending.begin(), pending.end(), [base](unsigned int a, unsigned int b) {
        const int c = std::strcmp(base + a, base + b);
        return c != 0 ? c < 0 : a < b;
    });
    std::size_t bytes = 0, count = 0;
    for (std::size_t i = 0; i < pending.size(); ++i)
    {
        if (i + 1 < pending.size() && std::strcmp(base + pending[i], base + pending[i + 1]) == 0)
            continue;
        const char *k = base + pending[i];
        const std::size_t kl = std::strlen(k);
        bytes += kl + 1 + std::strlen(k + kl + 1) + 1;
        ++count;
    }
    blob.clear();
    blob.reserve(bytes);
    offsets.clear();
    offsets.reserve(count);
    for (std::size_t i = 0; i < pending.size(); ++i)
    {
        if (i + 1 < pending.size() && std::strcmp(base + pending[i], base + pending[i + 1]) == 0)
            continue;
        const char *k = base + pending[i];
        const std::size_t kl = std::strlen(k);
        offsets.push_back(static_cast<unsigned int>(blob.size()));
        blob.append(k, kl + 1);
        const char *v = k + kl + 1;
        blob.append(v, std::strlen(v) + 1);
    }
    std::string().swap(pendingBlob);
    std::vector<unsigned int>().swap(pending);
}

const char *CompactLangTable::find(const std::string &key) const
{
    const char *base = blob.c_str();
    std::size_t lo = 0, hi = offsets.size();
    while (lo < hi)
    {
        const std::size_t mid = (lo + hi) / 2;
        const int c = std::strcmp(base + offsets[mid], key.c_str());
        if (c == 0)
        {
            const char *k = base + offsets[mid];
            return k + std::strlen(k) + 1;
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return nullptr;
}

const char *CompactLangTable::valueAt(std::size_t i) const
{
    const char *k = blob.c_str() + offsets[i];
    return k + std::strlen(k) + 1;
}
#endif

namespace
{
std::unique_ptr<std::istream> openLanguageResource(const std::string &path)
{
    return GameResources::open(path);
}

bool hasCodepointAtLeast256(const std::string &text)
{
    for (std::size_t i = 0; i < text.size();)
    {
        unsigned char c = (unsigned char)text[i];
        unsigned int codepoint = 0;
        std::size_t length = 1;
        if (c < 0x80)
        {
            codepoint = c;
        }
        else if ((c & 0xe0) == 0xc0 && i + 1 < text.size())
        {
            codepoint = ((c & 0x1f) << 6) | ((unsigned char)text[i + 1] & 0x3f);
            length = 2;
        }
        else if ((c & 0xf0) == 0xe0 && i + 2 < text.size())
        {
            codepoint = ((c & 0x0f) << 12) | (((unsigned char)text[i + 1] & 0x3f) << 6)
                      | ((unsigned char)text[i + 2] & 0x3f);
            length = 3;
        }
        else if ((c & 0xf8) == 0xf0 && i + 3 < text.size())
        {
            codepoint = ((c & 0x07) << 18) | (((unsigned char)text[i + 1] & 0x3f) << 12)
                      | (((unsigned char)text[i + 2] & 0x3f) << 6)
                      | ((unsigned char)text[i + 3] & 0x3f);
            length = 4;
        }
        else
        {
            codepoint = 0x100;
        }
        if (codepoint >= 0x100)
            return true;
        i += length;
    }
    return false;
}

#ifdef PS2_PLATFORM
// Whole-file version of hasCodepointAtLeast256: true only if every value in
// the file (key=value lines; keys are always plain-ASCII identifiers, so
// only values are worth checking) stays inside codepoints 0..255. A missing
// or unreadable file returns false -- exclude rather than guess.
bool languageFileIsLatin1Only(const std::string &path)
{
    std::unique_ptr<std::istream> owned = openLanguageResource(path);
    std::istream *input = owned.get();
    if (input == nullptr || !(*input))
        return false;

    std::string line;
    while (std::getline(*input, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        if (hasCodepointAtLeast256(line))
            return false;
    }
    return true;
}
#endif
}

StringTranslate *StringTranslate::instance = nullptr;

StringTranslate::StringTranslate()
    : currentLanguage()
    , unicode(false)
{
    loadLanguageList();
    setLanguage("en_US");
}

StringTranslate *StringTranslate::getInstance()
{
    if (instance == nullptr)
        instance = new StringTranslate();
    return instance;
}

const std::map<std::string, std::string> &StringTranslate::getLanguageList() const
{
    return languageList;
}

void StringTranslate::filterToLatinLanguagesOnPs2()
{
#ifdef PS2_PLATFORM
    if (latinFiltered)
        return;
    latinFiltered = true;

    for (auto it = languageList.begin(); it != languageList.end(); )
    {
        // en_US is always ASCII by construction (it's the mandatory fallback
        // loaded first in setLanguage()); skip the redundant file read.
        if (it->first == "en_US" || languageFileIsLatin1Only("/lang/" + it->first + ".lang"))
            ++it;
        else
            it = languageList.erase(it);
    }

    if (languageList.find("en_US") == languageList.end())
        languageList["en_US"] = "English (US)";
#endif
}

bool StringTranslate::isLatin1SafeLanguageOnPs2(const std::string &language)
{
#ifdef PS2_PLATFORM
    if (language == "en_US")
        return true;
    return languageFileIsLatin1Only("/lang/" + language + ".lang");
#else
    (void)language;
    return true;
#endif
}

void StringTranslate::loadLanguageList()
{
    languageList.clear();
    std::unique_ptr<std::istream> owned = openLanguageResource("/lang/languages.txt");
    std::istream *input = owned.get();
    if (input != nullptr)
    {
        std::string line;
        while (std::getline(*input, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            std::size_t equals = line.find('=');
            if (equals == std::string::npos)
                continue;
            std::string key = trim(line.substr(0, equals));
            std::string value = trim(line.substr(equals + 1));
            if (!key.empty() && !value.empty())
                languageList[key] = value;
        }
    }
    if (languageList.empty())
        languageList["en_US"] = "English (US)";
}

void StringTranslate::setLanguage(const std::string &language)
{
    if (language == currentLanguage && !translateTable.empty())
        return;

#if defined(DSI_NTR_BUILD)
    CompactLangTable previous = translateTable;
#else
    std::map<std::string, std::string> previous = translateTable;
#endif
    std::string previousLanguage = currentLanguage;
    translateTable.clear();

    bool englishLoaded = loadLanguageFile("/lang/en_US.lang");

    // ???? why if it doesn't exists
    //loadLanguageFile("/lang/stats_US.lang");

    if (!englishLoaded && !previous.empty())
        translateTable = previous;

    if (language != "en_US")
    {
        if (!loadLanguageFile("/lang/" + language + ".lang"))
        {
            if (!previous.empty())
            {
                translateTable = previous;
                currentLanguage = previousLanguage;
                updateUnicodeFlag();
                return;
            }
        }
    }

    currentLanguage = language;
    updateUnicodeFlag();
    Achievement::retranslateAll();
}

const std::string &StringTranslate::getCurrentLanguage() const
{
    return currentLanguage;
}

bool StringTranslate::isUnicode() const
{
    return unicode;
}

bool StringTranslate::isBidirectional(const std::string &language)
{
    return language == "ar_SA" || language == "he_IL";
}

std::string StringTranslate::translateKey(const std::string &s)
{
#if defined(DSI_NTR_BUILD)
    const char *value = translateTable.find(s);
    return value != nullptr ? std::string(value) : s;
#else
    auto it = translateTable.find(s);
    return it != translateTable.end() ? it->second : s;
#endif
}

std::string StringTranslate::translateKeyFormat(const std::string &s, const std::vector<std::string> &args)
{
    std::string result = translateKey(s);
    std::size_t sequentialArg = 0;
    std::size_t searchFrom = 0;
    while (sequentialArg < args.size())
    {
        std::size_t pos = result.find("%s", searchFrom);
        if (pos == std::string::npos)
            break;
        result.replace(pos, 2, args[sequentialArg]);
        searchFrom = pos + args[sequentialArg].length();
        ++sequentialArg;
    }

    for (std::size_t i = 0; i < args.size(); ++i)
    {
        std::string token = "%" + std::to_string(i + 1) + "$s";
        std::size_t pos = 0;
        while ((pos = result.find(token, pos)) != std::string::npos)
        {
            result.replace(pos, token.length(), args[i]);
            pos += args[i].length();
        }
    }
    return result;
}

std::string StringTranslate::translateKeyFormat(const std::string &s, const std::string &arg)
{
    return translateKeyFormat(s, std::vector<std::string>{arg});
}

std::string StringTranslate::translateKeyFormat(const std::string &s, const char *arg)
{
    return translateKeyFormat(s, std::vector<std::string>{arg != nullptr ? arg : ""});
}

std::string StringTranslate::translateNamedKey(const std::string &s)
{
#if defined(DSI_NTR_BUILD)
    const char *value = translateTable.find(s + ".name");
    return value != nullptr ? std::string(value) : std::string();
#else
    auto it = translateTable.find(s + ".name");
    return it != translateTable.end() ? it->second : "";
#endif
}

bool StringTranslate::loadLanguageFile(const std::string &path)
{
    std::unique_ptr<std::istream> owned = openLanguageResource(path);
    std::istream *input = owned.get();
    if (input == nullptr || !(*input))
    {
#ifdef PS2_PLATFORM
        MC_LOG_DEBUG("ps2", "language missing: %s\n", path.c_str());
#endif
        return false;
    }

    std::string line;
    while (std::getline(*input, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        std::size_t equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        std::string key = trim(line.substr(0, equals));
#if defined(DSI_NTR_BUILD)
        // Plain DS: a third of the keys belong to screens this build does not
        // have (achievements, statistics, servers, demo) or to rarely seen text;
        // each costs ~100 bytes of the 4 MB.
#if defined(DSI_NTR_NET)
        // The "net" ROM keeps the multiplayer screens' text.
        static const char *const kSkipped[] = {"stat.", "enchantment.", "demo.", "potion."};
#else
        static const char *const kSkipped[] = {"stat.", "enchantment.", "demo.", "multiplayer.",
            "selectServer.", "addServer.", "disconnect.", "potion."};
#endif
        bool skipped = false;
        for (const char *prefix : kSkipped)
            if (key.compare(0, std::strlen(prefix), prefix) == 0)
            {
                skipped = true;
                break;
            }
        if (skipped)
            continue;
#endif
#if defined(DSI_NTR_BUILD)
        translateTable.put(key, trim(line.substr(equals + 1)));
#else
        translateTable[key] = trim(line.substr(equals + 1));
#endif
    }
#if defined(DSI_NTR_BUILD)
    translateTable.finish();
#endif
    return true;
}

std::string StringTranslate::trim(const std::string &s)
{
    std::size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return "";
    std::size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

void StringTranslate::updateUnicodeFlag()
{
    unicode = false;
#if defined(DSI_NTR_BUILD)
    for (std::size_t i = 0; i < translateTable.size(); ++i)
    {
        if (hasCodepointAtLeast256(std::string(translateTable.valueAt(i))))
        {
            unicode = true;
            break;
        }
    }
#else
    for (const auto &entry : translateTable)
    {
        if (hasCodepointAtLeast256(entry.second))
        {
            unicode = true;
            break;
        }
    }
#endif
}
