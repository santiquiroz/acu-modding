#include "pch.h"

#include "FrameProbe.h"

#include "Common_Plugins/Common_PluginSide.h"

namespace
{
class ACUUpscalePlugin final : public ACUPluginInterfaceVirtuals
{
public:
    void InitStage_WhenPluginAPIDeemedCompatible() override
    {
    }

    bool InitStage_WhenCodePatchesAreSafeToApply(ACUPluginLoaderInterface&) override
    {
        return true;
    }

    uint64 GetThisPluginVersion() override
    {
        return MAKE_VERSION_NUMBER_UINT64(0, 1, 0, 0);
    }

    void EveryFrameEvenWhenMenuIsClosed() override
    {
        FrameProbe::Tick();
    }
} g_plugin;
}