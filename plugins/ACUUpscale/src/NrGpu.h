#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace NrGpu
{
// One DXGI adapter (IDXGIFactory1::EnumAdapters1) for the network-GPU pick.
struct Adapter
{
    std::string name;
    uint32_t vendor = 0;
    uint64_t dedicatedBytes = 0;
    uint32_t luidLow = 0;
    int32_t luidHigh = 0;
    bool software = false;
    bool integrated = false;
    uint32_t deviceId = 0;
    uint32_t subsysId = 0;
    uint32_t revision = 0;
    int64_t pciLocation = -1;  // (bus << 8) | (device << 3) | function; -1 when the adapter has no PCI address
};

// An adapter LUID (DXGI_ADAPTER_DESC1::AdapterLuid, its two fields).
struct Luid
{
    uint32_t low = 0;
    int32_t high = 0;
};

// Which GPU runs the network for an `nr_gpu=` word. Empty or `game`: the game's GPU. `other`: among the
// hardware AMD adapters that are not the game's and are not integrated, the one with the most dedicated
// memory; the game's own card under another LUID is never a candidate. Any other text: the first such
// adapter whose description contains it, case-insensitive, `_` standing for a space (integrated adapters
// still match). Nothing matches: the game's GPU.
Luid PickNetworkGpu(const std::vector<Adapter>& adapters, Luid game, const std::string& value);
}
