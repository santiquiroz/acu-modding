#include "pch.h"

#include "UpscalePass.h"

#include "CameraJitter.h"
#include "D3D11VtableIndices.h"
#include "FrameProbe.h"
#include "FsrBridge.h"
#include "PluginRuntime.h"
#include "UpscaleMath.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>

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

struct Options
{
    bool enabled = false;
    bool reversedDepth = true;
    bool flipJitter = false;
    bool motion = true;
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
    ComPtr<ID3D11ShaderResourceView> view;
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
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Buffer> constants;
    UINT width = 0;
    UINT height = 0;
    std::optional<Matrix16> previousViewProjection;
    std::chrono::steady_clock::time_point lastEvaluation{};
    bool evaluatedThisFrame = false;
    bool reset = true;
    bool failed = false;
    int evaluations = 0;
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

bool IsOutputSize(const D3D11_TEXTURE2D_DESC& desc)
{
    IDXGISwapChain* swapchain = GameSwapchain();
    DXGI_SWAP_CHAIN_DESC swap{};
    return swapchain && SUCCEEDED(swapchain->GetDesc(&swap))
        && desc.Width == swap.BufferDesc.Width && desc.Height == swap.BufferDesc.Height;
}

bool IsSceneColor(const D3D11_TEXTURE2D_DESC& desc)
{
    const bool rgba8 = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS;
    return rgba8 && desc.SampleDesc.Count == 1 && IsOutputSize(desc);
}

// The scene depth is the one bound with the HDR lighting target; later passes bind other render-size depths
// (the final pass before the UI uses a stencil-only one whose depth is never written).
void TrackSceneTargets(UINT count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* depth)
{
    if (count == 0 || !views || !views[0])
    {
        return;
    }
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
    if (depthDesc && targetDesc->Format == DXGI_FORMAT_R16G16B16A16_FLOAT && depthDesc->SampleDesc.Count == 1 && IsOutputSize(*depthDesc))
    {
        g_pass.sceneDepth = depthTexture;
    }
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

bool CreateShader(ID3D11Device* device)
{
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(kMotionShader, sizeof(kMotionShader) - 1, "ACUUpscaleMotion", nullptr, nullptr, "main", "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        Problem(std::string("motion shader failed to compile: ") + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(MotionParams);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_pass.shader))
        && SUCCEEDED(device->CreateBuffer(&constants, nullptr, &g_pass.constants));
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

bool EnsureResources(ID3D11Device* device, UINT width, UINT height)
{
    if (!g_pass.shader && !CreateShader(device))
    {
        return false;
    }
    if (!g_pass.dumpStaging && !CreateDumpStaging(device))
    {
        return false;
    }
    if (g_pass.width != width || g_pass.height != height)
    {
        g_pass.width = width;
        g_pass.height = height;
        g_pass.reset = true;
        if (!CreateTarget(device, DXGI_FORMAT_R32_FLOAT, width, height, g_pass.deviceDepth, g_pass.deviceDepthTarget)
            || !CreateTarget(device, DXGI_FORMAT_R16G16_FLOAT, width, height, g_pass.motion, g_pass.motionTarget))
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
    context->CSGetShaderResources(0, 1, &state.view);
    context->CSGetUnorderedAccessViews(0, 2, state.targets);
    context->CSGetConstantBuffers(0, 1, &state.constants);
    return state;
}

void RestoreComputeState(ID3D11DeviceContext* context, ComputeState& state)
{
    const UINT keepCounts[2] = {UINT(-1), UINT(-1)};
    context->CSSetShader(state.shader.Get(), nullptr, 0);
    ID3D11ShaderResourceView* view = state.view.Get();
    context->CSSetShaderResources(0, 1, &view);
    context->CSSetUnorderedAccessViews(0, 2, state.targets, keepCounts);
    ID3D11Buffer* constants = state.constants.Get();
    context->CSSetConstantBuffers(0, 1, &constants);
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
    const Matrix16 previous = g_pass.previousViewProjection.value_or(current);
    const std::optional<Matrix16> inverse = Invert(current);
    return inverse ? Multiply(previous, *inverse) : Matrix16{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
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
    params.renderSize[0] = static_cast<float>(g_pass.width);
    params.renderSize[1] = static_cast<float>(g_pass.height);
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
    context->Dispatch((g_pass.width + kThreadGroupSize - 1) / kThreadGroupSize, (g_pass.height + kThreadGroupSize - 1) / kThreadGroupSize, 1);
    ID3D11UnorderedAccessView* none[2] = {};
    context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    RestoreComputeState(context, saved);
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
    const UINT xs[kDumpPoints] = {g_pass.width / 2, g_pass.width / 8, g_pass.width * 7 / 8, g_pass.width / 8, g_pass.width * 7 / 8};
    const UINT ys[kDumpPoints] = {g_pass.height / 2, g_pass.height / 8, g_pass.height / 8, g_pass.height * 7 / 8, g_pass.height * 7 / 8};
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
    line << "| fov " << ReadCameraFov().value_or(0.0f) << " | " << FsrBridge::Status();
    Log(line.str());
}

float FrameMilliseconds()
{
    const auto now = std::chrono::steady_clock::now();
    const float elapsed = std::chrono::duration<float, std::milli>(now - g_pass.lastEvaluation).count();
    g_pass.lastEvaluation = now;
    return (elapsed > 0.0f && elapsed < 200.0f) ? elapsed : 16.7f;
}

FsrBridge::Frame BuildFrame(PixelOffset jitter, const Options& options)
{
    FsrBridge::Frame frame;
    frame.color = g_pass.sceneColor.Get();
    frame.depth = g_pass.deviceDepth.Get();
    frame.motion = g_pass.motion.Get();
    frame.output = g_pass.sceneColor.Get();
    frame.renderWidth = frame.outputWidth = g_pass.width;
    frame.renderHeight = frame.outputHeight = g_pass.height;
    frame.jitterX = options.flipJitter ? -jitter.x : jitter.x;
    frame.jitterY = options.flipJitter ? -jitter.y : jitter.y;
    frame.frameMs = FrameMilliseconds();
    frame.fovY = ReadCameraFov().value_or(1.0f);
    frame.depthInverted = options.reversedDepth;
    frame.reset = g_pass.reset;
    return frame;
}

void Evaluate(ID3D11DeviceContext* context)
{
    g_pass.evaluatedThisFrame = true;
    const Options options = CurrentOptions();
    const std::optional<Matrix16> viewProjection = ReadCameraViewProjection();
    if (!g_pass.sceneColor || !g_pass.sceneDepth || !viewProjection)
    {
        Problem("scene color, depth or camera not found yet");
        return;
    }
    D3D11_TEXTURE2D_DESC color{};
    g_pass.sceneColor->GetDesc(&color);
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    if (!EnsureResources(device.Get(), color.Width, color.Height))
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
    if (!FsrBridge::Evaluate(context, BuildFrame(jitter, options)))
    {
        g_pass.failed = true;
        Problem("FSR disabled: " + FsrBridge::Status());
        return;
    }
    g_pass.reset = false;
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
    }
}

bool IsUiLayerClear(ID3D11RenderTargetView* view)
{
    ComPtr<ID3D11Texture2D> texture;
    const auto desc = TextureDesc(view, texture);
    return desc && desc->SampleDesc.Count == kUiLayerSamples && IsOutputSize(*desc);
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

std::optional<Options> ReadControlFile()
{
    std::ifstream file(AbsolutePathInThisDLLDirectory("ACUUpscale-fsr.txt"));
    if (!file)
    {
        return std::nullopt;
    }
    std::stringstream content;
    content << file.rdbuf();
    const std::string text = content.str();
    Options options;
    options.enabled = true;
    options.reversedDepth = text.find("noreverse") == std::string::npos;
    options.flipJitter = text.find("flipjitter") != std::string::npos;
    options.motion = text.find("nomotion") == std::string::npos;
    return options;
}

std::string Describe(const Options& options)
{
    if (!options.enabled)
    {
        return "off";
    }
    return std::string("on") + (options.reversedDepth ? " reversed-depth" : " standard-depth")
        + (options.flipJitter ? " flipped-jitter" : "") + (options.motion ? " motion" : " no-motion");
}

void PollControlFile()
{
    const Options options = ReadControlFile().value_or(Options{});
    std::lock_guard lock(g_optionsMutex);
    const bool changed = options.enabled != g_options.enabled || options.reversedDepth != g_options.reversedDepth
        || options.flipJitter != g_options.flipJitter || options.motion != g_options.motion;
    if (changed)
    {
        Log("upscale: " + Describe(options));
        g_pass.reset = true;
    }
    g_options = options;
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
}

namespace UpscalePass
{
void Tick()
{
    if (--g_framesUntilPoll <= 0)
    {
        PollControlFile();
        g_framesUntilPoll = kControlPollFrames;
    }
    const bool wanted = CurrentOptions().enabled && !g_pass.failed;
    g_enabled.store(wanted && EnsureHooks());
    g_pass.evaluatedThisFrame = false;
    CameraJitter::SetHaltonMode(g_enabled.load());
}

bool IsEnabled()
{
    return g_enabled.load();
}
}
