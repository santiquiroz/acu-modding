#pragma once

#include "HardcoreSettings.h"

class CSrvPlayerHealth;

void ApplyHealthTweaks(CSrvPlayerHealth& health, const HealthTweaks& tweaks);
void RestoreHealth(CSrvPlayerHealth& health);
void ForgetHealthState();