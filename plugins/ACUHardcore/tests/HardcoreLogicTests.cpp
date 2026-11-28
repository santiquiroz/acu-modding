#include "../src/HardcoreLogic.h"
#include "../src/HardcoreSettings.h"

namespace
{
bool Check(bool condition)
{
    return condition;
}

bool AllGearTweaksAreIdentity(const GearTweaks& gear)
{
    return IsIdentity(gear.eagleVisionDuration)
        && IsIdentity(gear.meleeArmor)
        && IsIdentity(gear.rangedArmor)
        && IsIdentity(gear.restrictedAreaDetectionTime)
        && IsIdentity(gear.disguiseRadius)
        && IsIdentity(gear.disguiseAddDuration)
        && IsIdentity(gear.highProfileNoise)
        && IsIdentity(gear.lowProfileNoise)
        && IsIdentity(gear.takedownNoise)
        && IsIdentity(gear.additionalDamageMelee)
        && IsIdentity(gear.additionalDamageRanged)
        && IsIdentity(gear.healing)
        && IsIdentity(gear.fallingDamage)
        && IsIdentity(gear.fallingNoise)
        && IsIdentity(gear.runningNoise)
        && IsIdentity(gear.eagleVisionRange);
}

bool AllGearAddsAreInRange(const GearTweaks& gear)
{
    return gear.eagleVisionDuration.add >= -0.6f && gear.eagleVisionDuration.add <= 0.6f
        && gear.meleeArmor.add >= -0.6f && gear.meleeArmor.add <= 0.6f
        && gear.rangedArmor.add >= -0.6f && gear.rangedArmor.add <= 0.6f
        && gear.restrictedAreaDetectionTime.add >= -0.6f && gear.restrictedAreaDetectionTime.add <= 0.6f
        && gear.disguiseRadius.add >= -0.6f && gear.disguiseRadius.add <= 0.6f
        && gear.disguiseAddDuration.add >= -0.6f && gear.disguiseAddDuration.add <= 0.6f
        && gear.highProfileNoise.add >= -0.6f && gear.highProfileNoise.add <= 0.6f
        && gear.lowProfileNoise.add >= -0.6f && gear.lowProfileNoise.add <= 0.6f
        && gear.takedownNoise.add >= -0.6f && gear.takedownNoise.add <= 0.6f
        && gear.additionalDamageMelee.add >= -0.6f && gear.additionalDamageMelee.add <= 0.6f
        && gear.additionalDamageRanged.add >= -0.6f && gear.additionalDamageRanged.add <= 0.6f
        && gear.healing.add >= -0.6f && gear.healing.add <= 0.6f
        && gear.fallingDamage.add >= -0.6f && gear.fallingDamage.add <= 0.6f
        && gear.fallingNoise.add >= -0.6f && gear.fallingNoise.add <= 0.6f
        && gear.runningNoise.add >= -0.6f && gear.runningNoise.add <= 0.6f
        && gear.eagleVisionRange.add >= -0.6f && gear.eagleVisionRange.add <= 0.6f;
}
}

int main()
{
    if (!Check(ApplyTweak(2.0f, {1.5f, 0.5f}) == 3.5f)) return 1;
    if (!Check(IsIdentity({}))) return 1;

    TrackedValue<float> tracked;
    if (!Check(ObserveBase(tracked, 10.0f) == 10.0f)) return 1;
    RememberWritten(tracked, 15.0f);
    if (!Check(ObserveBase(tracked, 15.0f) == 10.0f)) return 1;
    if (!Check(ObserveBase(tracked, 20.0f) == 20.0f)) return 1;

    tracked = {};
    if (!Check(ObserveBase(tracked, 10.0f) == 10.0f)) return 1;
    RememberWritten(tracked, 15.0f);
    if (!Check(RestoreValue(tracked, 15.0f) == 10.0f)) return 1;
    if (!Check(!tracked.hasBase)) return 1;
    if (!Check(ObserveBase(tracked, 10.0f) == 10.0f)) return 1;
    RememberWritten(tracked, 15.0f);
    if (!Check(RestoreValue(tracked, 20.0f) == 20.0f)) return 1;
    if (!Check(!tracked.hasBase)) return 1;

    if (!Check(ScaledMaxHealth(400, 0.5f) == 200)) return 1;
    if (!Check(ScaledMaxHealth(400, 0.75f) == 300)) return 1;
    if (!Check(ScaledMaxHealth(0, 0.5f) == 1)) return 1;
    if (!Check(ScaledMaxHealth(1, 0.1f) == 1)) return 1;
    if (!Check(FilterSlowRegen(100, 105, 400, 0.10f) == 100)) return 1;
    if (!Check(FilterSlowRegen(100, 160, 400, 0.10f) == 160)) return 1;
    if (!Check(FilterSlowRegen(100, 80, 400, 0.10f) == 80)) return 1;

    const HardcoreSettings vanilla = PresetVanilla();
    if (!Check(vanilla.enabled)) return 1;
    if (!Check(AllGearTweaksAreIdentity(vanilla.gear))) return 1;
    if (!Check(vanilla.health.maxHealthFraction == 1.0f)) return 1;
    if (!Check(!vanilla.health.blockSlowRegen)) return 1;
    if (!Check(vanilla.perception.witnessRadiusMult == 1.0f
        && vanilla.perception.reactionZoneMult == 1.0f
        && vanilla.perception.attractionZoneMult == 1.0f)) return 1;

    const HardcoreSettings realista = PresetRealista();
    const HardcoreSettings hardcore = PresetHardcore();
    if (!Check(std::fabs(ApplyTweak(0.0f, realista.gear.meleeArmor) - -0.25f) < 1e-5f)) return 1;
    if (!Check(std::fabs(ApplyTweak(0.0f, realista.gear.healing) - -0.30f) < 1e-5f)) return 1;
    if (!Check(std::fabs(ApplyTweak(0.05f, realista.gear.runningNoise) - 0.325f) < 1e-5f)) return 1;
    if (!Check(std::fabs(ApplyTweak(0.0f, hardcore.gear.rangedArmor) - -0.5f) < 1e-5f)) return 1;
    if (!Check(std::fabs(ApplyTweak(0.4f, hardcore.gear.meleeArmor) - -0.4f) < 1e-5f)) return 1;
    if (!Check(AllGearAddsAreInRange(realista.gear))) return 1;
    if (!Check(AllGearAddsAreInRange(hardcore.gear))) return 1;
    if (!Check(IsIdentity(realista.gear.restrictedAreaDetectionTime))) return 1;
    if (!Check(PresetHardcore().health.blockSlowRegen)) return 1;
    return 0;
}