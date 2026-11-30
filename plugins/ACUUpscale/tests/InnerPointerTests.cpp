#include "../src/InnerPointer.h"

#include <array>
#include <cstdint>
#include <cstdio>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}
}

int main()
{
    const std::array<uintptr_t, 2> first{{0x1000, 0x2000}};
    const auto atZero = FindInnerPointer(first, [](uintptr_t value) { return value == 0x1000; });
    if (!atZero || *atZero != 0)
    {
        return Fail("first field real");
    }

    const std::array<uintptr_t, 6> fifth{{0, 0x1234, 0, 0x2000, 0x3000, 0x5000}};
    const auto atFive = FindInnerPointer(fifth, [](uintptr_t value) { return value == 0x5000; });
    if (!atFive || *atFive != 5)
    {
        return Fail("real at index 5 with garbage and nulls before");
    }

    const std::array<uintptr_t, 2> misaligned{{0x1001, 0x1003}};
    if (FindInnerPointer(misaligned, [](uintptr_t) { return true; }))
    {
        return Fail("misaligned ignored");
    }

    const std::array<uintptr_t, 3> none{{0, 0x2000, 0x3000}};
    if (FindInnerPointer(none, [](uintptr_t) { return false; }))
    {
        return Fail("none real");
    }

    std::printf("OK InnerPointerTests\n");
    return 0;
}
