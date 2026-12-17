#include "../src/FenceWait.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

int TestAwaitReadyWithoutWaiting()
{
    bool armCalled = false;
    bool waitCalled = false;
    auto read = []() { return 5ull; };
    auto arm = [&armCalled](uint64_t) { armCalled = true; return 0; };
    auto wait = [&waitCalled]() { waitCalled = true; return 0; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (!result)
    {
        return Fail("AwaitReadyWithoutWaiting not ready");
    }
    if (result.status != FenceWait::Status::kReady)
    {
        return Fail("AwaitReadyWithoutWaiting status");
    }
    if (result.completed != 5ull)
    {
        return Fail("AwaitReadyWithoutWaiting completed");
    }
    if (armCalled)
    {
        return Fail("AwaitReadyWithoutWaiting armed");
    }
    if (waitCalled)
    {
        return Fail("AwaitReadyWithoutWaiting waited");
    }
    return 0;
}

int TestAwaitWaitsThenSucceeds()
{
    int reads = 0;
    uint64_t armTarget = 0;
    bool waitCalled = false;
    auto read = [&reads]() -> uint64_t {
        ++reads;
        return reads == 1 ? 3ull : 5ull;
    };
    auto arm = [&armTarget](uint64_t target) { armTarget = target; return 0; };
    auto wait = [&waitCalled]() { waitCalled = true; return 0; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (!result)
    {
        return Fail("AwaitWaitsThenSucceeds not ready");
    }
    if (result.status != FenceWait::Status::kReady)
    {
        return Fail("AwaitWaitsThenSucceeds status");
    }
    if (result.completed != 5ull)
    {
        return Fail("AwaitWaitsThenSucceeds completed");
    }
    if (armTarget != 5ull)
    {
        return Fail("AwaitWaitsThenSucceeds arm target");
    }
    if (!waitCalled)
    {
        return Fail("AwaitWaitsThenSucceeds not waited");
    }
    return 0;
}

int TestAwaitDeviceRemoved()
{
    bool armCalled = false;
    auto read = []() { return UINT64_MAX; };
    auto arm = [&armCalled](uint64_t) { armCalled = true; return 0; };
    auto wait = []() { return 0; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (result)
    {
        return Fail("AwaitDeviceRemoved ready");
    }
    if (result.status != FenceWait::Status::kDeviceRemoved)
    {
        return Fail("AwaitDeviceRemoved status");
    }
    if (armCalled)
    {
        return Fail("AwaitDeviceRemoved armed");
    }
    return 0;
}

int TestAwaitEventFailed()
{
    bool waitCalled = false;
    auto read = []() { return 1ull; };
    auto arm = [](uint64_t) { return -2147467259; };
    auto wait = [&waitCalled]() { waitCalled = true; return 0; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (result)
    {
        return Fail("AwaitEventFailed ready");
    }
    if (result.status != FenceWait::Status::kEventFailed)
    {
        return Fail("AwaitEventFailed status");
    }
    if (result.error != uint32_t(int32_t(-2147467259)))
    {
        return Fail("AwaitEventFailed error");
    }
    if (waitCalled)
    {
        return Fail("AwaitEventFailed waited");
    }
    return 0;
}

int TestAwaitTimeout()
{
    auto read = []() { return 1ull; };
    auto arm = [](uint64_t) { return 0; };
    auto wait = []() { return 258; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (result)
    {
        return Fail("AwaitTimeout ready");
    }
    if (result.status != FenceWait::Status::kWaitFailed)
    {
        return Fail("AwaitTimeout status");
    }
    if (result.error != 258u)
    {
        return Fail("AwaitTimeout error");
    }
    if (result.completed != 1ull)
    {
        return Fail("AwaitTimeout completed");
    }
    return 0;
}

int TestAwaitIncomplete()
{
    auto read = []() { return 1ull; };
    auto arm = [](uint64_t) { return 0; };
    auto wait = []() { return 0; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (result)
    {
        return Fail("AwaitIncomplete ready");
    }
    if (result.status != FenceWait::Status::kIncomplete)
    {
        return Fail("AwaitIncomplete status");
    }
    if (result.completed != 1ull)
    {
        return Fail("AwaitIncomplete completed");
    }
    return 0;
}

int TestAwaitDeviceRemovedAfterWait()
{
    int reads = 0;
    auto read = [&reads]() -> uint64_t {
        ++reads;
        return reads == 1 ? 1ull : UINT64_MAX;
    };
    auto arm = [](uint64_t) { return 0; };
    auto wait = []() { return 0; };
    const FenceWait::Result result = FenceWait::Await(5ull, read, arm, wait);
    if (result)
    {
        return Fail("AwaitDeviceRemovedAfterWait ready");
    }
    if (result.status != FenceWait::Status::kDeviceRemoved)
    {
        return Fail("AwaitDeviceRemovedAfterWait status");
    }
    return 0;
}

int TestSignalAndAwaitSignalFailure()
{
    bool armCalled = false;
    auto signal = [](uint64_t) { return -2147467259; };
    auto read = []() { return 5ull; };
    auto arm = [&armCalled](uint64_t) { armCalled = true; return 0; };
    auto wait = []() { return 0; };
    const FenceWait::Result result = FenceWait::SignalAndAwait(5ull, signal, read, arm, wait);
    if (result)
    {
        return Fail("SignalAndAwaitSignalFailure ready");
    }
    if (result.status != FenceWait::Status::kSignalFailed)
    {
        return Fail("SignalAndAwaitSignalFailure status");
    }
    if (result.error != uint32_t(int32_t(-2147467259)))
    {
        return Fail("SignalAndAwaitSignalFailure error");
    }
    if (armCalled)
    {
        return Fail("SignalAndAwaitSignalFailure armed");
    }
    return 0;
}

int TestSignalAndAwaitSuccess()
{
    uint64_t signalTarget = 0;
    auto signal = [&signalTarget](uint64_t target) { signalTarget = target; return 0; };
    auto read = []() { return 5ull; };
    auto arm = [](uint64_t) { return 0; };
    auto wait = []() { return 0; };
    const FenceWait::Result result = FenceWait::SignalAndAwait(5ull, signal, read, arm, wait);
    if (!result)
    {
        return Fail("SignalAndAwaitSuccess not ready");
    }
    if (result.status != FenceWait::Status::kReady)
    {
        return Fail("SignalAndAwaitSuccess status");
    }
    if (result.completed != 5ull)
    {
        return Fail("SignalAndAwaitSuccess completed");
    }
    if (signalTarget != 5ull)
    {
        return Fail("SignalAndAwaitSuccess signal target");
    }
    return 0;
}

int TestStatusName()
{
    const char* names[] = {
        FenceWait::StatusName(FenceWait::Status::kReady),
        FenceWait::StatusName(FenceWait::Status::kDeviceRemoved),
        FenceWait::StatusName(FenceWait::Status::kSignalFailed),
        FenceWait::StatusName(FenceWait::Status::kEventFailed),
        FenceWait::StatusName(FenceWait::Status::kWaitFailed),
        FenceWait::StatusName(FenceWait::Status::kIncomplete),
    };
    if (std::strcmp(names[0], "ready") != 0)
    {
        return Fail("StatusName ready");
    }
    if (std::strcmp(names[1], "device removed") != 0)
    {
        return Fail("StatusName device removed");
    }
    if (std::strcmp(names[2], "signal failed") != 0)
    {
        return Fail("StatusName signal failed");
    }
    if (std::strcmp(names[3], "event failed") != 0)
    {
        return Fail("StatusName event failed");
    }
    if (std::strcmp(names[4], "wait failed") != 0)
    {
        return Fail("StatusName wait failed");
    }
    if (std::strcmp(names[5], "incomplete") != 0)
    {
        return Fail("StatusName incomplete");
    }
    for (int i = 0; i < 6; ++i)
    {
        if (names[i][0] == '\0')
        {
            return Fail("StatusName empty");
        }
        for (int j = i + 1; j < 6; ++j)
        {
            if (std::strcmp(names[i], names[j]) == 0)
            {
                return Fail("StatusName duplicate");
            }
        }
    }
    return 0;
}
}

int main()
{
    if (const int failed = TestAwaitReadyWithoutWaiting())
    {
        return failed;
    }
    if (const int failed = TestAwaitWaitsThenSucceeds())
    {
        return failed;
    }
    if (const int failed = TestAwaitDeviceRemoved())
    {
        return failed;
    }
    if (const int failed = TestAwaitEventFailed())
    {
        return failed;
    }
    if (const int failed = TestAwaitTimeout())
    {
        return failed;
    }
    if (const int failed = TestAwaitIncomplete())
    {
        return failed;
    }
    if (const int failed = TestAwaitDeviceRemovedAfterWait())
    {
        return failed;
    }
    if (const int failed = TestSignalAndAwaitSignalFailure())
    {
        return failed;
    }
    if (const int failed = TestSignalAndAwaitSuccess())
    {
        return failed;
    }
    if (const int failed = TestStatusName())
    {
        return failed;
    }
    std::printf("FenceWaitTests OK\n");
    return 0;
}
