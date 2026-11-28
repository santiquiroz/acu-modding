#pragma once

#include "HardcoreLogic.h"

struct GearTweaks
{
    Tweak eagleVisionDuration, meleeArmor, rangedArmor, restrictedAreaDetectionTime,
        disguiseRadius, disguiseAddDuration, highProfileNoise, lowProfileNoise, takedownNoise,
        additionalDamageMelee, additionalDamageRanged, healing, fallingDamage, fallingNoise,
        runningNoise, eagleVisionRange;
};

struct HealthTweaks
{
    float maxHealthFraction = 1.0f;
    bool blockSlowRegen = false;
    float regenMinJumpFraction = 0.10f;
};

struct PerceptionTweaks
{
    float witnessRadiusMult = 1.0f;
    float reactionZoneMult = 1.0f;
    float attractionZoneMult = 1.0f;
};

struct HardcoreSettings
{
    bool enabled = false;
    GearTweaks gear;
    HealthTweaks health;
    PerceptionTweaks perception;
};

inline HardcoreSettings PresetVanilla()
{
    HardcoreSettings settings;
    settings.enabled = true;
    return settings;
}

inline HardcoreSettings PresetRealista()
{
    HardcoreSettings settings = PresetVanilla();

    settings.gear.eagleVisionDuration.mult = 0.6f;
    settings.gear.eagleVisionDuration.add = 0.0f;
    settings.gear.meleeArmor.mult = 0.5f;
    settings.gear.meleeArmor.add = -0.25f;
    settings.gear.rangedArmor.mult = 0.5f;
    settings.gear.rangedArmor.add = -0.25f;
    settings.gear.restrictedAreaDetectionTime.mult = 1.0f;
    settings.gear.restrictedAreaDetectionTime.add = 0.0f;
    settings.gear.disguiseRadius.mult = 0.75f;
    settings.gear.disguiseRadius.add = 0.0f;
    settings.gear.disguiseAddDuration.mult = 0.75f;
    settings.gear.disguiseAddDuration.add = 0.0f;
    settings.gear.highProfileNoise.mult = 1.5f;
    settings.gear.highProfileNoise.add = 0.25f;
    settings.gear.lowProfileNoise.mult = 1.5f;
    settings.gear.lowProfileNoise.add = 0.25f;
    settings.gear.takedownNoise.mult = 1.5f;
    settings.gear.takedownNoise.add = 0.25f;
    settings.gear.additionalDamageMelee.mult = 1.0f;
    settings.gear.additionalDamageMelee.add = 0.0f;
    settings.gear.additionalDamageRanged.mult = 1.0f;
    settings.gear.additionalDamageRanged.add = 0.0f;
    settings.gear.healing.mult = 0.5f;
    settings.gear.healing.add = -0.30f;
    settings.gear.fallingDamage.mult = 1.5f;
    settings.gear.fallingDamage.add = 0.25f;
    settings.gear.fallingNoise.mult = 1.5f;
    settings.gear.fallingNoise.add = 0.25f;
    settings.gear.runningNoise.mult = 1.5f;
    settings.gear.runningNoise.add = 0.25f;
    settings.gear.eagleVisionRange.mult = 0.6f;
    settings.gear.eagleVisionRange.add = -0.05f;
    settings.health.maxHealthFraction = 0.75f;
    settings.health.blockSlowRegen = false;
    settings.perception.witnessRadiusMult = 1.3f;
    settings.perception.reactionZoneMult = 1.3f;
    settings.perception.attractionZoneMult = 1.3f;
    return settings;
}

inline HardcoreSettings PresetHardcore()
{
    HardcoreSettings settings = PresetVanilla();

    settings.gear.eagleVisionDuration.mult = 0.4f;
    settings.gear.eagleVisionDuration.add = 0.0f;
    settings.gear.meleeArmor.mult = 0.25f;
    settings.gear.meleeArmor.add = -0.5f;
    settings.gear.rangedArmor.mult = 0.25f;
    settings.gear.rangedArmor.add = -0.5f;
    settings.gear.restrictedAreaDetectionTime.mult = 1.0f;
    settings.gear.restrictedAreaDetectionTime.add = 0.0f;
    settings.gear.disguiseRadius.mult = 0.5f;
    settings.gear.disguiseRadius.add = 0.0f;
    settings.gear.disguiseAddDuration.mult = 0.5f;
    settings.gear.disguiseAddDuration.add = 0.0f;
    settings.gear.highProfileNoise.mult = 2.0f;
    settings.gear.highProfileNoise.add = 0.5f;
    settings.gear.lowProfileNoise.mult = 2.0f;
    settings.gear.lowProfileNoise.add = 0.5f;
    settings.gear.takedownNoise.mult = 2.0f;
    settings.gear.takedownNoise.add = 0.5f;
    settings.gear.additionalDamageMelee.mult = 0.75f;
    settings.gear.additionalDamageMelee.add = -0.15f;
    settings.gear.additionalDamageRanged.mult = 0.75f;
    settings.gear.additionalDamageRanged.add = -0.15f;
    settings.gear.healing.mult = 0.25f;
    settings.gear.healing.add = -0.6f;
    settings.gear.fallingDamage.mult = 2.0f;
    settings.gear.fallingDamage.add = 0.5f;
    settings.gear.fallingNoise.mult = 2.0f;
    settings.gear.fallingNoise.add = 0.5f;
    settings.gear.runningNoise.mult = 2.0f;
    settings.gear.runningNoise.add = 0.5f;
    settings.gear.eagleVisionRange.mult = 0.4f;
    settings.gear.eagleVisionRange.add = -0.1f;
    settings.health.maxHealthFraction = 0.5f;
    settings.health.blockSlowRegen = true;
    settings.perception.witnessRadiusMult = 1.6f;
    settings.perception.reactionZoneMult = 1.6f;
    settings.perception.attractionZoneMult = 1.6f;
    return settings;
}