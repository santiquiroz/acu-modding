#include "pch.h"

#include "FrameStats.h"

#include <chrono>
#include <fstream>

#include "Common_Plugins/Common_PluginSide.h"

namespace
{
using Clock = std::chrono::steady_clock;
constexpr auto kWindow = std::chrono::seconds(2);

Clock::time_point g_windowStart{};
Clock::time_point g_lastFrame{};
int g_frames = 0;
double g_worstMs = 0.0;

void WriteWindow(Clock::time_point now)
{
    const double seconds = std::chrono::duration<double>(now - g_windowStart).count();
    std::ofstream(AbsolutePathInThisDLLDirectory("ACUUpscale-fps.txt"))
        << "fps " << g_frames / seconds << " avg_ms " << 1000.0 * seconds / g_frames << " worst_ms " << g_worstMs
        << "\n";
}
}

namespace FrameStats
{
void Tick()
{
    const Clock::time_point now = Clock::now();
    if (g_frames == 0 && g_windowStart == Clock::time_point{})
    {
        g_windowStart = g_lastFrame = now;
        return;
    }
    g_worstMs = std::max(g_worstMs, std::chrono::duration<double, std::milli>(now - g_lastFrame).count());
    g_lastFrame = now;
    ++g_frames;
    if (now - g_windowStart >= kWindow)
    {
        WriteWindow(now);
        g_windowStart = now;
        g_frames = 0;
        g_worstMs = 0.0;
    }
}
}
