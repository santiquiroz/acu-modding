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

bool SamePciIdentity(const Adapter& a, const Adapter& b)
{
    return a.deviceId != 0 && a.vendor == b.vendor && a.deviceId == b.deviceId &&
        a.subsysId == b.subsysId && a.revision == b.revision;
}

// A display driver can list the game's card again under a second LUID with no PCI address.
bool SameCard(const Adapter& a, const Adapter& game)
{
    if (a.luidLow == game.luidLow && a.luidHigh == game.luidHigh)
    {
        return true;
    }
    if (a.pciLocation >= 0 && game.pciLocation >= 0)
    {
        return a.pciLocation == game.pciLocation;
    }
    return SamePciIdentity(a, game);
}

const Adapter* FindByLuid(const std::vector<Adapter>& adapters, Luid luid)
{
    for (const Adapter& adapter : adapters)
    {
        if (adapter.luidLow == luid.low && adapter.luidHigh == luid.high)
        {
            return &adapter;
        }
    }
    return nullptr;
}

bool IsGameCard(const Adapter& a, const Adapter* game, Luid gameLuid)
{
    return game ? SameCard(a, *game) : IsGame(a, gameLuid);
}

std::string Lower(std::string text)
{
    for (char& c : text)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// `other` skips integrated GPUs: on a Radeon iGPU the network compiled for minutes, then crashed the game.
const Adapter* LargestDiscrete(const std::vector<const Adapter*>& candidates)
{
    const Adapter* best = nullptr;
    for (const Adapter* adapter : candidates)
    {
        if (adapter->integrated)
        {
            continue;
        }
        if (!best || adapter->dedicatedBytes > best->dedicatedBytes)
        {
            best = adapter;
        }
    }
    return best;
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
    const Adapter* gameAdapter = FindByLuid(adapters, game);
    for (const Adapter& adapter : adapters)
    {
        if (!adapter.software && adapter.vendor == 0x1002 && !IsGameCard(adapter, gameAdapter, game))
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
        const Adapter* best = LargestDiscrete(candidates);
        if (!best)
        {
            return game;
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
