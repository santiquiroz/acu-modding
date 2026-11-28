#include "pch.h"

#include "HealthTweaks.h"

#include "ACU/CSrvPlayerHealth.h"

namespace
{
TrackedValue<uint32_t> g_maxHealthState;
uint32_t g_previousHealth = 0;
bool g_hasPreviousHealth = false;
}

void ApplyHealthTweaks(CSrvPlayerHealth& health, const HealthTweaks& tweaks)
{
    if (health.maxHealth == 0)
    {
        return;
    }
    const uint32_t baseMax = ObserveBase(g_maxHealthState, health.maxHealth);
    const uint32_t newMax = ScaledMaxHealth(baseMax, tweaks.maxHealthFraction);
    if (health.maxHealth != newMax)
    {
        health.maxHealth = newMax;
    }
    RememberWritten(g_maxHealthState, newMax);

    uint32_t newHealth = ClampHealth(health.health, health.maxHealth);
    if (tweaks.blockSlowRegen)
    {
        const uint32_t previous = g_hasPreviousHealth ? g_previousHealth : newHealth;
        newHealth = FilterSlowRegen(previous, newHealth, health.maxHealth, tweaks.regenMinJumpFraction);
    }
    if (health.health != newHealth)
    {
        health.health = newHealth;
    }
    g_previousHealth = newHealth;
    g_hasPreviousHealth = true;
}

void RestoreHealth(CSrvPlayerHealth& health)
{
    const uint32_t restoredMax = RestoreValue(g_maxHealthState, health.maxHealth);
    if (health.maxHealth != restoredMax)
    {
        health.maxHealth = restoredMax;
    }
    const uint32_t restoredHealth = ClampHealth(health.health, health.maxHealth);
    if (health.health != restoredHealth)
    {
        health.health = restoredHealth;
    }
    g_previousHealth = restoredHealth;
    g_hasPreviousHealth = false;
}

void ForgetHealthState()
{
    g_maxHealthState = {};
    g_previousHealth = 0;
    g_hasPreviousHealth = false;
}