#include "pch.h"

#include "HardcoreSettingsJson.h"

#include "SimpleJSON/json.hpp"
#include "Serialization/ToFromFile/ToFromFile.h"

namespace
{
json::JSON* FindObject(json::JSON* parent, const char* key)
{
    if (!parent || !parent->IsObject())
    {
        return nullptr;
    }
    json::JSON* value = parent->FindByKey(key);
    return value && value->IsObject() ? value : nullptr;
}

float ReadFloat(json::JSON* parent, const char* key, float fallback)
{
    if (!parent || !parent->IsObject())
    {
        return fallback;
    }
    json::JSON* value = parent->FindByKey(key);
    if (!value)
    {
        return fallback;
    }
    if (value->IsFloat())
    {
        return static_cast<float>(value->ToFloat());
    }
    if (value->IsInteger())
    {
        return static_cast<float>(value->ToInt());
    }
    return fallback;
}

bool ReadBool(json::JSON* parent, const char* key, bool fallback)
{
    if (!parent || !parent->IsObject())
    {
        return fallback;
    }
    json::JSON* value = parent->FindByKey(key);
    return value && value->IsBool() ? value->ToBool() : fallback;
}

void WriteTweak(json::JSON& parent, const char* key, const Tweak& tweak)
{
    json::JSON& value = parent[key];
    value["mult"] = tweak.mult;
    value["add"] = tweak.add;
}

Tweak ReadTweak(json::JSON* parent, const char* key, Tweak fallback)
{
    json::JSON* value = FindObject(parent, key);
    fallback.mult = ReadFloat(value, "mult", fallback.mult);
    fallback.add = ReadFloat(value, "add", fallback.add);
    return fallback;
}

void WriteGear(json::JSON& target, const GearTweaks& gear)
{
#define WRITE_TWEAK(name) WriteTweak(target, #name, gear.name)
    WRITE_TWEAK(eagleVisionDuration);
    WRITE_TWEAK(meleeArmor);
    WRITE_TWEAK(rangedArmor);
    WRITE_TWEAK(restrictedAreaDetectionTime);
    WRITE_TWEAK(disguiseRadius);
    WRITE_TWEAK(disguiseAddDuration);
    WRITE_TWEAK(highProfileNoise);
    WRITE_TWEAK(lowProfileNoise);
    WRITE_TWEAK(takedownNoise);
    WRITE_TWEAK(additionalDamageMelee);
    WRITE_TWEAK(additionalDamageRanged);
    WRITE_TWEAK(healing);
    WRITE_TWEAK(fallingDamage);
    WRITE_TWEAK(fallingNoise);
    WRITE_TWEAK(runningNoise);
    WRITE_TWEAK(eagleVisionRange);
#undef WRITE_TWEAK
}

void ReadGear(json::JSON* source, GearTweaks& gear)
{
#define READ_TWEAK(name) gear.name = ReadTweak(source, #name, gear.name)
    READ_TWEAK(eagleVisionDuration);
    READ_TWEAK(meleeArmor);
    READ_TWEAK(rangedArmor);
    READ_TWEAK(restrictedAreaDetectionTime);
    READ_TWEAK(disguiseRadius);
    READ_TWEAK(disguiseAddDuration);
    READ_TWEAK(highProfileNoise);
    READ_TWEAK(lowProfileNoise);
    READ_TWEAK(takedownNoise);
    READ_TWEAK(additionalDamageMelee);
    READ_TWEAK(additionalDamageRanged);
    READ_TWEAK(healing);
    READ_TWEAK(fallingDamage);
    READ_TWEAK(fallingNoise);
    READ_TWEAK(runningNoise);
    READ_TWEAK(eagleVisionRange);
#undef READ_TWEAK
}
}

std::optional<HardcoreSettings> LoadSettings(const std::filesystem::path& path)
{
    try
    {
        if (!std::filesystem::exists(path))
        {
            return std::nullopt;
        }
        json::JSON source = json::FromFile(path);
        if (!source.IsObject())
        {
            return std::nullopt;
        }

        HardcoreSettings settings;
        settings.enabled = ReadBool(&source, "enabled", settings.enabled);
        ReadGear(FindObject(&source, "gear"), settings.gear);

        json::JSON* health = FindObject(&source, "health");
        settings.health.maxHealthFraction = ReadFloat(health, "maxHealthFraction", settings.health.maxHealthFraction);
        settings.health.blockSlowRegen = ReadBool(health, "blockSlowRegen", settings.health.blockSlowRegen);
        settings.health.regenMinJumpFraction = ReadFloat(health, "regenMinJumpFraction", settings.health.regenMinJumpFraction);

        json::JSON* perception = FindObject(&source, "perception");
        settings.perception.witnessRadiusMult = ReadFloat(perception, "witnessRadiusMult", settings.perception.witnessRadiusMult);
        settings.perception.reactionZoneMult = ReadFloat(perception, "reactionZoneMult", settings.perception.reactionZoneMult);
        settings.perception.attractionZoneMult = ReadFloat(perception, "attractionZoneMult", settings.perception.attractionZoneMult);
        return settings;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

bool SaveSettings(const std::filesystem::path& path, const HardcoreSettings& settings)
{
    json::JSON target;
    target["enabled"] = settings.enabled;
    WriteGear(target["gear"], settings.gear);

    json::JSON& health = target["health"];
    health["maxHealthFraction"] = settings.health.maxHealthFraction;
    health["blockSlowRegen"] = settings.health.blockSlowRegen;
    health["regenMinJumpFraction"] = settings.health.regenMinJumpFraction;

    json::JSON& perception = target["perception"];
    perception["witnessRadiusMult"] = settings.perception.witnessRadiusMult;
    perception["reactionZoneMult"] = settings.perception.reactionZoneMult;
    perception["attractionZoneMult"] = settings.perception.attractionZoneMult;
    return json::ToFile(target, path);
}