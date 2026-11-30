#include "UpscaleMath.h"

#include <charconv>
#include <cmath>
#include <system_error>

namespace
{
constexpr float kBasePhaseCount = 8.0f;

bool IsWhitespace(char value)
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

bool ParseNumber(std::string_view text, float& value)
{
    if (text.empty())
    {
        return false;
    }
    const char* first = text.data();
    const char* last = first + text.size();
    if (*first == '+')
    {
        ++first;
        if (first == last || *first == '+' || *first == '-')
        {
            return false;
        }
    }
    const auto result = std::from_chars(first, last, value, std::chars_format::general);
    return result.ec == std::errc{} && result.ptr == last && std::isfinite(value);
}

float At(const Matrix16& matrix, int row, int column)
{
    return matrix.m[column * 4 + row];
}
}

std::optional<PixelOffset> ParseJitterSpec(std::string_view text)
{
    size_t position = 0;
    const auto skipWhitespace = [&text, &position]()
    {
        while (position < text.size() && IsWhitespace(text[position]))
        {
            ++position;
        }
    };
    const auto parseNext = [&](float& value)
    {
        skipWhitespace();
        const size_t start = position;
        while (position < text.size() && !IsWhitespace(text[position]))
        {
            ++position;
        }
        return ParseNumber(text.substr(start, position - start), value);
    };
    PixelOffset result{};
    if (!parseNext(result.x) || !parseNext(result.y))
    {
        return std::nullopt;
    }
    skipWhitespace();
    return position == text.size() ? std::optional<PixelOffset>(result) : std::nullopt;
}

float Halton(uint32_t index, uint32_t base)
{
    float fraction = 1.0f;
    float result = 0.0f;
    while (index > 0)
    {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
        index /= base;
    }
    return result;
}

uint32_t JitterPhaseCount(uint32_t renderWidth, uint32_t outputWidth)
{
    if (renderWidth == 0)
    {
        return static_cast<uint32_t>(kBasePhaseCount);
    }
    const float ratio = static_cast<float>(outputWidth) / static_cast<float>(renderWidth);
    return static_cast<uint32_t>(kBasePhaseCount * ratio * ratio);
}

bool NeedsComposite(unsigned renderWidth, unsigned renderHeight, unsigned displayWidth, unsigned displayHeight)
{
    if (renderWidth == 0 || renderHeight == 0 || displayWidth == 0 || displayHeight == 0)
    {
        return false;
    }
    if (renderWidth > displayWidth || renderHeight > displayHeight)
    {
        return false;
    }
    return renderWidth != displayWidth || renderHeight != displayHeight;
}

PixelOffset HaltonJitter(uint32_t frameIndex, uint32_t phaseCount)
{
    const uint32_t index = frameIndex % (phaseCount ? phaseCount : 1) + 1;
    return {Halton(index, 2) - 0.5f, Halton(index, 3) - 0.5f};
}

Matrix16 Multiply(const Matrix16& a, const Matrix16& b)
{
    Matrix16 result{};
    for (int column = 0; column < 4; ++column)
    {
        for (int row = 0; row < 4; ++row)
        {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
            {
                sum += At(a, row, k) * At(b, k, column);
            }
            result.m[column * 4 + row] = sum;
        }
    }
    return result;
}

// Cofactor expansion (MESA gluInvertMatrix); valid for either storage order since inv(Mt) = inv(M)t.
std::optional<Matrix16> Invert(const Matrix16& matrix)
{
    const float* m = matrix.m;
    Matrix16 inv{};
    float* r = inv.m;
    r[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    r[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    r[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    r[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    r[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    r[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    r[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    r[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    r[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    r[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    r[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    r[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    r[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    r[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    r[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    r[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float determinant = m[0] * r[0] + m[1] * r[4] + m[2] * r[8] + m[3] * r[12];
    if (std::fabs(determinant) < 1e-12f)
    {
        return std::nullopt;
    }
    for (float& value : inv.m)
    {
        value /= determinant;
    }
    return inv;
}

std::array<float, 4> TransformPoint(const Matrix16& matrix, float x, float y, float z)
{
    std::array<float, 4> result{};
    for (int row = 0; row < 4; ++row)
    {
        result[row] = At(matrix, row, 0) * x + At(matrix, row, 1) * y + At(matrix, row, 2) * z + At(matrix, row, 3);
    }
    return result;
}
