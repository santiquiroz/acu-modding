#include "ControlLine.h"

#include <sstream>

namespace
{
bool StartsWith(const std::string& word, const char* prefix)
{
    const std::string head = prefix;
    return word.compare(0, head.size(), head) == 0;
}

bool IsMenuWord(const std::string& word)
{
    return word == "on" || word == "off" || word == "framegen" || word == "nr" || word == "nr_small"
        || StartsWith(word, "sharp=") || StartsWith(word, "nr_reuse=") || StartsWith(word, "nr_int=")
        || StartsWith(word, "nr_rej=") || StartsWith(word, "nr_tmp=");
}

bool Contains(const std::vector<std::string>& words, const std::string& word)
{
    for (const std::string& kept : words)
    {
        if (kept == word)
        {
            return true;
        }
    }
    return false;
}
}

namespace ControlLine
{
std::vector<std::string> Split(const std::string& text)
{
    std::vector<std::string> words;
    std::istringstream stream(text);
    for (std::string word; stream >> word;)
    {
        words.push_back(word);
    }
    return words;
}

bool IsEnabled(const std::vector<std::string>& words)
{
    if (words.empty())
    {
        return false;
    }
    return !Contains(words, "off");
}

std::string Compose(const std::vector<std::string>& existing, const Choice& choice)
{
    std::ostringstream out;
    out << (choice.enabled ? "on" : "off");
    std::vector<std::string> kept;
    if (existing.empty())
    {
        kept.push_back("jitter");
        kept.push_back("hudless");
    }
    else
    {
        for (const std::string& word : existing)
        {
            if (!IsMenuWord(word) && !Contains(kept, word))
            {
                kept.push_back(word);
            }
        }
    }
    for (const std::string& word : kept)
    {
        out << " " << word;
    }
    if (choice.framegen)
    {
        out << " framegen";
    }
    out << " sharp=" << choice.sharpness;
    if (choice.neural)
    {
        out << " nr";
    }
    if (choice.neuralSmall)
    {
        out << " nr_small";
    }
    out << " nr_reuse=" << choice.neuralReuse;
    out << " nr_int=" << choice.neuralIntensity;
    out << " nr_rej=" << choice.neuralReject;
    out << " nr_tmp=" << choice.neuralTemporal;
    return out.str();
}
}
