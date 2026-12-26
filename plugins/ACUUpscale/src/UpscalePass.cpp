#include "pch.h"

#include "UpscalePass.h"

#include "CameraJitter.h"
#include "ControlLine.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "FsrBridge.h"
#include "HudlessScene.h"
#include "ObjectMotion.h"
#include "PluginRuntime.h"
#include "SceneSize.h"
#include "UpscaleComposite.h"
#include "UpscaleMath.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>

#include "Common_Plugins/Common_PluginSide.h"

using Microsoft::WRL::ComPtr;

namespace
{
namespace D = D3D11VtableIndices;

constexpr int kControlPollFrames = 30;
constexpr int kDumpEveryEvaluations = 600;
constexpr UINT kThreadGroupSize = 8;
constexpr UINT kUiLayerSamples = 2;
constexpr UINT kDumpPoints = 5;
constexpr char kFrameDumpTrigger[] = "ACUUpscale-dumpframe.txt";
constexpr char kControlFile[] = "ACUUpscale-fsr.txt";
// Measured in game: FSR's native AA is soft while the camera moves; 0.5 brings the detail back without halos.
constexpr float kDefaultSharpness = 0.5f;
constexpr int kFrameDumpFrames = 2;
// Jittering frames FSR never resolves breaks the lighting (seen without ReShade's proxy: only the immediate context is hooked).
constexpr int kJitterGraceFrames = 30;
constexpr UINT kDumpBytesPerPixel = 4;

// Writes FSR's depth input and camera motion vectors (render pixels, current -> previous) from the scene depth.
constexpr char kMotionShader[] = R"(
Texture2D<float> SceneDepth : register(t0);
RWTexture2D<float> DeviceDepth : register(u0);
RWTexture2D<float2> Motion : register(u1);
cbuffer Params : register(b0)
{
    float4 row0; float4 row1; float4 row2; float4 row3;
    float2 renderSize; float2 jitter;
    float reversedDepth; float useMotion; float2 unused;
};
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)renderSize.x || id.y >= (uint)renderSize.y) return;
    float depth = SceneDepth[id.xy];
    DeviceDepth[id.xy] = depth;
    float2 pixel = float2(id.xy) + 0.5 - jitter;
    float2 ndc = float2(pixel.x / renderSize.x * 2.0 - 1.0, 1.0 - pixel.y / renderSize.y * 2.0);
    float4 clip = float4(ndc, reversedDepth > 0.5 ? 1.0 - depth : depth, 1.0);
    float4 previous = float4(dot(row0, clip), dot(row1, clip), dot(row2, clip), dot(row3, clip));
    float2 previousNdc = previous.xy / previous.w;
    float2 previousPixel = float2((previousNdc.x + 1.0) * 0.5 * renderSize.x, (1.0 - previousNdc.y) * 0.5 * renderSize.y);
    Motion[id.xy] = useMotion > 0.5 ? previousPixel - pixel : float2(0.0, 0.0);
}
)";

// FSR writes its own data into the output's alpha; the game keeps 0 there and reads it back (the image brightens
// frame after frame), so only FSR's RGB goes back into the scene.
constexpr char kMergeShader[] = R"(
Texture2D<float4> Upscaled : register(t0);
Texture2D<float4> Original : register(t1);
RWTexture2D<float4> Merged : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    Merged[id.xy] = float4(Upscaled[id.xy].rgb, Original[id.xy].a);
}
)";

struct Options
{
    bool enabled = false;
    bool reversedDepth = true;
    bool flipJitter = false;
    bool motion = true;
    bool srgb = false;
    bool evaluateCamera = false;
    bool fgCamera = true;
    bool jitter = false;
    bool apply = true;
    bool present12 = false;
    bool framegen = false;
    bool hudless = false;
    bool fgObjectMotion = true;
    float sharpness = kDefaultSharpness;
    bool neural = false;
    int neuralReuse = 0;
    int neuralQueuePriority = 0;
    std::string neuralGpu;
    float neuralIntensity = 1.0f;
    bool neuralSmall = false;
    float neuralJitter = 1.0f;
    float neuralReject = 1.0f;
    float neuralTemporal = 0.67f;
    float uiGain = 64.0f;
    bool uiMask = false;
    int providerMajor = 4;
    bool fsrDebug = false;
    bool warmup = true;
};

struct MotionParams
{
    float rows[16];
    float renderSize[2];
    float jitter[2];
    float reversedDepth;
    float useMotion;
    float unused[2];
};

struct ComputeState
{
    ComPtr<ID3D11ComputeShader> shader;
    ID3D11ShaderResourceView* views[2] = {};
    ID3D11UnorderedAccessView* targets[2] = {};
    ComPtr<ID3D11Buffer> constants;
};

// Everything below except g_options is touched only on the game's render thread (immediate context and present).
struct Pass
{
    ID3D11DeviceContext* immediate = nullptr;
    ComPtr<ID3D11Texture2D> sceneColor;
    ComPtr<ID3D11Texture2D> sceneDepth;
    ComPtr<ID3D11Texture2D> depthSource;
    ComPtr<ID3D11ShaderResourceView> depthView;
    ComPtr<ID3D11Texture2D> deviceDepth;
    ComPtr<ID3D11UnorderedAccessView> deviceDepthTarget;
    ComPtr<ID3D11Texture2D> motion;
    ComPtr<ID3D11UnorderedAccessView> motionTarget;
    ComPtr<ID3D11Texture2D> dumpStaging;
    ComPtr<ID3D11Texture2D> upscaled;
    ComPtr<ID3D11ShaderResourceView> upscaledView;
    ComPtr<ID3D11Texture2D> inputCopy;
    ComPtr<ID3D11ShaderResourceView> inputCopyView;
    ComPtr<ID3D11Texture2D> merged;
    ComPtr<ID3D11UnorderedAccessView> mergedTarget;
    ComPtr<ID3D11ComputeShader> mergeShader;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Buffer> constants;
    UINT renderWidth = 0;
    UINT renderHeight = 0;
    UINT displayWidth = 0;
    UINT displayHeight = 0;
    bool composite = false;
    std::optional<Matrix16> previousViewProjection;
    std::optional<Matrix16> previousCamera;
    std::chrono::steady_clock::time_point lastEvaluation{};
    bool evaluatedThisFrame = false;
    bool reset = true;
    bool failed = false;
    int evaluations = 0;
    int frameDumpsLeft = 0;
    int cameraDiffs = 0;
    int cameraSamples = 0;
    int frameDumpIndex = 0;
    std::string lastProblem;
};

Pass g_pass;
std::mutex g_optionsMutex;
Options g_options;
std::atomic<bool> g_enabled{false};
void* g_originalOMSetRenderTargets = nullptr;
void* g_originalClearRenderTargetView = nullptr;
bool g_installed = false;
int g_framesUntilPoll = 0;
int g_framesSinceEvaluation = kJitterGraceFrames;

void Problem(const std::string& text)
{
    if (text != g_pass.lastProblem)
    {
        Log("upscale: " + text);
        g_pass.lastProblem = text;
    }
}

Options CurrentOptions()
{
    std::lock_guard lock(g_optionsMutex);
    return g_options;
}

std::optional<D3D11_TEXTURE2D_DESC> TextureDesc(ID3D11View* view, ComPtr<ID3D11Texture2D>& texture)
{
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    if (FAILED(resource.As(&texture)))
    {
        return std::nullopt;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc;
}

bool IsSceneSize(const D3D11_TEXTURE2D_DESC& desc)
{
    return SceneSize::Matches(desc.Width, desc.Height);
}

bool IsSceneColor(const D3D11_TEXTURE2D_DESC& desc)
{
    const bool rgba8 = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
    return rgba8 && desc.SampleDesc.Count == 1 && IsSceneSize(desc);
}

// The scene depth is the one bound with the HDR lighting target; later passes bind other render-size depths
// (the final pass before the UI uses a stencil-only one whose depth is never written).
void TrackSceneTargets(UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    if (count == 0 || !views || !views[0])
    {
        return;
    }
    SceneSize::Observe(count, views, depth);
    ComPtr<ID3D11Texture2D> target;
    const auto targetDesc = TextureDesc(views[0], target);
    if (!targetDesc)
    {
        return;
    }
    if (IsSceneColor(*targetDesc))
    {
        g_pass.sceneColor = target;
    }
    ComPtr<ID3D11Texture2D> depthTexture;
    const auto depthDesc = depth ? TextureDesc(depth, depthTexture) : std::nullopt;
    if (!depthDesc || targetDesc->Format != DXGI_FORMAT_R16G16B16A16_FLOAT || !IsSceneSize(*depthDesc))
    {
        return;
    }
    if (depthDesc->SampleDesc.Count != 1)
    {
        Problem("the scene uses MSAA; FSR needs Anti-Aliasing set to Off in the game's graphics options");
        return;
    }
    g_pass.sceneDepth = depthTexture;
}

DXGI_FORMAT DepthReadFormat(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

bool CreateTarget(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height, ComPtr<ID3D11Texture2D>& texture,
    ComPtr<ID3D11UnorderedAccessView>& target)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture))
        && SUCCEEDED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &target));
}

bool CreateReadable(ID3D11Device* device, DXGI_FORMAT format, UINT width, UINT height, ComPtr<ID3D11Texture2D>& texture,
    ComPtr<ID3D11ShaderResourceView>& view)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture))
        && SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
}

bool CreateDumpStaging(ID3D11Device* device)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kDumpPoints;
    desc.Height = 1;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &g_pass.dumpStaging));
}

bool CompileCompute(ID3D11Device* device, const char* source, size_t length, const char* name, ComPtr<ID3D11ComputeShader>& shader)
{
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(source, length, name, nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        Problem(std::string(name) + " failed to compile: " + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    return SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
}

bool CreateShader(ID3D11Device* device)
{
    if (!CompileCompute(device, kMotionShader, sizeof(kMotionShader) - 1, "ACUUpscaleMotion", g_pass.shader)
        || !CompileCompute(device, kMergeShader, sizeof(kMergeShader) - 1, "ACUUpscaleMerge", g_pass.mergeShader))
    {
        return false;
    }
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(MotionParams);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(device->CreateBuffer(&constants, nullptr, &g_pass.constants));
}

bool EnsureDepthView(ID3D11Device* device)
{
    if (g_pass.depthSource == g_pass.sceneDepth && g_pass.depthView)
    {
        return true;
    }
    D3D11_TEXTURE2D_DESC desc{};
    g_pass.sceneDepth->GetDesc(&desc);
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DepthReadFormat(desc.Format);
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    g_pass.depthView.Reset();
    if (view.Format == DXGI_FORMAT_UNKNOWN || !(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)
        || FAILED(device->CreateShaderResourceView(g_pass.sceneDepth.Get(), &view, &g_pass.depthView)))
    {
        Problem("scene depth cannot be read (format " + std::to_string(desc.Format) + ", bind 0x" + std::to_string(desc.BindFlags) + ")");
        return false;
    }
    g_pass.depthSource = g_pass.sceneDepth;
    Log("upscale: scene depth format " + std::to_string(desc.Format) + " read as " + std::to_string(view.Format));
    return true;
}

bool EnsureResources(ID3D11Device* device, UINT renderWidth, UINT renderHeight, UINT displayWidth, UINT displayHeight)
{
    if (!g_pass.shader && !CreateShader(device))
    {
        return false;
    }
    if (!g_pass.dumpStaging && !CreateDumpStaging(device))
    {
        return false;
    }
    g_pass.composite = NeedsComposite(renderWidth, renderHeight, displayWidth, displayHeight);
    if (g_pass.renderWidth != renderWidth || g_pass.renderHeight != renderHeight || g_pass.displayWidth != displayWidth
        || g_pass.displayHeight != displayHeight)
    {
        g_pass.renderWidth = renderWidth;
        g_pass.renderHeight = renderHeight;
        g_pass.displayWidth = displayWidth;
        g_pass.displayHeight = displayHeight;
        g_pass.reset = true;
        UpscaleComposite::Reset();
        HudlessScene::Reset();
        ObjectMotion::Reset();
        if (g_pass.composite)
        {
            Log("upscale: render " + std::to_string(renderWidth) + "x" + std::to_string(renderHeight) + " -> display "
                + std::to_string(displayWidth) + "x" + std::to_string(displayHeight) + " (composite)");
        }
        else
        {
            Log("upscale: render " + std::to_string(renderWidth) + "x" + std::to_string(renderHeight)
                + " equals the swapchain: internal resolution is off (ACU.ini WindowMode=1 + Stretching=1 and a "
                  "smaller resolution in GFXSettings.ACU.xml); the neural filter stays off");
        }
        const UINT outWidth = g_pass.composite ? displayWidth : renderWidth;
        const UINT outHeight = g_pass.composite ? displayHeight : renderHeight;
        if (!CreateTarget(device, DXGI_FORMAT_R32_FLOAT, renderWidth, renderHeight, g_pass.deviceDepth, g_pass.deviceDepthTarget)
            || !CreateTarget(device, DXGI_FORMAT_R16G16_FLOAT, renderWidth, renderHeight, g_pass.motion, g_pass.motionTarget)
            || !CreateTarget(device, DXGI_FORMAT_R8G8B8A8_UNORM, renderWidth, renderHeight, g_pass.merged, g_pass.mergedTarget)
            || !CreateReadable(device, DXGI_FORMAT_R8G8B8A8_UNORM, outWidth, outHeight, g_pass.upscaled, g_pass.upscaledView)
            || !CreateReadable(device, DXGI_FORMAT_R8G8B8A8_UNORM, renderWidth, renderHeight, g_pass.inputCopy, g_pass.inputCopyView))
        {
            Problem("cannot create depth/motion targets");
            return false;
        }
    }
    return EnsureDepthView(device);
}

ComputeState SaveComputeState(ID3D11DeviceContext* context)
{
    ComputeState state;
    context->CSGetShader(&state.shader, nullptr, nullptr);
    context->CSGetShaderResources(0, 2, state.views);
    context->CSGetUnorderedAccessViews(0, 2, state.targets);
    context->CSGetConstantBuffers(0, 1, &state.constants);
    return state;
}

void RestoreComputeState(ID3D11DeviceContext* context, ComputeState& state)
{
    const UINT keepCounts[2] = {UINT(-1), UINT(-1)};
    context->CSSetShader(state.shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 2, state.views);
    context->CSSetUnorderedAccessViews(0, 2, state.targets, keepCounts);
    ID3D11Buffer* constants = state.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    for (ID3D11ShaderResourceView* view : state.views)
    {
        if (view)
        {
            view->Release();
        }
    }
    for (ID3D11UnorderedAccessView* target : state.targets)
    {
        if (target)
        {
            target->Release();
        }
    }
}

Matrix16 CurrentToPrevious(const Matrix16& current)
{
    return ::CurrentToPrevious(g_pass.previousViewProjection.value_or(current), current);
}

bool WriteParams(ID3D11DeviceContext* context, const Matrix16& currentToPrevious, PixelOffset jitter, const Options& options)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(g_pass.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        return false;
    }
    MotionParams params{};
    for (int row = 0; row < 4; ++row)
    {
        for (int column = 0; column < 4; ++column)
        {
            params.rows[row * 4 + column] = currentToPrevious.m[column * 4 + row];
        }
    }
    params.renderSize[0] = static_cast<float>(g_pass.renderWidth);
    params.renderSize[1] = static_cast<float>(g_pass.renderHeight);
    params.jitter[0] = jitter.x;
    params.jitter[1] = jitter.y;
    params.reversedDepth = options.reversedDepth ? 1.0f : 0.0f;
    params.useMotion = options.motion ? 1.0f : 0.0f;
    std::memcpy(mapped.pData, &params, sizeof(params));
    context->Unmap(g_pass.constants.Get(), 0);
    return true;
}

void DispatchMotion(ID3D11DeviceContext* context)
{
    ComputeState saved = SaveComputeState(context);
    context->CSSetShader(g_pass.shader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* view = g_pass.depthView.Get();
    context->CSSetShaderResources(0, 1, &view);
    ID3D11UnorderedAccessView* targets[2] = {g_pass.deviceDepthTarget.Get(), g_pass.motionTarget.Get()};
    context->CSSetUnorderedAccessViews(0, 2, targets, nullptr);
    ID3D11Buffer* constants = g_pass.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
    context->Dispatch((g_pass.renderWidth + kThreadGroupSize - 1) / kThreadGroupSize, (g_pass.renderHeight + kThreadGroupSize - 1) / kThreadGroupSize, 1);
    ID3D11UnorderedAccessView* none[2] = {};
    context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    RestoreComputeState(context, saved);
}

void DispatchMerge(ID3D11DeviceContext* context)
{
    ComputeState saved = SaveComputeState(context);
    context->CSSetShader(g_pass.mergeShader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[2] = {g_pass.upscaledView.Get(), g_pass.inputCopyView.Get()};
    context->CSSetShaderResources(0, 2, views);
    ID3D11UnorderedAccessView* targets[2] = {g_pass.mergedTarget.Get(), nullptr};
    context->CSSetUnorderedAccessViews(0, 2, targets, nullptr);
    context->Dispatch((g_pass.renderWidth + kThreadGroupSize - 1) / kThreadGroupSize, (g_pass.renderHeight + kThreadGroupSize - 1) / kThreadGroupSize, 1);
    ID3D11ShaderResourceView* noViews[2] = {};
    context->CSSetShaderResources(0, 2, noViews);
    ID3D11UnorderedAccessView* none[2] = {};
    context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    RestoreComputeState(context, saved);
    context->CopyResource(g_pass.sceneColor.Get(), g_pass.merged.Get());
}

std::string MatrixText(const Matrix16& matrix)
{
    std::ostringstream text;
    text.precision(7);
    for (float value : matrix.m)
    {
        text << value << " ";
    }
    return text.str();
}

void DumpDepthAndCamera(ID3D11DeviceContext* context, const Matrix16& viewProjection)
{
    const UINT xs[kDumpPoints] = {g_pass.renderWidth / 2, g_pass.renderWidth / 8, g_pass.renderWidth * 7 / 8, g_pass.renderWidth / 8, g_pass.renderWidth * 7 / 8};
    const UINT ys[kDumpPoints] = {g_pass.renderHeight / 2, g_pass.renderHeight / 8, g_pass.renderHeight / 8, g_pass.renderHeight * 7 / 8, g_pass.renderHeight * 7 / 8};
    for (UINT i = 0; i < kDumpPoints; ++i)
    {
        const D3D11_BOX box{xs[i], ys[i], 0, xs[i] + 1, ys[i] + 1, 1};
        context->CopySubresourceRegion(g_pass.dumpStaging.Get(), 0, i, 0, 0, g_pass.deviceDepth.Get(), 0, &box);
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(g_pass.dumpStaging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        return;
    }
    const float* depth = static_cast<const float*>(mapped.pData);
    std::ostringstream line;
    line.precision(7);
    line << "upscale dump: depth center/tl/tr/bl/br " << depth[0] << " " << depth[1] << " " << depth[2] << " " << depth[3] << " " << depth[4];
    context->Unmap(g_pass.dumpStaging.Get(), 0);
    line << " | VP " << MatrixText(viewProjection);
    if (const auto projection = ReadCameraProjection())
    {
        line << "| P " << MatrixText(*projection);
    }
    if (const auto camera = ReadCameraTransform())
    {
        line << "| cam " << MatrixText(*camera);
    }
    line << "| fov " << ReadCameraFov().value_or(0.0f) << " | recorded camera differs from evaluate-time camera in "
         << g_pass.cameraDiffs << "/" << g_pass.cameraSamples << " frames | " << FsrBridge::Status();
    g_pass.cameraDiffs = 0;
    g_pass.cameraSamples = 0;
    Log(line.str());
}

// Writes the texture's rows as raw 4-byte pixels next to the plugin (tools/fsr-frame-dump.py reads them).
void SaveTexture(ID3D11DeviceContext* context, ID3D11Texture2D* texture, const std::string& name)
{
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    ComPtr<ID3D11Texture2D> staging;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
    {
        Problem("frame dump: cannot create staging for " + name);
        return;
    }
    context->CopyResource(staging.Get(), texture);
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        Problem("frame dump: cannot map " + name);
        return;
    }
    std::ofstream file(AbsolutePathInThisDLLDirectory("ACUUpscale-frame-" + name + ".raw"), std::ios::binary);
    const char* bytes = static_cast<const char*>(mapped.pData);
    for (UINT y = 0; y < desc.Height; ++y)
    {
        file.write(bytes + static_cast<size_t>(y) * mapped.RowPitch, static_cast<std::streamsize>(desc.Width) * kDumpBytesPerPixel);
    }
    context->Unmap(staging.Get(), 0);
}

void SaveOutputs(ID3D11DeviceContext* context, PixelOffset jitter, ID3D11Texture2D* fgMotion)
{
    const std::string index = std::to_string(g_pass.frameDumpIndex);
    SaveTexture(context, g_pass.sceneColor.Get(), "out" + index);
    SaveTexture(context, g_pass.motion.Get(), "motion" + index);
    if (fgMotion)
    {
        SaveTexture(context, fgMotion, "fgmotion" + index);
    }
    SaveTexture(context, g_pass.deviceDepth.Get(), "depth" + index);
    std::ostringstream line;
    line << "upscale frame dump " << index << ": " << g_pass.renderWidth << "x" << g_pass.renderHeight << " jitter " << jitter.x << " " << jitter.y;
    Log(line.str());
    --g_pass.frameDumpsLeft;
    ++g_pass.frameDumpIndex;
}

float FrameMilliseconds()
{
    const auto now = std::chrono::steady_clock::now();
    const float elapsed = std::chrono::duration<float, std::milli>(now - g_pass.lastEvaluation).count();
    g_pass.lastEvaluation = now;
    return (elapsed > 0.0f && elapsed < 200.0f) ? elapsed : 16.7f;
}

FsrBridge::Frame BuildFrame(PixelOffset jitter, const Options& options, const std::optional<Matrix16>& camera)
{
    FsrBridge::Frame frame;
    frame.color = g_pass.sceneColor.Get();
    frame.depth = g_pass.deviceDepth.Get();
    frame.motion = g_pass.motion.Get();
    frame.output = g_pass.upscaled.Get();
    frame.renderWidth = g_pass.renderWidth;
    frame.renderHeight = g_pass.renderHeight;
    frame.outputWidth = g_pass.composite ? g_pass.displayWidth : g_pass.renderWidth;
    frame.outputHeight = g_pass.composite ? g_pass.displayHeight : g_pass.renderHeight;
    frame.jitterX = options.flipJitter ? -jitter.x : jitter.x;
    frame.jitterY = options.flipJitter ? -jitter.y : jitter.y;
    frame.frameMs = FrameMilliseconds();
    frame.fovY = ReadCameraFov().value_or(1.0f);
    frame.depthInverted = options.reversedDepth;
    frame.providerMajor = options.providerMajor;
    frame.debug = options.fsrDebug;
    frame.srgbColor = options.srgb;
    frame.sharpness = options.sharpness;
    frame.reset = g_pass.reset;
    // At display size the network costs ~10x (107-173 ms per job, measured) and the D3D12 queue waiting on it
    // trips the driver's engine timeout (TDR). It only runs when the scene is smaller than the swapchain.
    frame.neural = options.neural && g_pass.composite;
    frame.neuralReuse = options.neuralReuse;
    frame.neuralQueuePriority = options.neuralQueuePriority;
    frame.neuralGpu = options.neuralGpu;
    frame.neuralIntensity = options.neuralIntensity;
    frame.neuralSmall = options.neuralSmall;
    frame.nrJitterX = jitter.x * options.neuralJitter;
    frame.nrJitterY = jitter.y * options.neuralJitter;
    frame.neuralReject = options.neuralReject;
    frame.neuralTemporal = options.neuralTemporal;
    if (options.fgCamera && camera)
    {
        frame.camera = CameraBasisFrom(*camera);
    }
    return frame;
}

void NoteCameraCut(const std::optional<Matrix16>& camera)
{
    if (camera && g_pass.previousCamera && IsCameraCut(*g_pass.previousCamera, *camera))
    {
        const float travel = CameraTravelMeters(*g_pass.previousCamera, *camera);
        const float turn = CameraTurnRadians(*g_pass.previousCamera, *camera) * 180.0f / 3.14159265f;
        std::ostringstream line;
        line.precision(1);
        line << std::fixed << "upscale: camera cut " << travel << " m, " << turn << " deg -> FSR/NR/frame generation history reset";
        Log(line.str());
        g_pass.reset = true;
    }
    g_pass.previousCamera = camera;
}

void NoteCameraTiming(const std::optional<Matrix16>& recorded, const std::optional<Matrix16>& evaluated)
{
    if (recorded && evaluated)
    {
        ++g_pass.cameraSamples;
        g_pass.cameraDiffs += std::memcmp(recorded->m, evaluated->m, sizeof(recorded->m)) != 0 ? 1 : 0;
    }
}

// The camera holder can already hold the next frame's camera when the UI clear runs; the scene was drawn with
// the one read when its first scene pass was recorded.
std::optional<Matrix16> SceneViewProjection(const Options& options)
{
    const std::optional<Matrix16> evaluated = ReadCameraViewProjection();
    const std::optional<Matrix16> recorded = CameraJitter::FrameViewProjection();
    NoteCameraTiming(recorded, evaluated);
    return (options.evaluateCamera || !recorded) ? evaluated : recorded;
}

void Evaluate(ID3D11DeviceContext* context)
{
    g_pass.evaluatedThisFrame = true;
    CameraJitter::NoteSceneEvaluated();
    const Options options = CurrentOptions();
    const std::optional<Matrix16> viewProjection = SceneViewProjection(options);
    if (!g_pass.sceneColor || !g_pass.sceneDepth || !viewProjection)
    {
        Problem("scene color, depth or camera not found yet");
        return;
    }
    const std::optional<Matrix16> camera = ReadCameraTransform();
    NoteCameraCut(camera);
    D3D11_TEXTURE2D_DESC color{};
    g_pass.sceneColor->GetDesc(&color);
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const SceneSize::Size display = SceneSize::Swapchain().value_or(SceneSize::Size{color.Width, color.Height});
    if (!EnsureResources(device.Get(), color.Width, color.Height, display.width, display.height))
    {
        return;
    }
    const PixelOffset jitter = CameraJitter::FrameOffset().value_or(PixelOffset{});
    if (!WriteParams(context, CurrentToPrevious(*viewProjection), jitter, options))
    {
        return;
    }
    DispatchMotion(context);
    g_pass.previousViewProjection = viewProjection;
    const bool dumping = g_pass.frameDumpsLeft > 0;
    if (dumping)
    {
        SaveTexture(context, g_pass.sceneColor.Get(), "in" + std::to_string(g_pass.frameDumpIndex));
    }
    context->CopyResource(g_pass.inputCopy.Get(), g_pass.sceneColor.Get());
    ID3D11Texture2D* fgMotion = nullptr;
    if (options.framegen && options.fgObjectMotion)
    {
        fgMotion = ObjectMotion::Refine(context, g_pass.inputCopy.Get(), g_pass.motion.Get(), g_pass.renderWidth,
            g_pass.renderHeight, g_pass.reset);
    }
    FsrBridge::Frame frame = BuildFrame(jitter, options, camera);
    frame.fgMotion = fgMotion;
    if (!FsrBridge::Evaluate(context, frame))
    {
        g_pass.failed = true;
        Problem("FSR disabled: " + FsrBridge::Status());
        return;
    }
    if (options.apply)
    {
        if (g_pass.composite)
        {
            UpscaleComposite::SetMaskOptions(options.uiGain, options.uiMask);
            UpscaleComposite::Arm(g_pass.upscaled.Get(), g_pass.inputCopy.Get(), g_pass.sceneColor.Get());
        }
        else
        {
            DispatchMerge(context);
        }
    }
    if (dumping)
    {
        SaveOutputs(context, jitter, fgMotion);
    }
    g_pass.reset = false;
    g_framesSinceEvaluation = 0;
    if (g_pass.evaluations++ % kDumpEveryEvaluations == 0)
    {
        DumpDepthAndCamera(context, *viewProjection);
    }
}

void STDMETHODCALLTYPE HookOMSetRenderTargets(ID3D11DeviceContext* self, UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    using Fn = decltype(&HookOMSetRenderTargets);
    reinterpret_cast<Fn>(g_originalOMSetRenderTargets)(self, count, views, depth);
    if (self == g_pass.immediate && g_enabled.load())
    {
        TrackSceneTargets(count, views, depth);
        UpscaleComposite::OnRenderTargets(self, count, views);
    }
}

bool IsUiLayerClear(ID3D11RenderTargetView* view)
{
    ComPtr<ID3D11Texture2D> texture;
    const auto desc = TextureDesc(view, texture);
    return desc && desc->SampleDesc.Count == kUiLayerSamples
        && (IsSceneSize(*desc) || SceneSize::MatchesSwapchain(desc->Width, desc->Height));
}

void STDMETHODCALLTYPE HookClearRenderTargetView(ID3D11DeviceContext* self, ID3D11RenderTargetView* view, const FLOAT color[4])
{
    if (self == g_pass.immediate && g_enabled.load() && !g_pass.evaluatedThisFrame && !g_pass.failed && view && IsUiLayerClear(view))
    {
        Evaluate(self);
    }
    using Fn = decltype(&HookClearRenderTargetView);
    reinterpret_cast<Fn>(g_originalClearRenderTargetView)(self, view, color);
}

bool InstallHooks()
{
    ID3D11DeviceContext* context = GetImmediateContext();
    if (!context)
    {
        return false;
    }
    g_pass.immediate = context;
    void** vtable = *reinterpret_cast<void***>(context);
    context->Release();
    g_originalOMSetRenderTargets = vtable[D::OMSetRenderTargets];
    g_originalClearRenderTargetView = vtable[D::ClearRenderTargetView];
    return WriteVtableSlot(vtable, D::OMSetRenderTargets, reinterpret_cast<void*>(&HookOMSetRenderTargets))
        && WriteVtableSlot(vtable, D::ClearRenderTargetView, reinterpret_cast<void*>(&HookClearRenderTargetView));
}

// "sharp=0.4" style tokens: the clamped number after the prefix, or the fallback when the token is absent.
float FloatOption(const std::set<std::string>& words, std::string_view prefix, float low, float high, float fallback)
{
    for (const std::string& word : words)
    {
        if (word.rfind(prefix, 0) == 0)
        {
            return std::clamp(std::strtof(word.c_str() + prefix.size(), nullptr), low, high);
        }
    }
    return fallback;
}

int NeuralReuseOption(const std::set<std::string>& words)
{
    constexpr char kPrefix[] = "nr_reuse=";
    for (const std::string& word : words)
    {
        if (word.rfind(kPrefix, 0) == 0)
        {
            const int reuse = std::atoi(word.c_str() + sizeof(kPrefix) - 1);
            return reuse <= 1 ? 0 : std::min(reuse, 8);
        }
    }
    return 0;
}

int NeuralQueuePriorityOption(const std::set<std::string>& words)
{
    constexpr char kPrefix[] = "nr_prio=";
    for (const std::string& word : words)
    {
        if (word.rfind(kPrefix, 0) == 0)
        {
            const std::string value = word.substr(sizeof(kPrefix) - 1);
            if (value == "default")
            {
                return -1;
            }
            if (value == "low")
            {
                return 1;
            }
            if (value == "medium")
            {
                return 2;
            }
            if (value == "high")
            {
                return 3;
            }
            if (value == "realtime")
            {
                return 4;
            }
            return 0;
        }
    }
    return 0;
}

std::string NeuralGpuOption(const std::set<std::string>& words)
{
    constexpr char kPrefix[] = "nr_gpu=";
    for (const std::string& word : words)
    {
        if (word.rfind(kPrefix, 0) == 0)
        {
            return word.substr(sizeof(kPrefix) - 1);
        }
    }
    return {};
}

std::optional<Options> ReadControlFile()
{
    std::ifstream file(AbsolutePathInThisDLLDirectory(kControlFile));
    if (!file)
    {
        return std::nullopt;
    }
    std::ostringstream text;
    text << file.rdbuf();
    const std::vector<std::string> list = ControlLine::Split(text.str());
    const std::set<std::string> words(list.begin(), list.end());
    Options options;
    options.enabled = ControlLine::IsEnabled(list);
    options.reversedDepth = !words.count("noreverse");
    options.flipJitter = words.count("flipjitter") > 0;
    options.motion = !words.count("nomotion");
    options.srgb = words.count("srgbflag") > 0;
    options.evaluateCamera = words.count("evalcamera") > 0;
    options.fgCamera = !words.count("fgnocam");
    options.jitter = words.count("jitter") > 0;
    options.present12 = words.count("present12") > 0;
    options.framegen = words.count("framegen") > 0;
    options.hudless = words.count("hudless") > 0;
    options.fgObjectMotion = !words.count("nofgmotion");
    options.sharpness = FloatOption(words, "sharp=", 0.0f, 1.0f, kDefaultSharpness);
    options.apply = !words.count("noapply");
    options.neural = words.count("nr") > 0;
    options.neuralReuse = NeuralReuseOption(words);
    options.neuralQueuePriority = NeuralQueuePriorityOption(words);
    options.neuralGpu = NeuralGpuOption(words);
    options.neuralIntensity = FloatOption(words, "nr_int=", 0.0f, 2.0f, 1.0f);
    options.neuralSmall = words.count("nr_small") > 0;
    options.neuralJitter = FloatOption(words, "nr_jit=", -2.0f, 2.0f, 1.0f);
    options.neuralReject = FloatOption(words, "nr_rej=", 0.0f, 4.0f, 1.0f);
    options.neuralTemporal = FloatOption(words, "nr_tmp=", 0.0f, 0.9f, 0.67f);
    options.uiGain = FloatOption(words, "ui_gain=", 0.0f, 1024.0f, 64.0f);
    options.uiMask = words.count("uimask") > 0;
    options.providerMajor = words.count("fsr3") ? 3 : 4;
    options.fsrDebug = words.count("fsrdebug") > 0;
    options.warmup = !words.count("nowarmup");
    return options;
}

std::string Describe(const Options& options)
{
    if (!options.enabled)
    {
        return "off";
    }
    return std::string("on") + (options.reversedDepth ? " reversed-depth" : " standard-depth")
        + (options.flipJitter ? " flipped-jitter" : "") + (options.motion ? " motion" : " no-motion")
        + (options.srgb ? " srgb-flag" : "") + (options.evaluateCamera ? " evaluate-time-camera" : " recorded-camera")
        + (options.jitter ? " viewport-jitter" : "") + (options.present12 ? " present12" : "") + (options.framegen ? " framegen" : "")
        + (options.hudless ? " hudless" : "") + (options.fgObjectMotion ? " fg-object-motion" : "")
        + (options.fgCamera ? "" : " fg-no-camera") + (options.apply ? "" : " not-applied")
        + (options.sharpness > 0.0f ? " sharpness " + std::to_string(options.sharpness) : "")
        + (options.neural ? " nr" : "") + (options.neural && options.neuralSmall ? " nr-small" : "")
        + (options.neuralReuse >= 2 ? " nr-reuse " + std::to_string(options.neuralReuse) : "")
        + (options.neural && options.neuralQueuePriority != 0 ? " nr-prio " + std::to_string(options.neuralQueuePriority) : "")
        + (options.neural && !options.neuralGpu.empty() ? " nr-gpu " + options.neuralGpu : "")
        + (options.neural ? " nr-intensity " + std::to_string(options.neuralIntensity) : "")
        + (options.neural ? " nr-jitter " + std::to_string(options.neuralJitter) : "")
        + (options.neural ? " nr-reject " + std::to_string(options.neuralReject) : "")
        + (options.neural ? " nr-temporal " + std::to_string(options.neuralTemporal) : "")
        + (options.uiGain != 64.0f ? " ui-gain " + std::to_string(options.uiGain) : "") + (options.uiMask ? " ui-mask" : "")
        + (options.providerMajor == 3 ? " fsr3" : "") + (options.fsrDebug ? " fsr-debug" : "");
}

void PollFrameDumpTrigger()
{
    const std::filesystem::path trigger = AbsolutePathInThisDLLDirectory(kFrameDumpTrigger);
    std::string content;
    std::ifstream triggerFile(trigger, std::ios::binary);
    if (triggerFile)
    {
        content.assign(std::istreambuf_iterator<char>(triggerFile), std::istreambuf_iterator<char>());
        if (triggerFile.bad())
        {
            content.clear();
        }
        // An open handle blocks the delete below on Windows.
        triggerFile.close();
    }
    std::error_code error;
    if (std::filesystem::remove(trigger, error))
    {
        const int asked = ParseFrameDumpCount(content);
        g_pass.frameDumpsLeft = asked > 0 ? asked : kFrameDumpFrames;
        g_pass.frameDumpIndex = 0;
        Log("upscale: dumping the next " + std::to_string(g_pass.frameDumpsLeft) + " frames");
    }
}

void PollControlFile()
{
    const Options options = ReadControlFile().value_or(Options{});
    std::lock_guard lock(g_optionsMutex);
    const bool changed = options.enabled != g_options.enabled || options.reversedDepth != g_options.reversedDepth
        || options.flipJitter != g_options.flipJitter || options.motion != g_options.motion || options.srgb != g_options.srgb
        || options.evaluateCamera != g_options.evaluateCamera || options.fgCamera != g_options.fgCamera || options.jitter != g_options.jitter
        || options.apply != g_options.apply || options.present12 != g_options.present12 || options.framegen != g_options.framegen
        || options.hudless != g_options.hudless || options.fgObjectMotion != g_options.fgObjectMotion
        || options.sharpness != g_options.sharpness
        || options.neural != g_options.neural || options.neuralReuse != g_options.neuralReuse
        || options.neuralQueuePriority != g_options.neuralQueuePriority || options.neuralGpu != g_options.neuralGpu
        || options.neuralIntensity != g_options.neuralIntensity || options.neuralSmall != g_options.neuralSmall
        || options.neuralJitter != g_options.neuralJitter || options.neuralReject != g_options.neuralReject
        || options.neuralTemporal != g_options.neuralTemporal
        || options.uiGain != g_options.uiGain || options.uiMask != g_options.uiMask
        || options.providerMajor != g_options.providerMajor || options.fsrDebug != g_options.fsrDebug;
    if (changed)
    {
        Log("upscale: " + Describe(options));
        g_pass.reset = true;
    }
    g_options = options;
}

// The menu writes the same control file the test tools use; only its own words are replaced, the rest are kept.
void WriteControlFile(const ControlLine::Choice& choice)
{
    const std::filesystem::path path = AbsolutePathInThisDLLDirectory(kControlFile);
    std::string existing;
    if (std::ifstream file(path); file)
    {
        std::ostringstream text;
        text << file.rdbuf();
        existing = text.str();
    }
    std::ofstream(path) << ControlLine::Compose(ControlLine::Split(existing), choice);
    g_framesUntilPoll = 0;
}

bool EnsureHooks()
{
    if (g_installed || FrameProbe::IsCapturing())
    {
        return g_installed;
    }
    g_installed = InstallHooks();
    Log(g_installed ? "upscale hooks installed on OMSetRenderTargets/ClearRenderTargetView" : "upscale hooks failed");
    return g_installed;
}

struct HeldSlider
{
    float value;
    bool dragging = false;
};

// The control file is only rewritten when the slider is released, so it keeps its own value while dragged.
bool DrawHeldSlider(const char* label, HeldSlider& slider, float current, float min, float max)
{
    if (!slider.dragging)
    {
        slider.value = current;
    }
    ImGui::SliderFloat(label, &slider.value, min, max, "%.2f");
    slider.dragging = ImGui::IsItemActive();
    return ImGui::IsItemDeactivatedAfterEdit();
}

ControlLine::Choice CurrentChoice(bool enabled, bool framegen, const HeldSlider& sharpness, bool neural, int reuse,
    const HeldSlider& intensity, bool smallNet, const HeldSlider& reject, const HeldSlider& temporal)
{
    ControlLine::Choice choice;
    choice.enabled = enabled;
    choice.framegen = framegen;
    choice.sharpness = sharpness.value;
    choice.neural = neural;
    choice.neuralReuse = reuse <= 1 ? 0 : reuse;
    choice.neuralIntensity = intensity.value;
    choice.neuralSmall = smallNet;
    choice.neuralReject = reject.value;
    choice.neuralTemporal = temporal.value;
    return choice;
}

ControlLine::Choice ProfileChoice(bool framegen, bool neural)
{
    ControlLine::Choice choice;
    choice.enabled = true;
    choice.framegen = framegen;
    choice.sharpness = 0.5f;
    choice.neural = neural;
    choice.neuralReuse = 6;
    choice.neuralIntensity = 1.0f;
    choice.neuralSmall = true;
    choice.neuralReject = 1.0f;
    choice.neuralTemporal = 0.67f;
    return choice;
}
}

namespace UpscalePass
{
void Tick()
{
    if (--g_framesUntilPoll <= 0)
    {
        PollControlFile();
        PollFrameDumpTrigger();
        g_framesUntilPoll = kControlPollFrames;
    }
    const bool wanted = CurrentOptions().enabled && !g_pass.failed;
    const bool enabledNow = wanted && EnsureHooks();
    if (!enabledNow && g_enabled.load())
    {
        UpscaleComposite::Reset();
        HudlessScene::Reset();
        ObjectMotion::Reset();
    }
    g_enabled.store(enabledNow);
    UpscaleComposite::Compose(g_pass.immediate);
    {
        const Options options = CurrentOptions();
        if (g_enabled.load() && g_pass.evaluatedThisFrame && options.framegen && options.hudless && options.apply)
        {
            HudlessScene::CaptureBeforeReshade(g_pass.immediate, g_pass.upscaled.Get());
        }
    }
    g_pass.evaluatedThisFrame = false;
    g_framesSinceEvaluation = std::min(g_framesSinceEvaluation + 1, kJitterGraceFrames);
    const bool fsrJitter = g_enabled.load() && CurrentOptions().jitter && g_framesSinceEvaluation < kJitterGraceFrames;
    CameraJitter::SetHaltonMode(fsrJitter);
    CameraJitter::SetConstantBufferMethod(fsrJitter);
}

bool IsEnabled()
{
    return g_enabled.load();
}

bool Present12Requested()
{
    const Options options = CurrentOptions();
    return options.enabled && (options.present12 || options.framegen);
}

bool FrameGenerationRequested()
{
    const Options options = CurrentOptions();
    return options.enabled && options.framegen;
}

bool HudlessRequested()
{
    const Options options = CurrentOptions();
    return options.enabled && options.hudless;
}

bool WarmupRequested()
{
    const Options options = CurrentOptions();
    return options.enabled && options.warmup;
}

void DrawMenu()
{
    const Options options = CurrentOptions();
    bool enabled = options.enabled;
    static HeldSlider sharpness{kDefaultSharpness};
    const bool toggled = ImGui::Checkbox("FSR 4 (AA nativo)", &enabled);
    const bool sharpReleased = DrawHeldSlider("Nitidez", sharpness, options.sharpness, 0.0f, 1.0f) && enabled;
    bool framegen = options.framegen;
    bool neural = options.neural;
    bool smallNet = options.neuralSmall;
    ImGui::BeginDisabled(!enabled);
    const bool framegenToggled = ImGui::Checkbox("Generación de fotogramas (FSR FG)", &framegen);
    const bool neuralToggled = ImGui::Checkbox("Neural Rendering (DLSS-NR, antes de FSR)", &neural);
    const bool smallToggled = ImGui::Checkbox("Red pequeña (más fps, efecto más suave)", &smallNet);
    ImGui::EndDisabled();
    static int reuse = 1;
    static bool reuseDragging = false;
    if (!reuseDragging)
    {
        reuse = options.neuralReuse >= 2 ? options.neuralReuse : 1;
    }
    ImGui::SliderInt("Red cada N cuadros", &reuse, 1, 8);
    reuseDragging = ImGui::IsItemActive();
    const bool reuseReleased = enabled && ImGui::IsItemDeactivatedAfterEdit();
    static HeldSlider intensity{1.0f};
    const bool intensityReleased = DrawHeldSlider("Intensidad NR", intensity, options.neuralIntensity, 0.0f, 2.0f) && enabled;
    static HeldSlider reject{1.0f};
    const bool rejectReleased = DrawHeldSlider("Rechazo de fantasmas NR", reject, options.neuralReject, 0.0f, 4.0f) && enabled;
    static HeldSlider temporal{0.67f};
    const bool temporalReleased = DrawHeldSlider("Estabilidad temporal NR", temporal, options.neuralTemporal, 0.0f, 0.9f) && enabled;
    ImGui::TextUnformatted("Perfiles:");
    ImGui::SameLine();
    const bool qualityPressed = ImGui::Button("Calidad");
    ImGui::SameLine();
    const bool balancedPressed = ImGui::Button("Equilibrado");
    ImGui::SameLine();
    const bool neuralPressed = ImGui::Button("Neural");
    if (qualityPressed)
    {
        WriteControlFile(ProfileChoice(false, false));
    }
    if (balancedPressed)
    {
        WriteControlFile(ProfileChoice(true, false));
    }
    if (neuralPressed)
    {
        WriteControlFile(ProfileChoice(true, true));
    }
    ImGui::TextWrapped("%s", "El filtro neural solo actúa con resolución interna menor que la pantalla.");
    if (toggled || framegenToggled || sharpReleased || neuralToggled || smallToggled || reuseReleased || intensityReleased
        || rejectReleased || temporalReleased)
    {
        WriteControlFile(
            CurrentChoice(enabled, framegen, sharpness, neural, reuse, intensity, smallNet, reject, temporal));
    }
    ImGui::TextWrapped("%s", "Requiere Anti-Aliasing apagado en las opciones gráficas del juego.");
    ImGui::TextUnformatted(FsrBridge::Status().c_str());
    ImGui::TextUnformatted(UpscaleComposite::Status().c_str());
    if (!g_pass.lastProblem.empty())
    {
        ImGui::TextWrapped("Último aviso: %s", g_pass.lastProblem.c_str());
    }
}
}
