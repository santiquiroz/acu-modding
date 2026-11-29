#include "pch.h"

#include "HardcoreMenu.h"
#include "HardcoreSettingsJson.h"
#include "GearStatsTweaks.h"
#include "HealthTweaks.h"
#include "PerceptionTweaks.h"
#include "DxDiagBlock.h"
#include "BorderlessWindow.h"

#include <fstream>

#include "ACU/ACUGetSingletons.h"
#include "ACU/AvatarGearManager.h"
#include "ACU/CSrvPlayerHealth.h"
#include "ACU/ReactionManager.h"
#include "Common_Plugins/Common_PluginSide.h"

namespace
{
HardcoreSettings g_settings;
std::filesystem::path g_configPath;
AvatarGearManager* g_gearManager = nullptr;
CSrvPlayerHealth* g_playerHealth = nullptr;
ReactionManager* g_reactionManager = nullptr;
uint64_t g_frameCounter = 0;
bool g_wasEnabled = false;

void UpdateTrackedPointers(AvatarGearManager* gearManager, CSrvPlayerHealth* playerHealth, ReactionManager* reactionManager)
{
    if (g_gearManager != gearManager)
    {
        ForgetGearState();
        g_gearManager = gearManager;
    }
    if (g_playerHealth != playerHealth)
    {
        ForgetHealthState();
        g_playerHealth = playerHealth;
    }
    if (g_reactionManager != reactionManager)
    {
        ForgetPerceptionState();
        g_reactionManager = reactionManager;
    }
}

void RestoreCurrentValues(AvatarGearManager* gearManager, CSrvPlayerHealth* playerHealth, ReactionManager* reactionManager)
{
    if (gearManager)
    {
        RestoreGearStats(gearManager->gearModifierStats);
    }
    if (playerHealth)
    {
        RestoreHealth(*playerHealth);
    }
    if (reactionManager)
    {
        RestorePerception(*reactionManager);
    }
    else
    {
        ForgetPerceptionState();
    }
}

class ACUHardcorePlugin final : public ACUPluginInterfaceVirtuals
{
public:
    void InitStage_WhenPluginAPIDeemedCompatible() override
    {
        g_configPath = AbsolutePathInThisDLLDirectory("ACUHardcore-config.json");
        if (auto loaded = LoadSettings(g_configPath))
        {
            g_settings = *loaded;
        }
        else
        {
            g_settings = HardcoreSettings{};
            if (!std::filesystem::exists(g_configPath))
            {
                SaveSettings(g_configPath, g_settings);
            }
        }
    }

    bool InitStage_WhenCodePatchesAreSafeToApply(ACUPluginLoaderInterface&) override
    {
        const bool blocked = InstallDxDiagBlock();
        std::ofstream log(AbsolutePathInThisDLLDirectory("ACUHardcore-dxdiag.log"));
        log << "DxDiag block: " << (blocked ? "installed" : "FAILED") << "\n";
        StartBorderlessWatcher();
        return true;
    }

    uint64 GetThisPluginVersion() override
    {
        return MAKE_VERSION_NUMBER_UINT64(0, 1, 0, 0);
    }

    void EveryFrameEvenWhenMenuIsClosed() override
    {
        AvatarGearManager* gearManager = FindGearManager();
        CSrvPlayerHealth* playerHealth = ACU::GetPlayerHealth();
        ReactionManager* reactionManager = ReactionManager::GetSingleton();
        UpdateTrackedPointers(gearManager, playerHealth, reactionManager);

        if (g_settings.enabled)
        {
            if (playerHealth)
            {
                ApplyHealthTweaks(*playerHealth, g_settings.health);
            }
            if (gearManager)
            {
                ApplyGearTweaks(gearManager->gearModifierStats, g_settings.gear);
            }
            if (++g_frameCounter % 30 == 0 && reactionManager)
            {
                ApplyPerceptionTweaks(*reactionManager, g_settings.perception);
            }
        }
        else if (g_wasEnabled)
        {
            RestoreCurrentValues(gearManager, playerHealth, reactionManager);
        }
        g_wasEnabled = g_settings.enabled;
    }

    void EveryFrameWhenMenuIsOpen() override
    {
        if (DrawHardcoreMenu(g_settings))
        {
            SaveSettings(g_configPath, g_settings);
        }
    }
} g_plugin;
}