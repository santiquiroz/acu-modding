#pragma once

#include "HardcoreSettings.h"

class ReactionManager;

void ApplyPerceptionTweaks(ReactionManager& manager, const PerceptionTweaks& tweaks);
void RestorePerception(ReactionManager& manager);
void ForgetPerceptionState();