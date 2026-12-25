#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "UpscaleMath.h"

struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D12CommandQueue;
struct ID3D12Device;
struct ID3D12Resource;
struct ffxFunctions;

namespace FsrBridge
{
struct Frame
{
    ID3D11Texture2D* color = nullptr;   // render size, RGBA8 UNORM, scene before the UI
    ID3D11Texture2D* depth = nullptr;   // render size, R32_FLOAT device depth
    ID3D11Texture2D* motion = nullptr;  // render size, R16G16_FLOAT, pixels from current to previous
    ID3D11Texture2D* fgMotion = nullptr;
    ID3D11Texture2D* output = nullptr;  // output size, RGBA8 UNORM, receives the upscaled image
    unsigned renderWidth = 0;
    unsigned renderHeight = 0;
    unsigned outputWidth = 0;
    unsigned outputHeight = 0;
    float jitterX = 0.0f;  // render pixels
    float jitterY = 0.0f;
    float frameMs = 16.7f;
    float nearZ = 0.1f;
    float farZ = 5000.0f;
    float fovY = 1.0f;
    bool depthInverted = false;
    bool srgbColor = true;
    float sharpness = 0.0f;  // 0 = no sharpening pass  // the color is tonemapped and sRGB-encoded (the game's RGBA8 scene target)
    bool reset = false;
    bool neural = false;
    int neuralReuse = 0;
    int neuralQueuePriority = 0;
    std::string neuralGpu;
    float neuralIntensity = 1.0f;
    bool neuralSmall = false;
    float neuralReject = 1.0f;
    float neuralTemporal = 0.67f;
    float nrJitterX = 0.0f;
    float nrJitterY = 0.0f;  // render pixels the scene was jittered by, times the nr_jit knob
    int providerMajor = 4;
    bool debug = false;
    CameraBasis camera{};
};

struct Shared
{
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    const ffxFunctions* fn = nullptr;  // functions of the already loaded loader
    ID3D12Resource* depth = nullptr;   // render size, R32_FLOAT, COMMON between frames
    ID3D12Resource* motion = nullptr;  // render size, R16G16_FLOAT, COMMON
    ID3D12Resource* fgMotion = nullptr;
    ID3D12Resource* output = nullptr;  // output size, RGBA8, upscaled scene without UI, COMMON
    Frame lastFrame;                   // parameters of the last good Evaluate
    uint64_t evaluatedFrames = 0;      // +1 per good Evaluate
};

bool Evaluate(ID3D11DeviceContext* immediate, const Frame& frame);
std::optional<Shared> SharedState();  // nullopt while uninitialized or failed
std::string Status();
}
