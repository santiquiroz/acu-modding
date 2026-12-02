#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ProbeFormat.h"

struct PixelOffset { float x; float y; };

std::optional<PixelOffset> ParseJitterSpec(std::string_view text);
uint32_t ExtractKindMask(std::string& text);

float Halton(uint32_t index, uint32_t base);
uint32_t JitterPhaseCount(uint32_t renderWidth, uint32_t outputWidth);
PixelOffset HaltonJitter(uint32_t frameIndex, uint32_t phaseCount);
bool NeedsComposite(unsigned renderWidth, unsigned renderHeight, unsigned displayWidth, unsigned displayHeight);
bool IsRenderScaleTarget(unsigned width, unsigned height, unsigned renderWidth, unsigned renderHeight);

// Matrix16 holds vmath's column-major storage: element (row, column) is m[column * 4 + row], points are columns.
Matrix16 Multiply(const Matrix16& a, const Matrix16& b);
std::optional<Matrix16> Invert(const Matrix16& matrix);
// Previous-frame clip position of a current-frame clip position: previous * inverse(current).
Matrix16 CurrentToPrevious(const Matrix16& previous, const Matrix16& current);
std::array<float, 4> TransformPoint(const Matrix16& matrix, float x, float y, float z);
int ProviderMajorVersion(const std::string& name);
std::optional<size_t> FindProviderIndex(const std::vector<std::string>& names, int major);

struct WordChange
{
    size_t offset;
    int32_t asInt;
    float asFloat;
};

std::vector<WordChange> ChangedWords(const uint8_t* previous, const uint8_t* current, size_t bytes, size_t maxCount);

enum class SceneVerb { Pos, TimeOfDay, Weather, Teleport, Move };

struct SceneCommand
{
    SceneVerb verb;
    unsigned seasonId = 0;      // TimeOfDay: 4 morning, 5 day, 6 evening, 7 night
    std::string weather;        // Weather: "clear", "cloudy", "lightrain", "heavyrain" or "free"
    std::array<float, 3> xyz{}; // Teleport: absolute position; Move: offset added to the current position
};

// One command per line, words separated by spaces, case-insensitive verbs and names:
//   pos | tod morning|day|evening|night | weather clear|cloudy|lightrain|heavyrain|free
//   | teleport <x> <y> <z> | move <dx> <dy> <dz>
// Empty lines and lines starting with '#' are skipped. Returns nullopt for anything else.
std::optional<SceneCommand> ParseSceneCommand(std::string_view line);
