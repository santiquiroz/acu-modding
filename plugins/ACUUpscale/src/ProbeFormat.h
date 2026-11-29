#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct Matrix16
{
    float m[16];
};

struct MatrixMatch
{
    size_t floatOffset;
    bool transposed;
};

std::optional<MatrixMatch> FindMatrix(std::span<const float> data, const Matrix16& target, float tolerance);

struct TextureInfo
{
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t samples;
    uint32_t mips;
    uint32_t bindFlags;
};

struct Viewport
{
    float x;
    float y;
    float width;
    float height;
};

struct PassKey
{
    std::array<int, 8> rtIds;
    int dsvId;
    Viewport viewport;
    uintptr_t contextId;
};

bool SamePass(const PassKey& a, const PassKey& b);

struct PassRecord
{
    int index;
    PassKey key;
    int draws;
    int dispatches;
    std::vector<int> psSrvIdsAtFirstDraw;
    int psShaderId;
};

std::string FormatPassRow(const PassRecord& pass, const std::map<int, TextureInfo>& resources);