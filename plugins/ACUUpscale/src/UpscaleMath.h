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

int ParseFrameDumpCount(const std::string& text);
std::optional<PixelOffset> ParseJitterSpec(std::string_view text);
uint32_t ExtractKindMask(std::string& text);

float Halton(uint32_t index, uint32_t base);
uint32_t JitterPhaseCount(uint32_t renderWidth, uint32_t outputWidth);
PixelOffset HaltonJitter(uint32_t frameIndex, uint32_t phaseCount);
bool NeedsComposite(unsigned renderWidth, unsigned renderHeight, unsigned displayWidth, unsigned displayHeight);
bool IsRenderScaleTarget(unsigned width, unsigned height, unsigned renderWidth, unsigned renderHeight);

struct ViewportRect { float x; float y; float width; float height; };

struct CameraBasis
{
    std::array<float, 3> right{};
    std::array<float, 3> forward{};
    std::array<float, 3> up{};
    std::array<float, 3> position{};
};

CameraBasis CameraBasisFrom(const Matrix16& camera);
// The engine stretches its 16:9 frame into a centered full-height strip in borderless mode with several
// monitors; returns the full-target viewport for such a strip and nullopt for anything else.
std::optional<ViewportRect> WidenCentralStrip(const ViewportRect& viewport, unsigned targetWidth, unsigned targetHeight);

// Matrix16 holds vmath's column-major storage: element (row, column) is m[column * 4 + row], points are columns.
Matrix16 Multiply(const Matrix16& a, const Matrix16& b);
std::optional<Matrix16> Invert(const Matrix16& matrix);
// Previous-frame clip position of a current-frame clip position: previous * inverse(current).
Matrix16 CurrentToPrevious(const Matrix16& previous, const Matrix16& current);
std::array<float, 4> TransformPoint(const Matrix16& matrix, float x, float y, float z);
// Camera-to-world transforms: rotation in the upper 3x3, position in m[12..14].
float CameraTravelMeters(const Matrix16& previousCamera, const Matrix16& currentCamera);
float CameraTurnRadians(const Matrix16& previousCamera, const Matrix16& currentCamera);
bool IsCameraCut(const Matrix16& previousCamera, const Matrix16& currentCamera);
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
