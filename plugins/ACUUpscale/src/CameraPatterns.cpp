#include "CameraPatterns.h"

#include <algorithm>
#include <cmath>

namespace
{
bool Near(float actual, float expected, float tolerance)
{
    return std::fabs(actual - expected) <= tolerance * std::max(1.0f, std::fabs(expected));
}

bool MatchesLinear(const float* values, const Matrix16& viewProjection, float tolerance, bool transposed)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 3; ++column)
        {
            const size_t valueIndex = transposed ? row * 4 + column : column * 4 + row;
            if (!Near(values[valueIndex], viewProjection.m[column * 4 + row], tolerance))
            {
                return false;
            }
        }
    }
    return true;
}

bool MatchesPair(const float* values, float first, float second, float tolerance)
{
    return Near(values[0], first, tolerance) && Near(values[1], second, tolerance);
}

void FindAllMatrices(std::span<const float> data, const char* pattern, const Matrix16& target, float tolerance,
    std::vector<PatternHit>& hits)
{
    size_t base = 0;
    while (base + 16 <= data.size())
    {
        const auto match = FindMatrix(data.subspan(base), target, tolerance);
        if (!match)
        {
            return;
        }
        hits.push_back({pattern, base + match->floatOffset, match->transposed});
        base += match->floatOffset + 1;
    }
}

bool HasFullViewProjection(const std::vector<PatternHit>& hits, size_t offset)
{
    for (const PatternHit& hit : hits)
    {
        if (hit.floatOffset == offset && hit.pattern == "viewProjection")
        {
            return true;
        }
    }
    return false;
}
}

std::vector<PatternHit> FindCameraPatterns(std::span<const float> data, const CameraSet& camera, float tolerance)
{
    std::vector<PatternHit> hits;
    FindAllMatrices(data, "viewProjection", camera.viewProjection, tolerance, hits);
    FindAllMatrices(data, "projection", camera.projection, tolerance, hits);
    FindAllMatrices(data, "invProjection", camera.invProjection, tolerance, hits);
    FindAllMatrices(data, "invViewProjection", camera.invViewProjection, tolerance, hits);
    for (size_t offset = 0; offset < data.size(); ++offset)
    {
        if (HasFullViewProjection(hits, offset))
        {
            continue;
        }
        const float* values = data.data() + offset;
        if (offset + 12 <= data.size() && MatchesLinear(values, camera.viewProjection, tolerance, false))
        {
            hits.push_back({"viewProjectionLinear", offset, false});
        }
        if (offset + 16 <= data.size() && MatchesLinear(values, camera.viewProjection, tolerance, true))
        {
            hits.push_back({"viewProjectionLinear", offset, true});
        }
    }
    const float p00 = camera.projection.m[0];
    const float p11 = camera.projection.m[5];
    for (size_t offset = 0; offset + 2 <= data.size(); ++offset)
    {
        const float* values = data.data() + offset;
        if (MatchesPair(values, p00, p11, tolerance))
        {
            hits.push_back({"projectionScale", offset, false});
        }
        if (p00 != 0.0f && p11 != 0.0f && MatchesPair(values, 1.0f / p00, 1.0f / p11, tolerance))
        {
            hits.push_back({"inverseProjectionScale", offset, false});
        }
    }
    std::stable_sort(hits.begin(), hits.end(),
        [](const PatternHit& a, const PatternHit& b) { return a.floatOffset < b.floatOffset; });
    return hits;
}
