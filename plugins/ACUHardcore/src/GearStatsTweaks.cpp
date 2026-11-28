#include "pch.h"

#include "GearStatsTweaks.h"

#include "ACU/AvatarGearManager.h"
#include "ACU/AvatarGearModifierStats.h"
#include "ACU/GamePlaySettings.h"

namespace
{
struct GearField
{
    const char* name;
    float AvatarGearModifierStats::*field;
    Tweak GearTweaks::*tweak;
    TrackedValue<float> state;
};

std::array<GearField, 16>& Fields()
{
    static std::array<GearField, 16> fields = {{
        {"eagleVisionDuration", &AvatarGearModifierStats::eagleVisionDuration, &GearTweaks::eagleVisionDuration, {}},
        {"meleeArmor", &AvatarGearModifierStats::meleeArmor, &GearTweaks::meleeArmor, {}},
        {"rangedArmor", &AvatarGearModifierStats::rangedArmor, &GearTweaks::rangedArmor, {}},
        {"restrictedAreaDetectionTime", &AvatarGearModifierStats::restrictedAreaDetectionTime, &GearTweaks::restrictedAreaDetectionTime, {}},
        {"disguiseRadius", &AvatarGearModifierStats::disguiseRadius, &GearTweaks::disguiseRadius, {}},
        {"disguiseAddDuration", &AvatarGearModifierStats::disguiseAddDuration, &GearTweaks::disguiseAddDuration, {}},
        {"highProfileNoise", &AvatarGearModifierStats::highProfileNoise, &GearTweaks::highProfileNoise, {}},
        {"lowProfileNoise", &AvatarGearModifierStats::lowProfileNoise, &GearTweaks::lowProfileNoise, {}},
        {"takedownNoise", &AvatarGearModifierStats::takedownNoise, &GearTweaks::takedownNoise, {}},
        {"additionalDamageMelee", &AvatarGearModifierStats::additionalDamageMelee, &GearTweaks::additionalDamageMelee, {}},
        {"additionalDamageRanged", &AvatarGearModifierStats::additionalDamageRanged, &GearTweaks::additionalDamageRanged, {}},
        {"healing", &AvatarGearModifierStats::healing, &GearTweaks::healing, {}},
        {"fallingDamage", &AvatarGearModifierStats::fallingDamage, &GearTweaks::fallingDamage, {}},
        {"fallingNoise", &AvatarGearModifierStats::fallingNoise, &GearTweaks::fallingNoise, {}},
        {"runningNoise", &AvatarGearModifierStats::runningNoise, &GearTweaks::runningNoise, {}},
        {"eagleVisionRange", &AvatarGearModifierStats::eagleVisionRange, &GearTweaks::eagleVisionRange, {}}
    }};
    return fields;
}
}

AvatarGearManager* FindGearManager()
{
    auto* gps = GamePlaySettings::GetSingleton();
    if (!gps || !gps->sharedPtr_AvatarGearManager)
    {
        return nullptr;
    }
    return gps->sharedPtr_AvatarGearManager->GetPtr();
}

void ApplyGearTweaks(AvatarGearModifierStats& stats, const GearTweaks& tweaks)
{
    for (GearField& entry : Fields())
    {
        float& current = stats.*entry.field;
        const float base = ObserveBase(entry.state, current);
        const float value = ApplyTweak(base, tweaks.*entry.tweak);
        if (value != current)
        {
            current = value;
        }
        RememberWritten(entry.state, value);
    }
}

void RestoreGearStats(AvatarGearModifierStats& stats)
{
    for (GearField& entry : Fields())
    {
        float& current = stats.*entry.field;
        const float value = RestoreValue(entry.state, current);
        if (value != current)
        {
            current = value;
        }
    }
}

void ForgetGearState()
{
    for (GearField& entry : Fields())
    {
        entry.state = {};
    }
}

std::vector<GearStatValue> GetGearStatValues(const AvatarGearModifierStats& stats)
{
    std::vector<GearStatValue> values;
    values.reserve(Fields().size());
    for (const GearField& entry : Fields())
    {
        const float current = stats.*entry.field;
        values.push_back({entry.name, entry.state.hasBase ? entry.state.base : current, current});
    }
    return values;
}