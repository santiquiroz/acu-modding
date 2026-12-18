#include "../src/NrWatchdog.h"

#include <cmath>
#include <cstdio>
#include <optional>

namespace
{
int g_failures = 0;

// Slow enough to count, below the hang-risk cut.
constexpr float kSlow = 100.0f;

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

void TestSlowRebuild()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= NrWatchdog::kSlowChecks - 1; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, kSlow);
        Check(step.action == NrWatchdog::WatchAction::kNone, "SlowRebuild action");
        w = step.next;
    }
    Check(w.slowChecks == NrWatchdog::kSlowChecks - 1, "SlowRebuild slowChecks");
    const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, NrWatchdog::kSlowChecks, kSlow);
    Check(step.action == NrWatchdog::WatchAction::kRebuild, "SlowRebuild rebuild");
    Check(step.next.slowChecks == 0, "SlowRebuild reset");
    Check(step.next.rebuiltAt == double(NrWatchdog::kSlowChecks), "SlowRebuild rebuiltAt");
}

// A job this slow hangs the GPU before a rebuild could help: pause on the first check.
void TestHangRisk()
{
    NrWatchdog::Watchdog w;
    const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, 10, 200.0f);
    Check(step.action == NrWatchdog::WatchAction::kPause, "HangRisk pause");
    Check(step.next.pausedUntil == 10.0 + NrWatchdog::kPauseSeconds, "HangRisk pausedUntil");
    Check(step.next.slowChecks == 0, "HangRisk reset");
    Check(Near(step.next.lastSlowMs, 200.0f), "HangRisk lastSlowMs");
    Check(step.next.rebuiltAt == w.rebuiltAt, "HangRisk no rebuild");
}

void TestHangRiskEdge()
{
    NrWatchdog::Watchdog w;
    const NrWatchdog::WatchStep at = NrWatchdog::StepWatchdog(w, 1, NrWatchdog::kHangRiskMs);
    Check(at.action == NrWatchdog::WatchAction::kPause, "HangRiskEdge at");
    const NrWatchdog::WatchStep below = NrWatchdog::StepWatchdog(w, 1, NrWatchdog::kHangRiskMs - 1.0f);
    Check(below.action == NrWatchdog::WatchAction::kNone, "HangRiskEdge below");
    Check(below.next.slowChecks == 1, "HangRiskEdge below slowChecks");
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
    w = NrWatchdog::StepWatchdog(w, 1, kSlow).next;
    Check(w.slowChecks == 1, "ResetHealthy counted");
    w = NrWatchdog::StepWatchdog(w, 2, 34.0f).next;
    Check(w.slowChecks == 0, "ResetHealthy reset");
    w = NrWatchdog::StepWatchdog(w, 3, kSlow).next;
    Check(w.slowChecks == 1, "ResetHealthy counts again");
}

void TestResetMissing()
{
    NrWatchdog::Watchdog w;
    w = NrWatchdog::StepWatchdog(w, 1, kSlow).next;
    w = NrWatchdog::StepWatchdog(w, 2, std::nullopt).next;
    Check(w.slowChecks == 0, "ResetMissing reset");
    w = NrWatchdog::StepWatchdog(w, 3, kSlow).next;
    Check(w.slowChecks == 1, "ResetMissing counts again");
}

void TestPauseAfterRebuild()
{
    NrWatchdog::Watchdog w;
    for (int t = 1; t <= NrWatchdog::kSlowChecks; ++t)
    {
        w = NrWatchdog::StepWatchdog(w, t, kSlow).next;
    }
    Check(w.rebuiltAt == double(NrWatchdog::kSlowChecks), "Pause rebuiltAt");
    const int second = NrWatchdog::kSlowChecks * 2;
    for (int t = NrWatchdog::kSlowChecks + 1; t < second; ++t)
    {
        const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, t, kSlow);
        Check(step.action == NrWatchdog::WatchAction::kNone, "Pause action");
        w = step.next;
    }
    const NrWatchdog::WatchStep pause = NrWatchdog::StepWatchdog(w, second, kSlow);
    Check(pause.action == NrWatchdog::WatchAction::kPause, "Pause pause");
    Check(pause.next.pausedUntil == double(second) + NrWatchdog::kPauseSeconds, "Pause pausedUntil");
    Check(NrWatchdog::IsPaused(pause.next, pause.next.pausedUntil - 0.1), "Pause is paused");
    Check(!NrWatchdog::IsPaused(pause.next, pause.next.pausedUntil), "Pause expired");
    const NrWatchdog::WatchStep frozen = NrWatchdog::StepWatchdog(pause.next, second + 1, kSlow);
    Check(frozen.action == NrWatchdog::WatchAction::kNone, "Pause frozen action");
    Check(frozen.next.slowChecks == pause.next.slowChecks, "Pause frozen slowChecks");
    Check(frozen.next.rebuiltAt == pause.next.rebuiltAt, "Pause frozen rebuiltAt");
    Check(frozen.next.pausedUntil == pause.next.pausedUntil, "Pause frozen pausedUntil");
    Check(frozen.next.lastSlowMs == pause.next.lastSlowMs, "Pause frozen lastSlowMs");
    const NrWatchdog::WatchStep resume = NrWatchdog::StepWatchdog(pause.next, pause.next.pausedUntil, kSlow);
    Check(resume.action == NrWatchdog::WatchAction::kRebuild, "Pause resume rebuild");
    Check(resume.next.pausedUntil == 0.0, "Pause resume pausedUntil");
    Check(resume.next.rebuiltAt == pause.next.pausedUntil, "Pause resume rebuiltAt");
}

void TestLateRebuild()
{
    NrWatchdog::Watchdog w;
    w.rebuiltAt = 5.0;
    w.slowChecks = NrWatchdog::kSlowChecks - 1;
    const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(w, 5.0 + NrWatchdog::kRebuildWindowSeconds + 10.0, kSlow);
    Check(step.action == NrWatchdog::WatchAction::kRebuild, "LateRebuild rebuild");
    Check(step.next.pausedUntil == 0.0, "LateRebuild pausedUntil");
    Check(step.next.rebuiltAt == 5.0 + NrWatchdog::kRebuildWindowSeconds + 10.0, "LateRebuild rebuiltAt");
}

// The cut has to sit between a healthy job and the cost that hung the GPU in game (107 ms).
void TestThresholds()
{
    Check(NrWatchdog::kSlowJobMs > 12.0f, "Thresholds above healthy");
    Check(NrWatchdog::kHangRiskMs > NrWatchdog::kSlowJobMs, "Thresholds ordered");
    Check(NrWatchdog::kSlowJobMs < 107.0f, "Thresholds below the measured hang");
}
}

int main()
{
    TestParse();
    TestHealthy();
    TestSlowRebuild();
    TestHangRisk();
    TestHangRiskEdge();
    TestEdge();
    TestResetHealthy();
    TestResetMissing();
    TestPauseAfterRebuild();
    TestLateRebuild();
    TestThresholds();
    if (g_failures != 0)
    {
        return 1;
    }
    std::printf("NrWatchdogTests OK\n");
    return 0;
}
