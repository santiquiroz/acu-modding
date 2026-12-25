#include "UpscaleMath.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <vector>

namespace
{
constexpr float kBasePhaseCount = 8.0f;
// Gameplay never moves the camera that much in one frame (sprint ~0.15 m, leap of faith under 1 m at 30 fps, a fast mouse turn well under 25 degrees).
constexpr float kCameraCutMeters = 1.5f;
constexpr float kCameraCutRadians = 0.44f;

bool IsWhitespace(char value)
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

int HexDigit(char value)
{
    if (value >= '0' && value <= '9')
    {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f')
    {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F')
    {
        return value - 'A' + 10;
    }
    return -1;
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

char LowerAscii(char value)
{
    return (value >= 'A' && value <= 'Z') ? static_cast<char>(value - 'A' + 'a') : value;
}

std::string LowerWord(std::string_view word)
{
    std::string lower(word);
    for (char& value : lower)
    {
        value = LowerAscii(value);
    }
    return lower;
}

std::vector<std::string_view> SplitSceneWords(std::string_view line)
{
    std::vector<std::string_view> words;
    size_t position = 0;
    while (position < line.size())
    {
        while (position < line.size() && IsWhitespace(line[position]))
        {
            ++position;
        }
        const size_t start = position;
        while (position < line.size() && !IsWhitespace(line[position]))
        {
            ++position;
        }
        if (position > start)
        {
            words.push_back(line.substr(start, position - start));
        }
    }
    return words;
}

std::optional<unsigned> SceneSeasonId(const std::string& name)
{
    if (name == "morning")
    {
        return 4;
    }
    if (name == "day")
    {
        return 5;
    }
    if (name == "evening")
    {
        return 6;
    }
    if (name == "night")
    {
        return 7;
    }
    return std::nullopt;
}

bool IsSceneWeatherName(const std::string& name)
{
    return name == "clear" || name == "cloudy" || name == "lightrain" || name == "heavyrain" || name == "free";
}

float At(const Matrix16& matrix, int row, int column)
{
    return matrix.m[column * 4 + row];
}

std::array<double, 16> ToDouble(const Matrix16& matrix)
{
    std::array<double, 16> result{};
    for (int i = 0; i < 16; ++i)
    {
        result[i] = static_cast<double>(matrix.m[i]);
    }
    return result;
}

// Cofactor expansion (MESA gluInvertMatrix), valid for either storage order since inv(Mt) = inv(M)t.
// Double precision: camera matrices far from the world origin are ill-conditioned in float.
std::optional<std::array<double, 16>> InvertDouble(const std::array<double, 16>& m)
{
    std::array<double, 16> r{};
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
    const double determinant = m[0] * r[0] + m[1] * r[4] + m[2] * r[8] + m[3] * r[12];
    if (!std::isfinite(determinant) || std::fabs(determinant) < 1e-300)
    {
        return std::nullopt;
    }
    for (double& value : r)
    {
        value /= determinant;
    }
    return r;
}
}

int ParseFrameDumpCount(const std::string& text)
{
    size_t begin = 0;
    while (begin < text.size() && IsWhitespace(text[begin]))
    {
        ++begin;
    }
    size_t end = text.size();
    while (end > begin && IsWhitespace(text[end - 1]))
    {
        --end;
    }
    if (end == begin || end - begin > 3)
    {
        return 0;
    }
    int value = 0;
    for (size_t position = begin; position < end; ++position)
    {
        if (text[position] < '0' || text[position] > '9')
        {
            return 0;
        }
        value = value * 10 + text[position] - '0';
    }
    return value >= 1 && value <= 240 ? value : 0;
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

uint32_t ExtractKindMask(std::string& text)
{
    const size_t start = text.find("mask=");
    if (start == std::string::npos)
    {
        return 0xFFFFFFFF;
    }
    size_t end = start + 5;
    while (end < text.size() && !IsWhitespace(text[end]))
    {
        ++end;
    }
    const std::string digits = text.substr(start + 5, end - start - 5);
    text.erase(start, end - start);
    if (digits.empty() || digits.size() > 8)
    {
        return 0xFFFFFFFF;
    }
    uint32_t value = 0;
    for (char digit : digits)
    {
        const int hex = HexDigit(digit);
        if (hex < 0)
        {
            return 0xFFFFFFFF;
        }
        value = value * 16 + static_cast<uint32_t>(hex);
    }
    return value;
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

bool IsRenderScaleTarget(unsigned width, unsigned height, unsigned renderWidth, unsigned renderHeight)
{
    if (renderWidth == 0 || renderHeight == 0)
    {
        return false;
    }
    for (unsigned k = 0; k <= 3; ++k)
    {
        if (width == (renderWidth >> k) && height == (renderHeight >> k))
        {
            return true;
        }
    }
    return false;
}

std::optional<ViewportRect> WidenCentralStrip(const ViewportRect& viewport, unsigned targetWidth, unsigned targetHeight)
{
    if (targetWidth == 0 || targetHeight == 0)
    {
        return std::nullopt;
    }
    const float fullWidth = static_cast<float>(targetWidth);
    const float fullHeight = static_cast<float>(targetHeight);
    if (std::fabs(viewport.y) > 1.0f || std::fabs(viewport.height - fullHeight) > 1.0f)
    {
        return std::nullopt;
    }
    if (viewport.width < fullWidth / 8.0f || viewport.width > fullWidth - 8.0f)
    {
        return std::nullopt;
    }
    if (std::fabs(viewport.x + viewport.width * 0.5f - fullWidth * 0.5f) > 2.0f)
    {
        return std::nullopt;
    }
    return ViewportRect{0.0f, 0.0f, fullWidth, fullHeight};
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

std::optional<Matrix16> Invert(const Matrix16& matrix)
{
    const std::optional<std::array<double, 16>> inverse = InvertDouble(ToDouble(matrix));
    if (!inverse)
    {
        return std::nullopt;
    }
    Matrix16 result{};
    for (int i = 0; i < 16; ++i)
    {
        result.m[i] = static_cast<float>((*inverse)[i]);
    }
    return result;
}

Matrix16 CurrentToPrevious(const Matrix16& previous, const Matrix16& current)
{
    const std::optional<std::array<double, 16>> inverse = InvertDouble(ToDouble(current));
    if (!inverse)
    {
        return Matrix16{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    }
    const std::array<double, 16> before = ToDouble(previous);
    Matrix16 result{};
    for (int column = 0; column < 4; ++column)
    {
        for (int row = 0; row < 4; ++row)
        {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k)
            {
                sum += before[k * 4 + row] * (*inverse)[column * 4 + k];
            }
            result.m[column * 4 + row] = static_cast<float>(sum);
        }
    }
    return result;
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

float CameraTravelMeters(const Matrix16& previousCamera, const Matrix16& currentCamera)
{
    const float dx = currentCamera.m[12] - previousCamera.m[12];
    const float dy = currentCamera.m[13] - previousCamera.m[13];
    const float dz = currentCamera.m[14] - previousCamera.m[14];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::array<float, 3> NormalizeRow(float x, float y, float z)
{
    const float length = std::sqrt(x * x + y * y + z * z);
    if (!(length > 1e-6f))
    {
        return {0.0f, 0.0f, 0.0f};
    }
    return {x / length, y / length, z / length};
}

CameraBasis CameraBasisFrom(const Matrix16& camera)
{
    CameraBasis basis;
    basis.right = NormalizeRow(camera.m[0], camera.m[1], camera.m[2]);
    basis.forward = NormalizeRow(camera.m[4], camera.m[5], camera.m[6]);
    basis.up = NormalizeRow(camera.m[8], camera.m[9], camera.m[10]);
    basis.position = {camera.m[12], camera.m[13], camera.m[14]};
    return basis;
}

float CameraTurnRadians(const Matrix16& previousCamera, const Matrix16& currentCamera)
{
    float trace = 0.0f;
    for (int row = 0; row < 3; ++row)
    {
        for (int column = 0; column < 3; ++column)
        {
            trace += At(previousCamera, row, column) * At(currentCamera, row, column);
        }
    }
    float cosAngle = (trace - 1.0f) / 2.0f;
    if (cosAngle > 1.0f)
    {
        cosAngle = 1.0f;
    }
    if (cosAngle < -1.0f)
    {
        cosAngle = -1.0f;
    }
    return std::acos(cosAngle);
}

bool IsCameraCut(const Matrix16& previousCamera, const Matrix16& currentCamera)
{
    return CameraTravelMeters(previousCamera, currentCamera) > kCameraCutMeters
        || CameraTurnRadians(previousCamera, currentCamera) > kCameraCutRadians;
}

int ProviderMajorVersion(const std::string& name)
{
    for (size_t i = 0; i < name.size(); ++i)
    {
        if (name[i] >= '0' && name[i] <= '9')
        {
            return std::atoi(name.c_str() + i);
        }
    }
    return -1;
}

std::optional<size_t> FindProviderIndex(const std::vector<std::string>& names, int major)
{
    for (size_t i = 0; i < names.size(); ++i)
    {
        if (ProviderMajorVersion(names[i]) == major)
        {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<SceneCommand> ParseSceneCommand(std::string_view line)
{
    const std::vector<std::string_view> words = SplitSceneWords(line);
    if (words.empty() || words[0].front() == '#')
    {
        return std::nullopt;
    }
    const std::string verb = LowerWord(words[0]);
    if (verb == "pos")
    {
        if (words.size() != 1)
        {
            return std::nullopt;
        }
        SceneCommand command{};
        command.verb = SceneVerb::Pos;
        return command;
    }
    if (verb == "tod")
    {
        if (words.size() != 2)
        {
            return std::nullopt;
        }
        const std::optional<unsigned> seasonId = SceneSeasonId(LowerWord(words[1]));
        if (!seasonId)
        {
            return std::nullopt;
        }
        SceneCommand command{};
        command.verb = SceneVerb::TimeOfDay;
        command.seasonId = *seasonId;
        return command;
    }
    if (verb == "weather")
    {
        if (words.size() != 2)
        {
            return std::nullopt;
        }
        const std::string weather = LowerWord(words[1]);
        if (!IsSceneWeatherName(weather))
        {
            return std::nullopt;
        }
        SceneCommand command{};
        command.verb = SceneVerb::Weather;
        command.weather = weather;
        return command;
    }
    if (verb == "teleport" || verb == "move")
    {
        if (words.size() != 4)
        {
            return std::nullopt;
        }
        SceneCommand command{};
        command.verb = verb == "teleport" ? SceneVerb::Teleport : SceneVerb::Move;
        for (size_t i = 0; i < command.xyz.size(); ++i)
        {
            if (!ParseNumber(words[i + 1], command.xyz[i]))
            {
                return std::nullopt;
            }
        }
        return command;
    }
    return std::nullopt;
}

std::vector<WordChange> ChangedWords(const uint8_t* previous, const uint8_t* current, size_t bytes, size_t maxCount)
{
    std::vector<WordChange> changes;
    if (previous == nullptr || current == nullptr)
    {
        return changes;
    }
    const size_t words = bytes / sizeof(int32_t);
    for (size_t index = 0; index < words && changes.size() < maxCount; ++index)
    {
        const size_t offset = index * sizeof(int32_t);
        if (std::memcmp(previous + offset, current + offset, sizeof(int32_t)) != 0)
        {
            WordChange change{};
            change.offset = offset;
            std::memcpy(&change.asInt, current + offset, sizeof(change.asInt));
            std::memcpy(&change.asFloat, current + offset, sizeof(change.asFloat));
            changes.push_back(change);
        }
    }
    return changes;
}
