#pragma once

#include <optional>
#include <string_view>

namespace NrWatchdog
{
inline std::optional<float> GpuMsFromStatus(std::string_view status)
{
    const size_t found = status.rfind("GPU ");
    if (found == std::string_view::npos)
    {
        return std::nullopt;
    }
    size_t i = found + 4;
    if (i >= status.size() || status[i] < '0' || status[i] > '9')
    {
        return std::nullopt;
    }
    double whole = 0.0;
    while (i < status.size() && status[i] >= '0' && status[i] <= '9')
    {
        whole = whole * 10.0 + double(status[i] - '0');
        ++i;
    }
    double frac = 0.0;
    double div = 1.0;
    if (i < status.size() && status[i] == '.')
    {
        ++i;
        if (i >= status.size() || status[i] < '0' || status[i] > '9')
        {
            return std::nullopt;
        }
        while (i < status.size() && status[i] >= '0' && status[i] <= '9')
        {
            frac = frac * 10.0 + double(status[i] - '0');
            div *= 10.0;
            ++i;
        }
    }
    if (i + 3 > status.size() || status.substr(i, 3) != " ms")
    {
        return std::nullopt;
    }
    return float(whole + frac / div);
}

struct Watchdog
{
    int slowChecks = 0;
    double rebuiltAt = -1.0e9;
    double pausedUntil = 0.0;
    float lastSlowMs = 0.0f;
};

enum class WatchAction
{
    kNone,
    kRebuild,
    kPause
};

struct WatchStep
{
    Watchdog next;
    WatchAction action = WatchAction::kNone;
};

inline constexpr float kSlowJobMs = 60.0f;
inline constexpr int kSlowChecks = 3;
// A healthy job costs 7-12 ms. At 107 ms the game's D3D12 queue waiting on the network already hung the GPU
// (driver TDR), so past this a rebuild comes too late: pause on the first check instead.
inline constexpr float kHangRiskMs = 150.0f;
inline constexpr double kRebuildWindowSeconds = 120.0;
inline constexpr double kPauseSeconds = 60.0;
// A new network's first jobs can take 0.4-1 s while its pipelines build.
inline constexpr double kCreateGraceSeconds = 30.0;

inline bool IsPaused(const Watchdog& w, double now)
{
    return now < w.pausedUntil;
}

inline WatchStep StepWatchdog(const Watchdog& w, double now, std::optional<float> gpuMs)
{
    if (IsPaused(w, now))
    {
        return WatchStep{w, WatchAction::kNone};
    }
    if (w.pausedUntil > 0.0)
    {
        Watchdog next = w;
        next.pausedUntil = 0.0;
        next.slowChecks = 0;
        next.rebuiltAt = now;
        return WatchStep{next, WatchAction::kRebuild};
    }
    if (!gpuMs.has_value() || *gpuMs <= kSlowJobMs)
    {
        Watchdog next = w;
        next.slowChecks = 0;
        return WatchStep{next, WatchAction::kNone};
    }
    Watchdog next = w;
    next.slowChecks = w.slowChecks + 1;
    next.lastSlowMs = *gpuMs;
    const bool hangRisk = *gpuMs >= kHangRiskMs;
    if (!hangRisk && next.slowChecks < kSlowChecks)
    {
        return WatchStep{next, WatchAction::kNone};
    }
    next.slowChecks = 0;
    if (hangRisk || now - w.rebuiltAt < kRebuildWindowSeconds)
    {
        next.pausedUntil = now + kPauseSeconds;
        return WatchStep{next, WatchAction::kPause};
    }
    next.rebuiltAt = now;
    return WatchStep{next, WatchAction::kRebuild};
}
}
