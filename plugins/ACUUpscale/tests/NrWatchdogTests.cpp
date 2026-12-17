#include "../src/NrWatchdog.h"

#include <cmath>
#include <cstdio>
#include <optional>

namespace
{
int g_failures = 0;

void Check(bool ok, const char* name)
{
    if (!ok)
    {
        std::printf("FAIL %s\n", name);
        ++g_failures;
    }
}

bool Near(float value, float expected)
{
    return std::fabs(value - expected) <= 1e-4f;
}

void CheckParses(const char* status, float expected, const char* name)
{
    const std::optional<float> parsed = NrWatchdog::GpuMsFromStatus(status);
    Check(parsed.has_value(), name);
    Check(parsed.has_value() && Near(*parsed, expected), name);
}

void CheckMissing(const char* status, const char* name)
{
    Check(!NrWatchdog::GpuMsFromStatus(status).has_value(), name);
}

void TestParse()
{
    CheckParses("activa a 960x528 (asíncrona), GPU 34.5 ms, latencia 3.0 cuadros", 34.5f, "Parse healthy");
    CheckParses("NR: activa a 960x528 (asíncrona), GPU 2725.9 ms, latencia 14.3 cuadros", 2725.9f, "Parse slow");
    CheckParses("GPU 12 ms", 12.0f, "Parse bare");
    CheckMissing("lista (warm-up 1 s)", "Parse ready");
    CheckMissing("compilando la red (3 s)", "Parse building");
    CheckMissing("", "Parse empty");
    CheckMissing("GPU ms", "Parse no digits");
    CheckMissing("GPU 3x ms", "Parse bad suffix");
}

void TestHealthy()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= 10; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, 34.0f);
        Check(step.action == NrWatchdog::WatchAction::kNone, "Healthy action");
        w = step.next;
    }
    Check(w.slowChecks == 0, "Healthy slowChecks");
}

void TestFiveSlow()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= 4; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, 300.0f);
        Check(step.action == NrWatchdog::WatchAction::kNone, "FiveSlow action");
        w = step.next;
    }
    Check(w.slowChecks == 4, "FiveSlow slowChecks");
    const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, 5, 300.0f);
    Check(step.action == NrWatchdog::WatchAction::kRebuild, "FiveSlow rebuild");
    Check(step.next.slowChecks == 0, "FiveSlow reset");
    Check(step.next.rebuiltAt == 5.0, "FiveSlow rebuiltAt");
}

void TestEdge()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= 5; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, NrWatchdog::kSlowJobMs);
        Check(step.action == NrWatchdog::WatchAction::kNone, "Edge action");
        w = step.next;
    }
    Check(w.slowChecks == 0, "Edge slowChecks");
}

void TestResetHealthy()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= 4; ++t)
    {
        w = NrWatchdog::StepWatchdog(w, t, 300.0f).next;
    }
    w = NrWatchdog::StepWatchdog(w, 5, 34.0f).next;
    Check(w.slowChecks == 0, "ResetHealthy reset");
    for (int t = 6; t <= 9; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, 300.0f);
        Check(step.action == NrWatchdog::WatchAction::kNone, "ResetHealthy action");
        w = step.next;
    }
    Check(w.slowChecks == 4, "ResetHealthy slowChecks");
}

void TestResetMissing()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= 4; ++t)
    {
        w = NrWatchdog::StepWatchdog(w, t, 300.0f).next;
    }
    w = NrWatchdog::StepWatchdog(w, 5, std::nullopt).next;
    Check(w.slowChecks == 0, "ResetMissing reset");
    for (int t = 6; t <= 9; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, 300.0f);
        Check(step.action == NrWatchdog::WatchAction::kNone, "ResetMissing action");
        w = step.next;
    }
    Check(w.slowChecks == 4, "ResetMissing slowChecks");
}

void TestPauseAfterRebuild()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= 5; ++t)
    {
        w = NrWatchdog::StepWatchdog(w, t, 300.0f).next;
    }
    Check(w.rebuiltAt == 5.0, "Pause rebuiltAt");
    for (int t = 6; t <= 9; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, 300.0f);
        Check(step.action == NrWatchdog::WatchAction::kNone, "Pause action");
        w = step.next;
    }
    const NrWatchdog::WatchStep pause = NrWatchdog::StepWatchdog(w, 10, 300.0f);
    Check(pause.action == NrWatchdog::WatchAction::kPause, "Pause pause");
    Check(pause.next.pausedUntil == 70.0, "Pause pausedUntil");
    Check(NrWatchdog::IsPaused(pause.next, 69.9), "Pause is paused");
    Check(!NrWatchdog::IsPaused(pause.next, 70.0), "Pause expired");
    const NrWatchdog::WatchStep frozen = NrWatchdog::StepWatchdog(pause.next, 30, 300.0f);
    Check(frozen.action == NrWatchdog::WatchAction::kNone, "Pause frozen action");
    Check(frozen.next.slowChecks == pause.next.slowChecks, "Pause frozen slowChecks");
    Check(frozen.next.rebuiltAt == pause.next.rebuiltAt, "Pause frozen rebuiltAt");
    Check(frozen.next.pausedUntil == pause.next.pausedUntil, "Pause frozen pausedUntil");
    Check(frozen.next.lastSlowMs == pause.next.lastSlowMs, "Pause frozen lastSlowMs");
    const NrWatchdog::WatchStep resume = NrWatchdog::StepWatchdog(pause.next, 70, 300.0f);
    Check(resume.action == NrWatchdog::WatchAction::kRebuild, "Pause resume rebuild");
    Check(resume.next.pausedUntil == 0.0, "Pause resume pausedUntil");
    Check(resume.next.rebuiltAt == 70.0, "Pause resume rebuiltAt");
}

void TestLateRebuild()
{
    NrWatchdog::Watchdog w;
    w.rebuiltAt = 5.0;
    w.slowChecks = 4;
    const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, 135, 300.0f);
    Check(step.action == NrWatchdog::WatchAction::kRebuild, "LateRebuild rebuild");
    Check(step.next.pausedUntil == 0.0, "LateRebuild pausedUntil");
    Check(step.next.rebuiltAt == 135.0, "LateRebuild rebuiltAt");
}
}

int main()
{
    TestParse();
    TestHealthy();
    TestFiveSlow();
    TestEdge();
    TestResetHealthy();
    TestResetMissing();
    TestPauseAfterRebuild();
    TestLateRebuild();
    if (g_failures != 0)
    {
        return 1;
    }
    std::printf("NrWatchdogTests OK\n");
    return 0;
}
