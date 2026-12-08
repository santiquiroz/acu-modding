#include "NrGpu.h"

#include <cctype>

namespace NrGpu
{
namespace
{
bool IsGame(const Adapter& adapter, Luid game)
{
    return adapter.luidLow == game.low && adapter.luidHigh == game.high;
}

std::string Lower(std::string text)
{
    for (char& c : text)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}
}

Luid PickNetworkGpu(const std::vector<Adapter>& adapters, Luid game, const std::string& value)
{
    const std::string want = Lower(value);
    if (want.empty() || want == "game")
    {
        return game;
    }
    std::vector<const Adapter*> candidates;
    for (const Adapter& adapter : adapters)
    {
        if (!adapter.software && adapter.vendor == 0x1002 && !IsGame(adapter, game))
        {
            candidates.push_back(&adapter);
        }
    }
    if (candidates.empty())
    {
        return game;
    }
    if (want == "other")
    {
        const Adapter* best = candidates.front();
        for (const Adapter* adapter : candidates)
        {
            if (adapter->dedicatedBytes > best->dedicatedBytes)
            {
                best = adapter;
            }
        }
        return Luid{best->luidLow, best->luidHigh};
    }
    std::string needle = want;
    for (char& c : needle)
    {
        if (c == '_')
        {
            c = ' ';
        }
    }
    for (const Adapter* adapter : candidates)
    {
        if (Lower(adapter->name).find(needle) != std::string::npos)
        {
            return Luid{adapter->luidLow, adapter->luidHigh};
        }
    }
    return game;
}
}
