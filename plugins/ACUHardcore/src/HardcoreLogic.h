#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

struct Tweak
{
    float mult = 1.0f;
    float add = 0.0f;
};

inline bool IsIdentity(const Tweak& t)
{
    return t.mult == 1.0f && t.add == 0.0f;
}

inline float ApplyTweak(float base, const Tweak& t)
{
    return base * t.mult + t.add;
}

template<typename T>
struct TrackedValue
{
    bool hasBase = false;
    T base{};
    T written{};
};

template<typename T>
T ObserveBase(TrackedValue<T>& s, T current)
{
    if (!s.hasBase || current != s.written)
    {
        s.base = current;
        s.hasBase = true;
    }
    return s.base;
}

template<typename T>
void RememberWritten(TrackedValue<T>& s, T value)
{
    s.written = value;
}

template<typename T>
T RestoreValue(TrackedValue<T>& s, T current)
{
    const T result = s.hasBase && current == s.written ? s.base : current;
    s = {};
    return result;
}

inline uint32_t ScaledMaxHealth(uint32_t baseMax, float fraction)
{
    if (!std::isfinite(fraction))
    {
        return 1;
    }
    const double scaled = static_cast<double>(baseMax) * fraction;
    if (scaled <= 1.0)
    {
        return 1;
    }
    if (scaled >= 2147483647.5)
    {
        const double rounded = std::round(scaled);
        return rounded >= 4294967295.0 ? 0xFFFFFFFFu : static_cast<uint32_t>(rounded);
    }
    const long rounded = std::lround(scaled);
    return static_cast<uint32_t>(std::max(1L, rounded));
}

inline uint32_t ClampHealth(uint32_t health, uint32_t maxHealth)
{
    return std::min(health, maxHealth);
}

inline uint32_t FilterSlowRegen(uint32_t previous, uint32_t current, uint32_t maxHealth, float minJumpFraction)
{
    if (current <= previous)
    {
        return current;
    }
    const double threshold = static_cast<double>(maxHealth) * minJumpFraction;
    return static_cast<double>(current - previous) >= threshold ? current : previous;
}