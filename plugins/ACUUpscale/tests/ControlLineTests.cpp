#include "../src/ControlLine.h"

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

int FailGot(const char* message, const std::string& actual)
{
    std::printf("FAIL %s: got '%s'\n", message, actual.c_str());
    return 1;
}

ControlLine::Choice OffChoice()
{
    ControlLine::Choice choice;
    choice.enabled = false;
    choice.framegen = true;
    choice.sharpness = 0.5f;
    choice.neural = true;
    choice.neuralReuse = 6;
    choice.neuralIntensity = 1.0f;
    choice.neuralSmall = true;
    choice.neuralReject = 1.0f;
    choice.neuralTemporal = 0.67f;
    return choice;
}

ControlLine::Choice PlainChoice()
{
    ControlLine::Choice choice;
    choice.enabled = true;
    choice.framegen = false;
    choice.sharpness = 0.5f;
    choice.neural = false;
    choice.neuralReuse = 0;
    choice.neuralIntensity = 1.0f;
    choice.neuralSmall = false;
    choice.neuralReject = 1.0f;
    choice.neuralTemporal = 0.67f;
    return choice;
}

int TestIsEnabled()
{
    if (ControlLine::IsEnabled(ControlLine::Split("")))
    {
        return Fail("empty is disabled");
    }
    if (ControlLine::IsEnabled(ControlLine::Split("off")))
    {
        return Fail("off is disabled");
    }
    if (!ControlLine::IsEnabled(ControlLine::Split("on jitter")))
    {
        return Fail("on jitter is enabled");
    }
    if (ControlLine::IsEnabled(ControlLine::Split("on off jitter")))
    {
        return Fail("on off jitter is disabled");
    }
    if (!ControlLine::IsEnabled(ControlLine::Split("jitter")))
    {
        return Fail("jitter is enabled");
    }
    return 0;
}

int TestComposeOff()
{
    const std::string actual =
        ControlLine::Compose(ControlLine::Split("on jitter framegen hudless nr nr_small nr_reuse=6"), OffChoice());
    const std::string expected =
        "off jitter hudless framegen sharp=0.5 nr nr_small nr_reuse=6 nr_int=1 nr_rej=1 nr_tmp=0.67";
    if (actual != expected)
    {
        return FailGot("off compose", actual);
    }
    return 0;
}

int TestRoundTrip()
{
    const std::string off =
        ControlLine::Compose(ControlLine::Split("on jitter framegen hudless nr nr_small nr_reuse=6"), OffChoice());
    ControlLine::Choice choice = OffChoice();
    choice.enabled = true;
    const std::string actual = ControlLine::Compose(ControlLine::Split(off), choice);
    const std::string expected =
        "on jitter hudless framegen sharp=0.5 nr nr_small nr_reuse=6 nr_int=1 nr_rej=1 nr_tmp=0.67";
    if (actual != expected)
    {
        return FailGot("round trip", actual);
    }
    return 0;
}

int TestEmptyExisting()
{
    const std::string actual = ControlLine::Compose({}, PlainChoice());
    const std::string expected = "on jitter hudless sharp=0.5 nr_reuse=0 nr_int=1 nr_rej=1 nr_tmp=0.67";
    if (actual != expected)
    {
        return FailGot("empty existing", actual);
    }
    return 0;
}

int TestUnknownWords()
{
    const std::string actual = ControlLine::Compose(
        ControlLine::Split("on nr_gpu=0 nr_prio=high fsr3 ui_gain=32 nr_gpu=0 fsr3"), PlainChoice());
    const std::string expected =
        "on nr_gpu=0 nr_prio=high fsr3 ui_gain=32 sharp=0.5 nr_reuse=0 nr_int=1 nr_rej=1 nr_tmp=0.67";
    if (actual != expected)
    {
        return FailGot("unknown words", actual);
    }
    return 0;
}
}

int main()
{
    if (const int failed = TestIsEnabled())
    {
        return failed;
    }
    if (const int failed = TestComposeOff())
    {
        return failed;
    }
    if (const int failed = TestRoundTrip())
    {
        return failed;
    }
    if (const int failed = TestEmptyExisting())
    {
        return failed;
    }
    if (const int failed = TestUnknownWords())
    {
        return failed;
    }
    std::printf("ControlLineTests OK\n");
    return 0;
}
