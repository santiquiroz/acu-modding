#include "ProbeFormat.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace
{
bool Matches(const float* values, const Matrix16& target, float tolerance, bool transposed)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            const size_t valueIndex = row * 4 + column;
            const size_t targetIndex = transposed ? column * 4 + row : valueIndex;
            const float expected = target.m[targetIndex];
            const float difference = std::fabs(values[valueIndex] - expected);
            if (!(difference <= tolerance * std::max(1.0f, std::fabs(expected))))
            {
                return false;
            }
        }
    }
    return true;
}

void AppendResource(std::ostringstream& row, int id, const std::map<int, TextureInfo>& resources)
{
    row << id << ':';
    const auto resource = resources.find(id);
    if (resource == resources.end())
    {
        row << "0x0:0";
        return;
    }

    row << resource->second.width << 'x' << resource->second.height << ':' << resource->second.format;
}

void AppendResourceList(std::ostringstream& row, const std::vector<int>& ids, const std::map<int, TextureInfo>& resources)
{
    bool first = true;
    for (const int id : ids)
    {
        if (id == -1)
        {
            continue;
        }
        if (!first)
        {
            row << ';';
        }
        AppendResource(row, id, resources);
        first = false;
    }
}
}

std::optional<MatrixMatch> FindMatrix(std::span<const float> data, const Matrix16& target, float tolerance)
{
    if (data.size() < 16)
    {
        return std::nullopt;
    }

    for (size_t offset = 0; offset <= data.size() - 16; ++offset)
    {
        const float* values = data.data() + offset;
        if (Matches(values, target, tolerance, false))
        {
            return MatrixMatch{offset, false};
        }
        if (Matches(values, target, tolerance, true))
        {
            return MatrixMatch{offset, true};
        }
    }
    return std::nullopt;
}

bool SamePass(const PassKey& a, const PassKey& b)
{
    return a.rtIds == b.rtIds
        && a.dsvId == b.dsvId
        && a.contextId == b.contextId
        && a.viewport.x == b.viewport.x
        && a.viewport.y == b.viewport.y
        && a.viewport.width == b.viewport.width
        && a.viewport.height == b.viewport.height;
}

std::string FormatPassRow(const PassRecord& pass, const std::map<int, TextureInfo>& resources)
{
    std::ostringstream row;
    row << pass.index << ',' << pass.key.contextId << ',';

    std::vector<int> renderTargets(pass.key.rtIds.begin(), pass.key.rtIds.end());
    AppendResourceList(row, renderTargets, resources);
    row << ',';
    if (pass.key.dsvId != -1)
    {
        AppendResource(row, pass.key.dsvId, resources);
    }
    row << ',' << pass.key.viewport.x << ':' << pass.key.viewport.y << ':'
        << pass.key.viewport.width << ':' << pass.key.viewport.height << ','
        << pass.draws << ',' << pass.dispatches << ',' << pass.psShaderId << ',';
    AppendResourceList(row, pass.psSrvIdsAtFirstDraw, resources);
    return row.str();
}