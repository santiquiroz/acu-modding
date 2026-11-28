#pragma once

#include "HardcoreSettings.h"

#include <vector>

class AvatarGearModifierStats;

struct GearStatValue
{
    const char* name;
    float base;
    float current;
};

void ApplyGearTweaks(AvatarGearModifierStats& stats, const GearTweaks& tweaks);
void RestoreGearStats(AvatarGearModifierStats& stats);
void ForgetGearState();
std::vector<GearStatValue> GetGearStatValues(const AvatarGearModifierStats& stats);