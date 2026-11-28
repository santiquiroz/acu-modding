#pragma once

#include "HardcoreSettings.h"

#include <vector>

class AvatarGearModifierStats;
class AvatarGearManager;

struct GearStatValue
{
    const char* name;
    float base;
    float current;
};

void ApplyGearTweaks(AvatarGearModifierStats& stats, const GearTweaks& tweaks);
void RestoreGearStats(AvatarGearModifierStats& stats);
void ForgetGearState();
AvatarGearManager* FindGearManager();
std::vector<GearStatValue> GetGearStatValues(const AvatarGearModifierStats& stats);