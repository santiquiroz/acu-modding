#include "pch.h"

#include "CameraJitter.h"
#include "FramePresenter.h"
#include "FrameProbe.h"
#include "FrameStats.h"
#include "MatrixHunt.h"
#include "MouseProbe.h"
#include "SceneControl.h"
#include "SceneSize.h"
#include "StripViewport.h"
#include "UpscalePass.h"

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
        return MAKE_VERSION_NUMBER_UINT64(0, 3, 0, 0);
    }

    void EveryFrameEvenWhenMenuIsClosed() override
    {
        SceneSize::EndFrame();
        FrameStats::Tick();
        FrameProbe::Tick();
        UpscalePass::Tick();
        FramePresenter::Tick();
        CameraJitter::Tick();
        MatrixHunt::Tick();
        MouseProbe::Tick();
        SceneControl::Tick();
        StripViewport::Tick();
    }

    void EveryFrameWhenMenuIsOpen() override
    {
        UpscalePass::DrawMenu();
        ImGui::TextUnformatted(FramePresenter::Status().c_str());
    }
} g_plugin;
}