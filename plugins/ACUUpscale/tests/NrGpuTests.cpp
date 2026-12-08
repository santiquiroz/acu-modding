#include "../src/NrGpu.h"

#include <cstdio>
#include <string>
#include <vector>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

bool Same(NrGpu::Luid actual, uint32_t low, int32_t high)
{
    return actual.low == low && actual.high == high;
}

NrGpu::Adapter Gpu(const char* name, uint64_t dedicatedBytes, uint32_t low, int32_t high,
    uint32_t vendor = 0x1002, bool software = false, bool integrated = false)
{
    NrGpu::Adapter adapter;
    adapter.name = name;
    adapter.vendor = vendor;
    adapter.dedicatedBytes = dedicatedBytes;
    adapter.luidLow = low;
    adapter.luidHigh = high;
    adapter.software = software;
    adapter.integrated = integrated;
    return adapter;
}

NrGpu::Adapter Card(const char* name, uint64_t dedicatedBytes, uint32_t low, int32_t high,
    uint32_t deviceId, int64_t pciLocation, uint32_t vendor = 0x1002)
{
    NrGpu::Adapter adapter = Gpu(name, dedicatedBytes, low, high, vendor);
    adapter.deviceId = deviceId;
    adapter.subsysId = 0x2427148c;
    adapter.revision = 200;
    adapter.pciLocation = pciLocation;
    return adapter;
}

int TestGameAndOther()
{
    const std::vector<NrGpu::Adapter> adapters{
        Gpu("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0),
        Gpu("AMD Radeon RX 9070 XT", 16ull << 30, 22, 0),
        Gpu("AMD Radeon RX 9070", 12ull << 30, 33, 0),
    };
    const NrGpu::Luid game{11, 0};
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, ""), 11, 0))
    {
        return Fail("empty value picks the game GPU");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "game"), 11, 0))
    {
        return Fail("game picks the game GPU");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "other"), 22, 0))
    {
        return Fail("other picks the most dedicated memory");
    }
    if (!Same(NrGpu::PickNetworkGpu({}, game, "other"), 11, 0))
    {
        return Fail("other without candidates falls back to the game GPU");
    }
    return 0;
}

int TestFilters()
{
    const std::vector<NrGpu::Adapter> adapters{
        Gpu("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0),
        Gpu("Basic Render Driver", 8ull << 30, 22, 0, 0x1414, true),
        Gpu("NVIDIA GeForce RTX 4070", 12ull << 30, 33, 0, 0x10de),
        Gpu("AMD Radeon RX 9070 XT", 4ull << 30, 44, 0),
    };
    const NrGpu::Luid game{11, 0};
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "other"), 44, 0))
    {
        return Fail("other skips software, non-AMD and game adapters");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "rtx"), 11, 0))
    {
        return Fail("text matching only a non-AMD adapter falls back to the game GPU");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "basic_render"), 11, 0))
    {
        return Fail("text matching only a software adapter falls back to the game GPU");
    }
    return 0;
}

int TestIntegrated()
{
    const NrGpu::Luid game{11, 0};
    const std::vector<NrGpu::Adapter> gamePlusIgpu{
        Gpu("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0),
        Gpu("AMD Radeon(TM) Graphics", 64ull << 30, 22, 0, 0x1002, false, true),
    };
    if (!Same(NrGpu::PickNetworkGpu(gamePlusIgpu, game, "other"), 11, 0))
    {
        return Fail("other skips the integrated GPU and falls back to the game GPU");
    }
    const std::vector<NrGpu::Adapter> gamePlusBoth{
        Gpu("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0),
        Gpu("AMD Radeon(TM) Graphics", 64ull << 30, 22, 0, 0x1002, false, true),
        Gpu("AMD Radeon AI PRO R9700", 32ull << 30, 33, 0),
    };
    if (!Same(NrGpu::PickNetworkGpu(gamePlusBoth, game, "other"), 33, 0))
    {
        return Fail("other prefers the discrete GPU even when the iGPU reports more memory");
    }
    if (!Same(NrGpu::PickNetworkGpu(gamePlusIgpu, game, "radeon(tm)"), 22, 0))
    {
        return Fail("explicit name still picks the integrated GPU");
    }
    return 0;
}

int TestText()
{
    const std::vector<NrGpu::Adapter> adapters{
        Gpu("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0),
        Gpu("AMD Radeon RX 9070 XT", 16ull << 30, 22, 0),
        Gpu("AMD Radeon RX 9070", 16ull << 30, 33, 0),
    };
    const NrGpu::Luid game{11, 0};
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "9070_XT"), 22, 0))
    {
        return Fail("underscore stands for a space");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "rAdEoN rX 9070"), 22, 0))
    {
        return Fail("text match is case-insensitive and first wins");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "7800"), 11, 0))
    {
        return Fail("text matching only the game adapter falls back to the game GPU");
    }
    if (!Same(NrGpu::PickNetworkGpu(adapters, game, "vega"), 11, 0))
    {
        return Fail("text without match falls back to the game GPU");
    }
    return 0;
}

int TestTwin()
{
    const std::vector<NrGpu::Adapter> cardPlusTwin{
        Card("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0, 0x747e, 3 << 8),
        Card("AMD Radeon RX 7800 XT", 16ull << 30, 22, 0, 0x747e, -1),
    };
    if (!Same(NrGpu::PickNetworkGpu(cardPlusTwin, NrGpu::Luid{11, 0}, "other"), 11, 0))
    {
        return Fail("other with game on the card skips its PCI-less twin");
    }
    if (!Same(NrGpu::PickNetworkGpu(cardPlusTwin, NrGpu::Luid{22, 0}, "other"), 22, 0))
    {
        return Fail("other with game on the twin skips the card");
    }
    const std::vector<NrGpu::Adapter> cardTwinPlusR9700{
        Card("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0, 0x747e, 3 << 8),
        Card("AMD Radeon RX 7800 XT", 16ull << 30, 22, 0, 0x747e, -1),
        Card("AMD Radeon PRO R9700", 8ull << 30, 33, 0, 0x7551, 7 << 8),
    };
    if (!Same(NrGpu::PickNetworkGpu(cardTwinPlusR9700, NrGpu::Luid{11, 0}, "other"), 33, 0))
    {
        return Fail("other with game on the card picks the R9700 over the twin");
    }
    if (!Same(NrGpu::PickNetworkGpu(cardTwinPlusR9700, NrGpu::Luid{22, 0}, "other"), 33, 0))
    {
        return Fail("other with game on the twin picks the R9700 over the card");
    }
    if (!Same(NrGpu::PickNetworkGpu(cardPlusTwin, NrGpu::Luid{11, 0}, "7800"), 11, 0))
    {
        return Fail("text matching only the game card and its twin falls back to the game GPU");
    }
    const std::vector<NrGpu::Adapter> twoCards{
        Card("AMD Radeon RX 7800 XT", 16ull << 30, 11, 0, 0x747e, 3 << 8),
        Card("AMD Radeon RX 7800 XT", 16ull << 30, 44, 0, 0x747e, 7 << 8),
    };
    if (!Same(NrGpu::PickNetworkGpu(twoCards, NrGpu::Luid{11, 0}, "other"), 44, 0))
    {
        return Fail("other picks the second card at a different PCI address");
    }
    return 0;
}
}

int main()
{
    if (const int failed = TestGameAndOther())
    {
        return failed;
    }
    if (const int failed = TestFilters())
    {
        return failed;
    }
    if (const int failed = TestText())
    {
        return failed;
    }
    if (const int failed = TestIntegrated())
    {
        return failed;
    }
    if (const int failed = TestTwin())
    {
        return failed;
    }
    std::printf("NrGpuTests OK\n");
    return 0;
}
