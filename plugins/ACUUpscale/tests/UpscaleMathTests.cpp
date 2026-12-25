#include "../src/UpscaleMath.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

bool Near(float actual, float expected, float tolerance = 1e-5f)
{
    return std::fabs(actual - expected) <= tolerance;
}

bool IsIdentity(const Matrix16& matrix)
{
    for (int i = 0; i < 16; ++i)
    {
        if (!Near(matrix.m[i], (i % 5 == 0) ? 1.0f : 0.0f, 1e-4f))
        {
            return false;
        }
    }
    return true;
}

int TestParse()
{
    const auto first = ParseJitterSpec("32 0");
    if (!first || first->x != 32.0f || first->y != 0.0f)
    {
        return Fail("parse basic jitter");
    }
    const auto second = ParseJitterSpec("  -0.5\t0.25\r\n");
    if (!second || second->x != -0.5f || second->y != 0.25f)
    {
        return Fail("parse whitespace jitter");
    }
    const auto signedValues = ParseJitterSpec("+1.5 -2.5");
    if (!signedValues || signedValues->x != 1.5f || signedValues->y != -2.5f)
    {
        return Fail("parse signed jitter");
    }
    constexpr std::array<std::string_view, 8> invalidSpecs{
        "", "   ", "1", "1 2 3", "a 1", "1 b", "nan 0", "inf 0",
    };
    for (const std::string_view spec : invalidSpecs)
    {
        if (ParseJitterSpec(spec))
        {
            return Fail("reject invalid jitter spec");
        }
    }
    return 0;
}

int TestKindMask()
{
    std::string first = "cb 0.25 0.25 mask=7f7";
    if (ExtractKindMask(first) != 0x7F7)
    {
        return Fail("kind mask basic value");
    }
    if (first.find("mask=") != std::string::npos)
    {
        return Fail("kind mask token erased");
    }
    first.erase(first.find("cb"), 2);
    const auto firstSpec = ParseJitterSpec(first);
    if (!firstSpec || firstSpec->x != 0.25f || firstSpec->y != 0.25f)
    {
        return Fail("kind mask rest parses");
    }
    std::string second = "0 0";
    if (ExtractKindMask(second) != 0xFFFFFFFF)
    {
        return Fail("kind mask absent");
    }
    if (second != "0 0")
    {
        return Fail("kind mask absent leaves text");
    }
    std::string third = "mask=FFFF 1 2";
    if (ExtractKindMask(third) != 0xFFFF)
    {
        return Fail("kind mask leading token");
    }
    const auto thirdSpec = ParseJitterSpec(third);
    if (!thirdSpec || thirdSpec->x != 1.0f || thirdSpec->y != 2.0f)
    {
        return Fail("kind mask leading rest parses");
    }
    std::string fourth = "1 2 mask=xyz";
    if (ExtractKindMask(fourth) != 0xFFFFFFFF)
    {
        return Fail("kind mask malformed value");
    }
    if (fourth.find("mask=") != std::string::npos)
    {
        return Fail("kind mask malformed erased");
    }
    const auto fourthSpec = ParseJitterSpec(fourth);
    if (!fourthSpec || fourthSpec->x != 1.0f || fourthSpec->y != 2.0f)
    {
        return Fail("kind mask malformed rest parses");
    }
    std::string fifth = "1 2 mask=123456789";
    if (ExtractKindMask(fifth) != 0xFFFFFFFF)
    {
        return Fail("kind mask too long");
    }
    return 0;
}

int TestHalton()
{
    if (!Near(Halton(1, 2), 0.5f) || !Near(Halton(2, 2), 0.25f) || !Near(Halton(3, 2), 0.75f))
    {
        return Fail("halton base 2");
    }
    if (!Near(Halton(1, 3), 1.0f / 3.0f) || !Near(Halton(2, 3), 2.0f / 3.0f) || !Near(Halton(3, 3), 1.0f / 9.0f) || !Near(Halton(4, 3), 4.0f / 9.0f))
    {
        return Fail("halton base 3");
    }
    if (JitterPhaseCount(2560, 2560) != 8 || JitterPhaseCount(1706, 2560) != 18 || JitterPhaseCount(0, 2560) != 8)
    {
        return Fail("jitter phase count");
    }
    const PixelOffset first = HaltonJitter(0, 8);
    const PixelOffset wrapped = HaltonJitter(8, 8);
    if (!Near(first.x, 0.0f) || !Near(first.y, 1.0f / 3.0f - 0.5f) || !Near(wrapped.x, first.x) || !Near(wrapped.y, first.y))
    {
        return Fail("halton jitter sequence");
    }
    return 0;
}

int TestNeedsComposite()
{
    if (!NeedsComposite(1760, 990, 2560, 1440))
    {
        return Fail("composite for smaller render");
    }
    if (NeedsComposite(2560, 1440, 2560, 1440))
    {
        return Fail("no composite at native");
    }
    if (NeedsComposite(0, 0, 2560, 1440))
    {
        return Fail("no composite for empty render");
    }
    if (NeedsComposite(2560, 1440, 1760, 990))
    {
        return Fail("no composite when render is larger");
    }
    if (!NeedsComposite(2560, 990, 2560, 1440))
    {
        return Fail("composite when one axis is smaller");
    }
    return 0;
}

int TestRenderScaleTarget()
{
    if (!IsRenderScaleTarget(1760, 990, 1760, 990) || !IsRenderScaleTarget(880, 495, 1760, 990)
        || !IsRenderScaleTarget(440, 247, 1760, 990) || !IsRenderScaleTarget(220, 123, 1760, 990))
    {
        return Fail("render scale target accepts render size and fractions");
    }
    if (IsRenderScaleTarget(110, 61, 1760, 990))
    {
        return Fail("render scale target rejects k=4");
    }
    if (IsRenderScaleTarget(512, 256, 1760, 990) || IsRenderScaleTarget(1024, 512, 1760, 990) || IsRenderScaleTarget(1, 1, 1760, 990)
        || IsRenderScaleTarget(8, 8, 1760, 990) || IsRenderScaleTarget(2560, 1440, 1760, 990) || IsRenderScaleTarget(880, 494, 1760, 990))
    {
        return Fail("render scale target rejects non-fraction sizes");
    }
    if (IsRenderScaleTarget(1760, 990, 0, 0) || IsRenderScaleTarget(0, 0, 0, 0))
    {
        return Fail("render scale target rejects zero render size");
    }
    return 0;
}

int TestMatrices()
{
    const Matrix16 m{{2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 3.0f, 0.0f, 0.0f, 1.0f, 0.5f, 4.0f, 1.0f, 5.0f, -2.0f, 0.25f, 1.0f}};
    const auto inverse = Invert(m);
    if (!inverse || !IsIdentity(Multiply(m, *inverse)) || !IsIdentity(Multiply(*inverse, m)))
    {
        return Fail("matrix inverse");
    }
    // Column-major: element (row 0, column 3) is m[12]; transforming the origin returns the translation column.
    const auto point = TransformPoint(m, 0.0f, 0.0f, 0.0f);
    if (!Near(point[0], 5.0f) || !Near(point[1], -2.0f) || !Near(point[2], 0.25f) || !Near(point[3], 1.0f))
    {
        return Fail("transform point uses column-major storage");
    }
    const Matrix16 singular{{1, 2, 3, 4, 2, 4, 6, 8, 0, 0, 1, 0, 0, 0, 0, 1}};
    if (Invert(singular))
    {
        return Fail("singular matrix has no inverse");
    }
    return 0;
}

constexpr double kRenderWidth = 1760.0;
constexpr double kRenderHeight = 990.0;

std::array<double, 4> TransformVector(const Matrix16& matrix, double x, double y, double z, double w)
{
    const double v[4] = {x, y, z, w};
    std::array<double, 4> result{};
    for (int row = 0; row < 4; ++row)
    {
        double sum = 0.0;
        for (int column = 0; column < 4; ++column)
        {
            sum += static_cast<double>(matrix.m[column * 4 + row]) * v[column];
        }
        result[row] = sum;
    }
    return result;
}

// Maps a current-frame pixel through a current-to-previous matrix (mirrors the motion shader).
void MapToPrevious(const Matrix16& currentToPrevious, double px, double py, double depth, double& outX, double& outY)
{
    const double ndcX = px / kRenderWidth * 2.0 - 1.0;
    const double ndcY = 1.0 - py / kRenderHeight * 2.0;
    const double ndcZ = 1.0 - depth;
    const std::array<double, 4> p = TransformVector(currentToPrevious, ndcX, ndcY, ndcZ, 1.0);
    outX = (p[0] / p[3] + 1.0) / 2.0 * kRenderWidth;
    outY = (1.0 - p[1] / p[3]) / 2.0 * kRenderHeight;
}

int TestCurrentToPreviousStatic()
{
    // Real logged matrix, column-major order as stored.
    const Matrix16 vp{{0.4967732f, 0.4784184f, 0.9093661f, 0.9093459f, -1.26387f, 0.1879343f, 0.3574431f, 0.3574351f,
        -5.97965e-05f, 2.358861f, -0.2129135f, -0.2129088f, -226.9844f, -320.1223f, -497.5636f, -497.4525f}};
    const Matrix16 currentToPrevious = CurrentToPrevious(vp, vp);
    constexpr double kPx[] = {0.0, 440.0, 880.0, 1320.0, 1759.0};
    constexpr double kPy[] = {0.0, 495.0, 989.0};
    constexpr double kDepths[] = {0.002, 0.005, 0.02, 0.05, 0.3};
    for (double px : kPx)
    {
        for (double py : kPy)
        {
            for (double depth : kDepths)
            {
                double prevX = 0.0;
                double prevY = 0.0;
                MapToPrevious(currentToPrevious, px, py, depth, prevX, prevY);
                if (!(std::fabs(prevX - px) <= 0.01 && std::fabs(prevY - py) <= 0.01))
                {
                    std::printf("static drift px=%f py=%f depth=%f -> (%f, %f)\n", px, py, depth, prevX, prevY);
                    return Fail("static camera reprojection drifts");
                }
            }
        }
    }
    return 0;
}

int TestProvider()
{
    if (ProviderMajorVersion("4.1.1") != 4)
    {
        return Fail("provider major 4");
    }
    if (ProviderMajorVersion("3.1.5") != 3)
    {
        return Fail("provider major 3");
    }
    if (ProviderMajorVersion("FSR 2.3.4") != 2)
    {
        return Fail("provider major embedded");
    }
    if (ProviderMajorVersion("none") != -1)
    {
        return Fail("provider major none");
    }
    const std::vector<std::string> names{"4.1.1", "3.1.5", "2.3.4"};
    const auto third = FindProviderIndex(names, 3);
    if (!third || *third != 1)
    {
        return Fail("find provider 3");
    }
    const auto fourth = FindProviderIndex(names, 4);
    if (!fourth || *fourth != 0)
    {
        return Fail("find provider 4");
    }
    if (FindProviderIndex(names, 1))
    {
        return Fail("find provider missing");
    }
    if (FindProviderIndex({}, 4))
    {
        return Fail("find provider empty");
    }
    return 0;
}

int TestCurrentToPreviousMove()
{
    // Holder projection, row-major.
    constexpr double kProj[4][4] = {
        {1.357995, 0.0, 0.0, 0.0},
        {0.0, 2.414214, 0.0, 0.0},
        {0.0, 0.0, -1.000022, -0.1000022},
        {0.0, 0.0, -1.0, 0.0},
    };
    constexpr double kEye[3] = {539.7778, 32.56768, 23.63939};
    constexpr double kEyePrev[3] = {539.7778 + 0.05, 32.56768, 23.63939 + 0.02};
    const double c = std::cos(0.4);
    const double s = std::sin(0.4);
    // Rotation about Y by 0.4 rad, row-major rows.
    const double rot[3][3] = {{c, 0.0, s}, {0.0, 1.0, 0.0}, {-s, 0.0, c}};
    const double rotT[3][3] = {{c, 0.0, -s}, {0.0, 1.0, 0.0}, {s, 0.0, c}};

    const auto buildViewProjection = [&](const double eye[3])
    {
        double view[4][4] = {};
        for (int row = 0; row < 3; ++row)
        {
            double t = 0.0;
            for (int k = 0; k < 3; ++k)
            {
                view[row][k] = rot[row][k];
                t += rot[row][k] * eye[k];
            }
            view[row][3] = -t;
        }
        view[3][3] = 1.0;
        Matrix16 result{};
        for (int row = 0; row < 4; ++row)
        {
            for (int column = 0; column < 4; ++column)
            {
                double sum = 0.0;
                for (int k = 0; k < 4; ++k)
                {
                    sum += kProj[row][k] * view[k][column];
                }
                result.m[column * 4 + row] = static_cast<float>(sum);
            }
        }
        return result;
    };

    const Matrix16 current = buildViewProjection(kEye);
    const Matrix16 previous = buildViewProjection(kEyePrev);
    const Matrix16 currentToPrevious = CurrentToPrevious(previous, current);
    constexpr double kDistances[] = {1.0, 10.0, 100.0};
    for (double dist : kDistances)
    {
        const double offsets[] = {-0.3 * dist, 0.0, 0.3 * dist};
        for (double dx : offsets)
        {
            for (double dy : offsets)
            {
                // World point from camera-space (dx, dy, -dist).
                const double cam[3] = {dx, dy, -dist};
                double w[3] = {};
                for (int row = 0; row < 3; ++row)
                {
                    double sum = kEye[row];
                    for (int k = 0; k < 3; ++k)
                    {
                        sum += rotT[row][k] * cam[k];
                    }
                    w[row] = sum;
                }
                const std::array<double, 4> pc = TransformVector(current, w[0], w[1], w[2], 1.0);
                const std::array<double, 4> pp = TransformVector(previous, w[0], w[1], w[2], 1.0);
                const double curPx = (pc[0] / pc[3] + 1.0) / 2.0 * kRenderWidth;
                const double curPy = (1.0 - pc[1] / pc[3]) / 2.0 * kRenderHeight;
                const double curDepth = 1.0 - pc[2] / pc[3];
                double mappedX = 0.0;
                double mappedY = 0.0;
                MapToPrevious(currentToPrevious, curPx, curPy, curDepth, mappedX, mappedY);
                const double expX = (pp[0] / pp[3] + 1.0) / 2.0 * kRenderWidth;
                const double expY = (1.0 - pp[1] / pp[3]) / 2.0 * kRenderHeight;
                if (!(std::fabs(mappedX - expX) <= 0.02 && std::fabs(mappedY - expY) <= 0.02))
                {
                    std::printf("move mismatch dist=%f dx=%f dy=%f mapped=(%f, %f) expected=(%f, %f)\n", dist, dx, dy, mappedX, mappedY, expX, expY);
                    return Fail("moving camera reprojection mismatch");
                }
            }
        }
    }
    return 0;
}

int TestChangedWords()
{
    const std::array<uint8_t, 16> identical{};
    if (!ChangedWords(identical.data(), identical.data(), identical.size(), 16).empty())
    {
        return Fail("changed words identical blocks");
    }
    {
        const std::array<uint8_t, 16> previous{};
        std::array<uint8_t, 16> current{};
        const int32_t value = 1234;
        std::memcpy(current.data() + 8, &value, sizeof(value));
        const std::vector<WordChange> changes = ChangedWords(previous.data(), current.data(), previous.size(), 16);
        if (changes.size() != 1)
        {
            return Fail("changed words single count");
        }
        float expected = 0.0f;
        std::memcpy(&expected, &value, sizeof(expected));
        if (changes[0].offset != 8 || changes[0].asInt != value
            || std::memcmp(&changes[0].asFloat, &expected, sizeof(float)) != 0)
        {
            return Fail("changed words single value");
        }
    }
    {
        const std::array<uint8_t, 16> previous{};
        std::array<uint8_t, 16> current{};
        current[0] = 1;
        current[5] = 2;
        current[15] = 3;
        const std::vector<WordChange> changes = ChangedWords(previous.data(), current.data(), previous.size(), 2);
        if (changes.size() != 2 || changes[0].offset != 0 || changes[1].offset != 4)
        {
            return Fail("changed words max count keeps first by offset");
        }
    }
    {
        const std::array<uint8_t, 10> previous{};
        std::array<uint8_t, 10> current{};
        current[8] = 1;
        current[9] = 2;
        if (!ChangedWords(previous.data(), current.data(), previous.size(), 16).empty())
        {
            return Fail("changed words ignores trailing bytes");
        }
    }
    return 0;
}

int TestSceneCommand()
{
    const auto pos = ParseSceneCommand("pos");
    if (!pos || pos->verb != SceneVerb::Pos)
    {
        return Fail("scene pos");
    }
    const auto night = ParseSceneCommand("tod night");
    if (!night || night->verb != SceneVerb::TimeOfDay || night->seasonId != 7)
    {
        return Fail("scene tod night");
    }
    const auto day = ParseSceneCommand("TOD Day");
    if (!day || day->verb != SceneVerb::TimeOfDay || day->seasonId != 5)
    {
        return Fail("scene tod day");
    }
    const auto morning = ParseSceneCommand("tod morning");
    if (!morning || morning->seasonId != 4)
    {
        return Fail("scene tod morning");
    }
    const auto evening = ParseSceneCommand("tod evening");
    if (!evening || evening->seasonId != 6)
    {
        return Fail("scene tod evening");
    }
    const auto rain = ParseSceneCommand("weather heavyrain");
    if (!rain || rain->verb != SceneVerb::Weather || rain->weather != "heavyrain")
    {
        return Fail("scene weather heavyrain");
    }
    const auto free = ParseSceneCommand("Weather FREE");
    if (!free || free->verb != SceneVerb::Weather || free->weather != "free")
    {
        return Fail("scene weather free");
    }
    const auto teleport = ParseSceneCommand("teleport 1.5 -2 30");
    if (!teleport || teleport->verb != SceneVerb::Teleport || !Near(teleport->xyz[0], 1.5f)
        || !Near(teleport->xyz[1], -2.0f) || !Near(teleport->xyz[2], 30.0f))
    {
        return Fail("scene teleport values");
    }
    const auto move = ParseSceneCommand("move 0 0 -12.5");
    if (!move || move->verb != SceneVerb::Move || !Near(move->xyz[0], 0.0f) || !Near(move->xyz[1], 0.0f)
        || !Near(move->xyz[2], -12.5f))
    {
        return Fail("scene move values");
    }
    const auto padded = ParseSceneCommand("  TELEPORT 1 2 3  ");
    if (!padded || padded->verb != SceneVerb::Teleport || !Near(padded->xyz[2], 3.0f))
    {
        return Fail("scene padded teleport");
    }
    constexpr std::array<std::string_view, 10> invalidSpecs{
        "weather snow", "teleport 1 2", "tod", "# note", "", "   ", "pos now", "move 1 2", "tod noon", "dance",
    };
    for (const std::string_view spec : invalidSpecs)
    {
        if (ParseSceneCommand(spec))
        {
            return Fail("scene rejects invalid command");
        }
    }
    return 0;
}

Matrix16 TranslatedCamera(const Matrix16& camera, float dx, float dy, float dz)
{
    Matrix16 result = camera;
    result.m[12] += dx;
    result.m[13] += dy;
    result.m[14] += dz;
    return result;
}

Matrix16 RotatedWorldZ(const Matrix16& camera, float radians)
{
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    Matrix16 result = camera;
    for (int column = 0; column < 3; ++column)
    {
        const float x = camera.m[column * 4 + 0];
        const float y = camera.m[column * 4 + 1];
        result.m[column * 4 + 0] = c * x - s * y;
        result.m[column * 4 + 1] = s * x + c * y;
    }
    return result;
}

int TestCameraCut()
{
    constexpr float kPi = 3.14159265f;
    const Matrix16 a{{-0.9659019f, 0.2589083f, -0.000256693f, 0.0f, -0.2519517f, -0.9401765f, -0.2293216f, 0.0f,
        -0.05961461f, -0.2214375f, 0.9733506f, 0.0f, 539.483f, 35.00886f, 25.21739f, 1.0f}};
    const Matrix16 b{{-0.9659746f, 0.2586379f, -0.0003984384f, 0.0f, -0.2511378f, -0.9383286f, -0.2376342f, 0.0f,
        -0.06183507f, -0.2294484f, 0.9713547f, 0.0f, 539.5355f, 35.20509f, 25.29353f, 1.0f}};
    if (!Near(CameraTravelMeters(a, a), 0.0f) || !Near(CameraTurnRadians(a, a), 0.0f, 1e-3f) || IsCameraCut(a, a))
    {
        return Fail("camera cut identical");
    }
    if (IsCameraCut(a, b) || !Near(CameraTravelMeters(a, b), 0.21f, 0.02f))
    {
        return Fail("camera cut real motion");
    }
    if (!IsCameraCut(a, TranslatedCamera(a, 60.0f, 0.0f, 0.0f)))
    {
        return Fail("camera cut teleport");
    }
    if (IsCameraCut(a, TranslatedCamera(a, 1.4f, 0.0f, 0.0f)))
    {
        return Fail("camera cut below distance");
    }
    if (!IsCameraCut(a, TranslatedCamera(a, 1.6f, 0.0f, 0.0f)))
    {
        return Fail("camera cut above distance");
    }
    const Matrix16 turn20 = RotatedWorldZ(a, 20.0f * kPi / 180.0f);
    if (IsCameraCut(a, turn20) || !Near(CameraTurnRadians(a, turn20), 20.0f * kPi / 180.0f, 1e-3f))
    {
        return Fail("camera cut small turn");
    }
    if (!IsCameraCut(a, RotatedWorldZ(a, 30.0f * kPi / 180.0f)))
    {
        return Fail("camera cut big turn");
    }
    const Matrix16 reverse = TranslatedCamera(RotatedWorldZ(a, kPi), 2.0f, 0.0f, 0.0f);
    if (!IsCameraCut(a, reverse) || !Near(CameraTurnRadians(a, reverse), kPi, 1e-3f))
    {
        return Fail("camera cut reverse shot");
    }
    return 0;
}

bool IsFull(const std::optional<ViewportRect>& result, unsigned width, unsigned height)
{
    return result && Near(result->x, 0.0f) && Near(result->y, 0.0f) && Near(result->width, static_cast<float>(width))
        && Near(result->height, static_cast<float>(height));
}

int TestFrameDumpCount()
{
    constexpr std::pair<std::string_view, int> cases[]{
        {"", 0},
        {"   ", 0},
        {"60", 60},
        {" 60\r\n", 60},
        {"\t7\n", 7},
        {"0", 0},
        {"240", 240},
        {"241", 0},
        {"1000", 0},
        {"-5", 0},
        {"abc", 0},
        {"12x", 0},
        {"1 2", 0},
    };
    for (const auto& [text, expected] : cases)
    {
        if (ParseFrameDumpCount(std::string(text)) != expected)
        {
            return Fail("frame dump count");
        }
    }
    return 0;
}

int TestWidenCentralStrip()
{
    if (!IsFull(WidenCentralStrip(ViewportRect{853.333f, 0.0f, 853.333f, 1440.0f}, 2560, 1440), 2560, 1440))
    {
        return Fail("widen fractional central strip");
    }
    if (!IsFull(WidenCentralStrip(ViewportRect{853.0f, 0.0f, 853.0f, 1440.0f}, 2560, 1440), 2560, 1440))
    {
        return Fail("widen integer central strip");
    }
    if (!IsFull(WidenCentralStrip(ViewportRect{320.0f, 0.0f, 1920.0f, 1440.0f}, 2560, 1440), 2560, 1440))
    {
        return Fail("widen centered pillarbox");
    }
    if (WidenCentralStrip(ViewportRect{0.0f, 0.0f, 2560.0f, 1440.0f}, 2560, 1440))
    {
        return Fail("reject already full viewport");
    }
    if (WidenCentralStrip(ViewportRect{0.0f, 0.0f, 1280.0f, 1440.0f}, 2560, 1440))
    {
        return Fail("reject left half");
    }
    if (WidenCentralStrip(ViewportRect{100.0f, 0.0f, 853.0f, 1440.0f}, 2560, 1440))
    {
        return Fail("reject off-center strip");
    }
    if (WidenCentralStrip(ViewportRect{853.0f, 10.0f, 853.0f, 1420.0f}, 2560, 1440))
    {
        return Fail("reject offset strip");
    }
    if (WidenCentralStrip(ViewportRect{1270.0f, 0.0f, 20.0f, 1440.0f}, 2560, 1440))
    {
        return Fail("reject narrower than eighth strip");
    }
    if (WidenCentralStrip(ViewportRect{853.0f, 0.0f, 853.0f, 1440.0f}, 0, 0))
    {
        return Fail("reject empty target");
    }
    return 0;
}
}

bool NearVec(const std::array<float, 3>& actual, const std::array<float, 3>& expected, float tolerance = 1e-5f)
{
    return Near(actual[0], expected[0], tolerance) && Near(actual[1], expected[1], tolerance)
        && Near(actual[2], expected[2], tolerance);
}

float VecLength(const std::array<float, 3>& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

std::array<float, 3> Cross(const std::array<float, 3>& a, const std::array<float, 3>& b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

bool AllFinite(const std::array<float, 3>& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

int TestCameraBasis()
{
    const Matrix16 identity{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    const CameraBasis id = CameraBasisFrom(identity);
    if (!NearVec(id.right, {1.0f, 0.0f, 0.0f}) || !NearVec(id.forward, {0.0f, 1.0f, 0.0f})
        || !NearVec(id.up, {0.0f, 0.0f, 1.0f}) || !NearVec(id.position, {0.0f, 0.0f, 0.0f}))
    {
        return Fail("camera basis identity");
    }
    const Matrix16 real{{-0.146386f, -0.9892272f, 0.0006663781f, 0, 0.9875883f, -0.1461822f, -0.05744529f, 0,
        0.05692386f, -0.007751087f, 0.9983485f, 0, 493.1483f, -6.79686f, 1.29491f, 1}};
    const CameraBasis basis = CameraBasisFrom(real);
    if (!NearVec(basis.forward, {0.98759f, -0.14618f, -0.05745f}, 1e-3f))
    {
        return Fail("camera basis real forward");
    }
    if (!NearVec(basis.position, {493.1483f, -6.79686f, 1.29491f}, 1e-3f))
    {
        return Fail("camera basis real position");
    }
    if (!Near(VecLength(basis.right), 1.0f, 1e-3f) || !Near(VecLength(basis.forward), 1.0f, 1e-3f)
        || !Near(VecLength(basis.up), 1.0f, 1e-3f))
    {
        return Fail("camera basis unit axes");
    }
    if (!NearVec(Cross(basis.right, basis.forward), basis.up, 1e-3f))
    {
        return Fail("camera basis right cross forward");
    }
    Matrix16 scaled = real;
    for (int i = 0; i <= 10; ++i)
    {
        if (i != 3 && i != 7)
        {
            scaled.m[i] *= 2.0f;
        }
    }
    const CameraBasis normalized = CameraBasisFrom(scaled);
    if (!NearVec(normalized.right, basis.right, 1e-5f) || !NearVec(normalized.forward, basis.forward, 1e-5f)
        || !NearVec(normalized.up, basis.up, 1e-5f))
    {
        return Fail("camera basis scaled rows normalize");
    }
    const Matrix16 zeros{};
    const CameraBasis empty = CameraBasisFrom(zeros);
    if (!NearVec(empty.right, {0.0f, 0.0f, 0.0f}) || !NearVec(empty.forward, {0.0f, 0.0f, 0.0f})
        || !NearVec(empty.up, {0.0f, 0.0f, 0.0f}) || !NearVec(empty.position, {0.0f, 0.0f, 0.0f}))
    {
        return Fail("camera basis zeros");
    }
    if (!AllFinite(empty.right) || !AllFinite(empty.forward) || !AllFinite(empty.up) || !AllFinite(empty.position))
    {
        return Fail("camera basis zeros finite");
    }
    return 0;
}

int main()
{
    if (TestParse() || TestKindMask() || TestHalton() || TestNeedsComposite() || TestRenderScaleTarget() || TestMatrices() || TestCurrentToPreviousStatic() || TestCurrentToPreviousMove() || TestProvider() || TestChangedWords() || TestSceneCommand() || TestCameraCut() || TestFrameDumpCount() || TestWidenCentralStrip() || TestCameraBasis())
    {
        return 1;
    }
    std::printf("OK UpscaleMathTests\n");
    return 0;
}
