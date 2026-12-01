#include "../src/CameraConstants.h"
#include "../src/UpscaleMath.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <vector>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

bool Near(float actual, float expected, float tolerance)
{
    return std::fabs(actual - expected) <= tolerance;
}

bool RelNear(float actual, float expected, float tolerance)
{
    return std::fabs(actual - expected) <= tolerance * (1.0f + std::fabs(expected));
}

constexpr float kP00 = 1.357995f;
constexpr float kP11 = 2.414214f;

Matrix16 TestProjection()
{
    Matrix16 projection{};
    projection.m[0] = kP00;
    projection.m[5] = kP11;
    projection.m[10] = 2.229214e-05f;
    projection.m[11] = 0.1000022f;
    projection.m[14] = -1.0f;
    return projection;
}

Matrix16 TestView()
{
    Matrix16 view{};
    view.m[0] = -0.9658853f;
    view.m[1] = 0.2589712f;
    view.m[2] = 0.0002183245f;
    view.m[3] = 512.0109f;
    view.m[4] = -0.06182037f;
    view.m[5] = -0.2313899f;
    view.m[6] = 0.970895f;
    view.m[7] = 16.94646f;
    view.m[8] = 0.2514844f;
    view.m[9] = 0.9377597f;
    view.m[10] = 0.2395058f;
    view.m[11] = -174.7544f;
    view.m[15] = 1.0f;
    return view;
}

Matrix16 MultiplyRows(const Matrix16& a, const Matrix16& b)
{
    Matrix16 result{};
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            float sum = 0.0f;
            for (size_t k = 0; k < 4; ++k)
            {
                sum += a.m[row * 4 + k] * b.m[k * 4 + column];
            }
            result.m[row * 4 + column] = sum;
        }
    }
    return result;
}

std::array<float, 4> TransformRows(const float* rows, float x, float y, float z)
{
    return {rows[0] * x + rows[1] * y + rows[2] * z + rows[3], rows[4] * x + rows[5] * y + rows[6] * z + rows[7],
        rows[8] * x + rows[9] * y + rows[10] * z + rows[11], rows[12] * x + rows[13] * y + rows[14] * z + rows[15]};
}

std::array<float, 4> TransformHomogeneous(const float* rows, const std::array<float, 4>& point)
{
    return {rows[0] * point[0] + rows[1] * point[1] + rows[2] * point[2] + rows[3] * point[3],
        rows[4] * point[0] + rows[5] * point[1] + rows[6] * point[2] + rows[7] * point[3],
        rows[8] * point[0] + rows[9] * point[1] + rows[10] * point[2] + rows[11] * point[3],
        rows[12] * point[0] + rows[13] * point[1] + rows[14] * point[2] + rows[15] * point[3]};
}

struct TestScene
{
    Matrix16 projection;
    Matrix16 view;
    Matrix16 viewProjection;
    Matrix16 relative;
    Matrix16 invProjection;
    Matrix16 invViewProjection;
    Matrix16 invView;
    std::vector<float> buffer608;
    std::vector<float> buffer208;
};

void StoreRows(std::vector<float>& buffer, size_t offset, const Matrix16& matrix)
{
    for (size_t i = 0; i < 16; ++i)
    {
        buffer[offset + i] = matrix.m[i];
    }
}

std::vector<float> SentinelBuffer(size_t floats)
{
    std::vector<float> data(floats);
    for (size_t i = 0; i < floats; ++i)
    {
        data[i] = 1000.0f + static_cast<float>(i);
    }
    return data;
}

std::optional<TestScene> MakeScene()
{
    TestScene scene{};
    scene.projection = TestProjection();
    scene.view = TestView();
    scene.viewProjection = MultiplyRows(scene.projection, scene.view);
    Matrix16 linearView = scene.view;
    linearView.m[3] = 0.0f;
    linearView.m[7] = 0.0f;
    linearView.m[11] = 0.0f;
    scene.relative = MultiplyRows(scene.projection, linearView);
    const std::optional<Matrix16> invProjection = Invert(scene.projection);
    const std::optional<Matrix16> invViewProjection = Invert(scene.viewProjection);
    const std::optional<Matrix16> invView = Invert(scene.view);
    if (!invProjection || !invViewProjection || !invView)
    {
        return std::nullopt;
    }
    scene.invProjection = *invProjection;
    scene.invViewProjection = *invViewProjection;
    scene.invView = *invView;
    scene.buffer608 = SentinelBuffer(152);
    StoreRows(scene.buffer608, 40, scene.projection);
    StoreRows(scene.buffer608, 56, scene.viewProjection);
    StoreRows(scene.buffer608, 72, scene.relative);
    StoreRows(scene.buffer608, 92, scene.invProjection);
    StoreRows(scene.buffer608, 108, scene.invViewProjection);
    scene.buffer208 = SentinelBuffer(52);
    StoreRows(scene.buffer208, 0, scene.viewProjection);
    Matrix16 identity{};
    identity.m[0] = 1.0f;
    identity.m[5] = 1.0f;
    identity.m[10] = 1.0f;
    identity.m[15] = 1.0f;
    StoreRows(scene.buffer208, 16, identity);
    return scene;
}

int TestClassify(const TestScene& scene)
{
    if (ClassifyCameraBuffer(scene.buffer608, kP00, kP11) != CameraBufferKind::Camera608)
    {
        return Fail("classify 608 buffer");
    }
    if (ClassifyCameraBuffer(scene.buffer208, kP00, kP11) != CameraBufferKind::ViewProjection208)
    {
        return Fail("classify 208 buffer");
    }
    return 0;
}

int TestReject(const TestScene& scene)
{
    std::vector<float> ortho = scene.buffer208;
    ortho[12] = 0.0f;
    ortho[13] = 0.0f;
    ortho[14] = 0.0f;
    ortho[15] = 1.0f;
    if (ClassifyCameraBuffer(ortho, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("reject orthographic row");
    }
    if (ClassifyCameraBuffer(scene.buffer208, 1.0f, kP11) != CameraBufferKind::None)
    {
        return Fail("reject mismatched p00");
    }
    if (ClassifyCameraBuffer(std::vector<float>(52, 0.0f), kP00, kP11) != CameraBufferKind::None
        || ClassifyCameraBuffer(std::vector<float>(152, 0.0f), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("reject zero buffers");
    }
    std::vector<float> shortBuffer(51, 0.0f);
    StoreRows(shortBuffer, 0, scene.viewProjection);
    std::vector<float> longBuffer = scene.buffer608;
    longBuffer.push_back(0.0f);
    if (ClassifyCameraBuffer(shortBuffer, kP00, kP11) != CameraBufferKind::None
        || ClassifyCameraBuffer(longBuffer, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("reject wrong sizes");
    }
    std::vector<float> untouched = scene.buffer208;
    ApplyClipJitter(untouched, CameraBufferKind::None, {0.01f, -0.02f});
    if (untouched != scene.buffer208)
    {
        return Fail("None leaves data alone");
    }
    return 0;
}

Matrix16 ForwardDepthMatrix()
{
    Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    viewProjection.m[8] = viewProjection.m[12] * 1.00002f;
    viewProjection.m[9] = viewProjection.m[13] * 1.00002f;
    viewProjection.m[10] = viewProjection.m[14] * 1.00002f;
    viewProjection.m[11] = viewProjection.m[15] - 0.1f;
    return viewProjection;
}

int TestClassify272()
{
    std::vector<float> data = SentinelBuffer(68);
    StoreRows(data, 4, ForwardDepthMatrix());
    if (ClassifyCameraBuffer(data, kP00, kP11) != CameraBufferKind::ViewProjection272)
    {
        return Fail("classify 272 buffer");
    }
    std::vector<float> shifted = SentinelBuffer(68);
    StoreRows(shifted, 0, ForwardDepthMatrix());
    if (ClassifyCameraBuffer(shifted, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("272 only at float 4");
    }
    std::vector<float> reversed = SentinelBuffer(68);
    StoreRows(reversed, 4, MultiplyRows(TestProjection(), TestView()));
    if (ClassifyCameraBuffer(reversed, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("272 rejects reversed depth");
    }
    return 0;
}

int TestReject272()
{
    Matrix16 far = ForwardDepthMatrix();
    far.m[11] = far.m[15] - 20.0f;
    std::vector<float> wide = SentinelBuffer(68);
    StoreRows(wide, 4, far);
    if (ClassifyCameraBuffer(wide, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("272 rejects wide near term");
    }
    std::vector<float> broken = SentinelBuffer(68);
    StoreRows(broken, 4, ForwardDepthMatrix());
    broken[10] = std::numeric_limits<float>::quiet_NaN();
    if (ClassifyCameraBuffer(broken, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("272 rejects NaN window");
    }
    return 0;
}

int CheckNdcShift(const float* beforeRows, const float* afterRows, const std::array<float, 4>& world)
{
    const std::array<float, 4> before = TransformRows(beforeRows, world[0], world[1], world[2]);
    const std::array<float, 4> after = TransformRows(afterRows, world[0], world[1], world[2]);
    if (before[3] <= 0.0f || after[3] <= 0.0f)
    {
        return Fail("point in front of camera");
    }
    if (!RelNear(after[0] / after[3] - before[0] / before[3], 0.01f, 1e-5f))
    {
        return Fail("ndc x shifts by jx");
    }
    if (!RelNear(after[1] / after[3] - before[1] / before[3], -0.02f, 1e-5f))
    {
        return Fail("ndc y shifts by jy");
    }
    if (!RelNear(after[2] / after[3], before[2] / before[3], 1e-5f))
    {
        return Fail("ndc z unchanged");
    }
    return 0;
}

int TestJitter208(const TestScene& scene)
{
    std::vector<float> data = scene.buffer208;
    ApplyClipJitter(data, CameraBufferKind::ViewProjection208, {0.01f, -0.02f});
    const std::array<float, 4> world = TransformRows(scene.invView.m, 1.0f, 2.0f, -10.0f);
    if (CheckNdcShift(scene.viewProjection.m, data.data(), world))
    {
        return 1;
    }
    for (size_t i = 16; i < data.size(); ++i)
    {
        if (data[i] != scene.buffer208[i])
        {
            return Fail("208 keeps world and tail");
        }
    }
    return 0;
}

bool InJitteredMatrices(size_t i)
{
    return (i >= 40 && i < 88) || (i >= 92 && i < 124);
}

int TestJitter608(const TestScene& scene)
{
    std::vector<float> data = scene.buffer608;
    ApplyClipJitter(data, CameraBufferKind::Camera608, {0.01f, -0.02f});
    const std::array<float, 4> world = TransformRows(scene.invView.m, 1.0f, 2.0f, -10.0f);
    if (CheckNdcShift(scene.viewProjection.m, data.data() + 56, world))
    {
        return 1;
    }
    const std::array<float, 4> clip = TransformHomogeneous(data.data() + 56, {world[0], world[1], world[2], 1.0f});
    const std::array<float, 4> back = TransformHomogeneous(data.data() + 108, clip);
    if (std::fabs(back[3]) <= 1e-6f)
    {
        return Fail("invVP round trip w");
    }
    for (size_t i = 0; i < 3; ++i)
    {
        if (!Near(back[i] / back[3], world[i], 1e-3f))
        {
            return Fail("invVP round trip");
        }
    }
    const std::array<float, 4> viewPoint{1.0f, 2.0f, -10.0f, 1.0f};
    const std::array<float, 4> viewClip = TransformHomogeneous(data.data() + 40, viewPoint);
    const std::array<float, 4> viewBack = TransformHomogeneous(data.data() + 92, viewClip);
    if (std::fabs(viewBack[3]) <= 1e-6f)
    {
        return Fail("invP round trip w");
    }
    for (size_t i = 0; i < 3; ++i)
    {
        if (!Near(viewBack[i] / viewBack[3], viewPoint[i], 1e-3f))
        {
            return Fail("invP round trip");
        }
    }
    for (size_t i = 0; i < data.size(); ++i)
    {
        if (!InJitteredMatrices(i) && data[i] != scene.buffer608[i])
        {
            return Fail("608 keeps other floats");
        }
    }
    return 0;
}

int TestJitter272()
{
    std::vector<float> data = SentinelBuffer(68);
    StoreRows(data, 4, ForwardDepthMatrix());
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::ViewProjection272, {0.25f, -0.5f});
    for (size_t i = 0; i < 4; ++i)
    {
        if (!Near(data[4 + i], before[4 + i] + 0.25f * before[16 + i], 1e-5f)
            || !Near(data[8 + i], before[8 + i] - 0.5f * before[16 + i], 1e-5f))
        {
            return Fail("272 jitters rows 0 and 1");
        }
    }
    for (size_t i = 0; i < data.size(); ++i)
    {
        if ((i < 4 || i >= 12) && data[i] != before[i])
        {
            return Fail("272 keeps other floats");
        }
    }
    return 0;
}

int TestPixel()
{
    const ClipOffset offset = PixelToClipOffset({0.5f, 0.25f}, 2560u, 1440u);
    if (!Near(offset.x, 0.000390625f, 1e-9f) || !Near(offset.y, -0.000347222f, 1e-9f))
    {
        return Fail("pixel to clip offset");
    }
    return 0;
}

Matrix16 Transposed(const Matrix16& matrix)
{
    Matrix16 result{};
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            result.m[row * 4 + column] = matrix.m[column * 4 + row];
        }
    }
    return result;
}

int TestScanRows(const TestScene& scene)
{
    std::vector<float> data(52, 0.0f);
    StoreRows(data, 0, scene.viewProjection);
    const std::vector<CameraScanHit> hits = ScanCameraLike(data, kP00, kP11);
    if (hits.size() != 1)
    {
        return Fail("scan rows finds one hit");
    }
    const CameraScanHit& hit = hits[0];
    if (hit.offset != 0 || hit.transposed || !hit.strict || !(hit.zRowRatio < 1e-3f))
    {
        return Fail("scan rows hit fields");
    }
    return 0;
}

int TestScanTransposed(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, Transposed(scene.viewProjection));
    const std::vector<CameraScanHit> hits = ScanCameraLike(data, kP00, kP11);
    bool found = false;
    for (const CameraScanHit& hit : hits)
    {
        if (hit.offset == 20 && !hit.transposed)
        {
            return Fail("scan transposed has no row hit");
        }
        if (hit.offset == 20 && hit.transposed && !hit.strict)
        {
            found = true;
        }
    }
    if (!found)
    {
        return Fail("scan transposed finds column hit");
    }
    return 0;
}

int TestScanDepthRow(const TestScene& scene)
{
    std::vector<float> data(52, 0.0f);
    Matrix16 depth = scene.viewProjection;
    depth.m[8] = 0.3f;
    depth.m[9] = 0.1f;
    depth.m[10] = 0.2f;
    depth.m[11] = 0.1f;
    StoreRows(data, 0, depth);
    const std::vector<CameraScanHit> hits = ScanCameraLike(data, kP00, kP11);
    for (const CameraScanHit& hit : hits)
    {
        if (hit.offset == 0 && !hit.transposed)
        {
            if (hit.strict || !(hit.zRowRatio > 0.1f))
            {
                return Fail("scan depth row hit fields");
            }
            return 0;
        }
    }
    return Fail("scan depth row finds hit");
}

int TestScanReject()
{
    if (!ScanCameraLike(std::vector<float>(52, 0.0f), kP00, kP11).empty())
    {
        return Fail("scan rejects zeros");
    }
    std::vector<float> identity(52, 0.0f);
    identity[0] = 1.0f;
    identity[5] = 1.0f;
    identity[10] = 1.0f;
    identity[15] = 1.0f;
    if (!ScanCameraLike(identity, kP00, kP11).empty())
    {
        return Fail("scan rejects identity");
    }
    return 0;
}

int TestScanNaN(const TestScene& scene)
{
    std::vector<float> data(52, 0.0f);
    StoreRows(data, 0, scene.viewProjection);
    data[5] = std::numeric_limits<float>::quiet_NaN();
    const std::vector<CameraScanHit> hits = ScanCameraLike(data, kP00, kP11);
    for (const CameraScanHit& hit : hits)
    {
        if (hit.offset == 0)
        {
            return Fail("scan skips NaN window");
        }
    }
    return 0;
}

using AugmentedMatrix = std::array<std::array<float, 8>, 4>;

void AugmentTestMatrix(AugmentedMatrix& augmented, const Matrix16& matrix)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            augmented[row][column] = matrix.m[row * 4 + column];
            augmented[row][4 + column] = (row == column) ? 1.0f : 0.0f;
        }
    }
}

size_t TestPivotRow(const AugmentedMatrix& augmented, size_t column)
{
    size_t pivot = column;
    for (size_t row = column + 1; row < 4; ++row)
    {
        if (std::fabs(augmented[row][column]) > std::fabs(augmented[pivot][column]))
        {
            pivot = row;
        }
    }
    return pivot;
}

void SwapTestRows(AugmentedMatrix& augmented, size_t a, size_t b)
{
    for (size_t k = 0; k < 8; ++k)
    {
        const float temp = augmented[a][k];
        augmented[a][k] = augmented[b][k];
        augmented[b][k] = temp;
    }
}

void NormalizeTestPivot(AugmentedMatrix& augmented, size_t column)
{
    const float divisor = augmented[column][column];
    for (size_t k = 0; k < 8; ++k)
    {
        augmented[column][k] /= divisor;
    }
}

void EliminateTestColumn(AugmentedMatrix& augmented, size_t column)
{
    for (size_t row = 0; row < 4; ++row)
    {
        if (row == column)
        {
            continue;
        }
        const float factor = augmented[row][column];
        for (size_t k = 0; k < 8; ++k)
        {
            augmented[row][k] -= factor * augmented[column][k];
        }
    }
}

bool StepTestColumn(AugmentedMatrix& augmented, size_t column)
{
    const size_t pivot = TestPivotRow(augmented, column);
    if (std::fabs(augmented[pivot][column]) <= 1e-9f)
    {
        return false;
    }
    SwapTestRows(augmented, column, pivot);
    NormalizeTestPivot(augmented, column);
    EliminateTestColumn(augmented, column);
    return true;
}

std::optional<Matrix16> InvertTestMatrix(const Matrix16& matrix)
{
    AugmentedMatrix augmented{};
    AugmentTestMatrix(augmented, matrix);
    for (size_t column = 0; column < 4; ++column)
    {
        if (!StepTestColumn(augmented, column))
        {
            return std::nullopt;
        }
    }
    Matrix16 result{};
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            result.m[row * 4 + column] = augmented[row][4 + column];
        }
    }
    return result;
}

std::array<float, 16> ToFloatArray(const Matrix16& matrix)
{
    std::array<float, 16> result{};
    for (size_t i = 0; i < 16; ++i)
    {
        result[i] = matrix.m[i];
    }
    return result;
}

Matrix16 ScaledTestMatrix(const Matrix16& matrix, float scale)
{
    Matrix16 result = matrix;
    for (size_t i = 0; i < 16; ++i)
    {
        result.m[i] *= scale;
    }
    return result;
}

int TestInverseHit(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("inverse helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, *inverse);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<InverseScanHit> hits = ScanInverseOf(data, references);
    if (hits.size() != 1)
    {
        return Fail("inverse scan finds one hit");
    }
    const InverseScanHit& hit = hits[0];
    if (hit.offset != 20 || hit.transposed || hit.reference != 0 || !Near(hit.scale, 1.0f, 1e-3f))
    {
        return Fail("inverse hit fields");
    }
    return 0;
}

int TestInverseHitTransposed(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("inverse helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, Transposed(*inverse));
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<InverseScanHit> hits = ScanInverseOf(data, references);
    if (hits.size() != 1)
    {
        return Fail("inverse scan finds transposed hit");
    }
    const InverseScanHit& hit = hits[0];
    if (hit.offset != 20 || !hit.transposed || hit.reference != 0 || !Near(hit.scale, 1.0f, 1e-3f))
    {
        return Fail("inverse transposed hit fields");
    }
    return 0;
}

int TestInverseScaled(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("inverse helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 0, ScaledTestMatrix(*inverse, 2.0f));
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<InverseScanHit> hits = ScanInverseOf(data, references);
    if (hits.size() != 1)
    {
        return Fail("scaled inverse finds one hit");
    }
    const InverseScanHit& hit = hits[0];
    if (hit.offset != 0 || hit.transposed || !Near(hit.scale, 2.0f, 1e-3f))
    {
        return Fail("scaled inverse hit fields");
    }
    return 0;
}

int TestInverseSelfReject(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, scene.viewProjection);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanInverseOf(data, references).empty())
    {
        return Fail("VP itself is no inverse hit");
    }
    return 0;
}

int TestInverseReferenceSelect(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.projection);
    if (!inverse)
    {
        return Fail("inverse helper inverts P");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 0, *inverse);
    std::array<std::array<float, 16>, 2> references{
        ToFloatArray(scene.projection), ToFloatArray(scene.viewProjection)};
    const std::vector<InverseScanHit> hits = ScanInverseOf(data, references);
    if (hits.size() != 1 || hits[0].reference != 0)
    {
        return Fail("inverse picks projection reference");
    }
    return 0;
}

int TestInverseNaN(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("inverse helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, *inverse);
    data[25] = std::numeric_limits<float>::quiet_NaN();
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    for (const InverseScanHit& hit : ScanInverseOf(data, references))
    {
        if (hit.offset == 20)
        {
            return Fail("inverse skips NaN window");
        }
    }
    return 0;
}

int TestInverseEmptyReferences(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("inverse helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, *inverse);
    const std::vector<std::array<float, 16>> noReferences;
    if (!ScanInverseOf(data, noReferences).empty())
    {
        return Fail("inverse needs references");
    }
    return 0;
}

std::optional<Matrix16> InverseForwardDepth()
{
    return InvertTestMatrix(ForwardDepthMatrix());
}

std::vector<float> Buffer496With(const Matrix16& matrix, size_t offset)
{
    std::vector<float> data = SentinelBuffer(124);
    StoreRows(data, offset, matrix);
    return data;
}

int TestClassify496()
{
    const std::optional<Matrix16> inverse = InverseForwardDepth();
    if (!inverse)
    {
        return Fail("496 helper inverts forward depth");
    }
    if (ClassifyCameraBuffer(Buffer496With(*inverse, 44), kP00, kP11)
        != CameraBufferKind::InverseViewProjection496)
    {
        return Fail("classify 496 buffer");
    }
    if (ClassifyCameraBuffer(Buffer496With(*inverse, 40), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("496 only at float 44");
    }
    const std::optional<Matrix16> reversed = InvertTestMatrix(MultiplyRows(TestProjection(), TestView()));
    if (!reversed)
    {
        return Fail("496 helper inverts reversed depth");
    }
    if (ClassifyCameraBuffer(Buffer496With(*reversed, 44), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("496 rejects reversed depth");
    }
    return 0;
}

int TestReject496()
{
    const std::optional<Matrix16> inverse = InverseForwardDepth();
    if (!inverse)
    {
        return Fail("496 helper inverts forward depth");
    }
    std::vector<float> broken = Buffer496With(*inverse, 44);
    broken[50] = std::numeric_limits<float>::quiet_NaN();
    if (ClassifyCameraBuffer(broken, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("496 rejects NaN window");
    }
    if (ClassifyCameraBuffer(std::vector<float>(124, 0.0f), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("496 rejects singular window");
    }
    return 0;
}

Matrix16 ExpectedJitteredForwardDepth()
{
    Matrix16 expected = ForwardDepthMatrix();
    for (size_t i = 0; i < 4; ++i)
    {
        expected.m[i] += 0.25f * expected.m[12 + i];
        expected.m[4 + i] -= 0.5f * expected.m[12 + i];
    }
    return expected;
}

bool EntryNear496(float actual, float expected)
{
    const float difference = std::fabs(actual - expected);
    return difference <= 1e-3f * std::fabs(expected) || difference <= 1e-4f;
}

Matrix16 WindowAt496(const std::vector<float>& data)
{
    Matrix16 window{};
    for (size_t i = 0; i < 16; ++i)
    {
        window.m[i] = data[44 + i];
    }
    return window;
}

int CheckJitteredInverse496(const std::vector<float>& data)
{
    const std::optional<Matrix16> back = InvertTestMatrix(WindowAt496(data));
    if (!back)
    {
        return Fail("496 jittered window invertible");
    }
    const Matrix16 expected = ExpectedJitteredForwardDepth();
    for (size_t i = 0; i < 16; ++i)
    {
        if (!EntryNear496(back->m[i], expected.m[i]))
        {
            return Fail("496 jitter matches direct");
        }
    }
    return 0;
}

int CheckOutside496Unchanged(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 0; i < after.size(); ++i)
    {
        if (i >= 44 && i < 60)
        {
            continue;
        }
        if (after[i] != before[i])
        {
            return Fail("496 keeps other floats");
        }
    }
    return 0;
}

int TestJitter496()
{
    const std::optional<Matrix16> inverse = InverseForwardDepth();
    if (!inverse)
    {
        return Fail("496 helper inverts forward depth");
    }
    std::vector<float> data = Buffer496With(*inverse, 44);
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::InverseViewProjection496, {0.25f, -0.5f});
    if (CheckJitteredInverse496(data))
    {
        return 1;
    }
    return CheckOutside496Unchanged(before, data);
}

std::vector<float> Buffer4912With(const Matrix16& matrix, size_t offset)
{
    std::vector<float> data = SentinelBuffer(1228);
    StoreRows(data, offset, matrix);
    return data;
}

int TestClassify4912()
{
    if (ClassifyCameraBuffer(Buffer4912With(ForwardDepthMatrix(), 1192), kP00, kP11)
        != CameraBufferKind::ViewProjection4912)
    {
        return Fail("classify 4912 buffer");
    }
    if (ClassifyCameraBuffer(Buffer4912With(ForwardDepthMatrix(), 1188), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("4912 only at float 1192");
    }
    if (ClassifyCameraBuffer(Buffer4912With(MultiplyRows(TestProjection(), TestView()), 1192), kP00, kP11)
        != CameraBufferKind::None)
    {
        return Fail("4912 rejects reversed depth");
    }
    return 0;
}

int TestReject4912()
{
    std::vector<float> broken = Buffer4912With(ForwardDepthMatrix(), 1192);
    broken[1198] = std::numeric_limits<float>::quiet_NaN();
    if (ClassifyCameraBuffer(broken, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("4912 rejects NaN window");
    }
    return 0;
}

int TestJitter4912()
{
    std::vector<float> data = Buffer4912With(ForwardDepthMatrix(), 1192);
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::ViewProjection4912, {0.25f, -0.5f});
    for (size_t i = 0; i < 4; ++i)
    {
        if (!Near(data[1192 + i], before[1192 + i] + 0.25f * before[1204 + i], 1e-5f)
            || !Near(data[1196 + i], before[1196 + i] - 0.5f * before[1204 + i], 1e-5f))
        {
            return Fail("4912 jitters rows 0 and 1");
        }
    }
    for (size_t i = 0; i < data.size(); ++i)
    {
        if ((i < 1192 || i >= 1200) && data[i] != before[i])
        {
            return Fail("4912 keeps other floats");
        }
    }
    return 0;
}

Matrix16 IdentityViewMatrix()
{
    Matrix16 matrix{};
    matrix.m[0] = kP00;
    matrix.m[6] = kP11;
    matrix.m[9] = 1.000083f;
    matrix.m[11] = -0.100008f;
    matrix.m[13] = 1.0f;
    return matrix;
}

std::vector<float> Buffer608Alt(const TestScene& scene)
{
    std::vector<float> data = SentinelBuffer(152);
    StoreRows(data, 40, scene.projection);
    const Matrix16 identityView = IdentityViewMatrix();
    StoreRows(data, 56, identityView);
    StoreRows(data, 72, identityView);
    StoreRows(data, 92, scene.invProjection);
    StoreRows(data, 108, scene.invViewProjection);
    return data;
}

int TestClassify608Alt(const TestScene& scene)
{
    if (ClassifyCameraBuffer(Buffer608Alt(scene), kP00, kP11) != CameraBufferKind::Camera608Alt)
    {
        return Fail("classify 608alt buffer");
    }
    std::vector<float> precedence = Buffer608Alt(scene);
    StoreRows(precedence, 56, scene.viewProjection);
    if (ClassifyCameraBuffer(precedence, kP00, kP11) != CameraBufferKind::Camera608)
    {
        return Fail("608 precedence over alt");
    }
    return 0;
}

int TestReject608Alt(const TestScene& scene)
{
    const std::optional<Matrix16> invIdentity = InvertTestMatrix(IdentityViewMatrix());
    if (!invIdentity)
    {
        return Fail("608alt helper inverts identity view");
    }
    std::vector<float> wrongInverse = Buffer608Alt(scene);
    StoreRows(wrongInverse, 108, *invIdentity);
    if (ClassifyCameraBuffer(wrongInverse, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("608alt rejects identity-view inverse");
    }
    std::vector<float> nanBuffer = Buffer608Alt(scene);
    nanBuffer[110] = std::numeric_limits<float>::quiet_NaN();
    if (ClassifyCameraBuffer(nanBuffer, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("608alt rejects NaN window");
    }
    std::vector<float> flipped = Buffer608Alt(scene);
    flipped[52] = 0.0f;
    flipped[53] = 0.0f;
    flipped[54] = 1.0f;
    flipped[55] = 0.0f;
    if (ClassifyCameraBuffer(flipped, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("608alt rejects flipped P row");
    }
    return 0;
}

Matrix16 JitteredRows608Alt(const Matrix16& matrix)
{
    Matrix16 expected = matrix;
    for (size_t i = 0; i < 4; ++i)
    {
        expected.m[i] += 0.25f * expected.m[12 + i];
        expected.m[4 + i] -= 0.5f * expected.m[12 + i];
    }
    return expected;
}

Matrix16 WindowAt608Alt(const std::vector<float>& data, size_t offset)
{
    Matrix16 window{};
    for (size_t i = 0; i < 16; ++i)
    {
        window.m[i] = data[offset + i];
    }
    return window;
}

int CheckJitteredWindow608Alt(const std::vector<float>& data, size_t offset, const Matrix16& expected)
{
    const std::optional<Matrix16> back = InvertTestMatrix(WindowAt608Alt(data, offset));
    if (!back)
    {
        return Fail("608alt jittered window invertible");
    }
    for (size_t i = 0; i < 16; ++i)
    {
        if (!EntryNear496(back->m[i], expected.m[i]))
        {
            return Fail("608alt jitter matches direct");
        }
    }
    return 0;
}

int CheckDirectP608Alt(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 0; i < 4; ++i)
    {
        if (!Near(after[40 + i], before[40 + i] + 0.25f * before[52 + i], 1e-5f)
            || !Near(after[44 + i], before[44 + i] - 0.5f * before[52 + i], 1e-5f))
        {
            return Fail("608alt jitters P rows 0 and 1");
        }
    }
    return 0;
}

int CheckOutside608AltUnchanged(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 0; i < after.size(); ++i)
    {
        const bool jittered = (i >= 40 && i < 48) || (i >= 92 && i < 124);
        if (!jittered && after[i] != before[i])
        {
            return Fail("608alt keeps other floats");
        }
    }
    return 0;
}

int TestJitter608Alt(const TestScene& scene)
{
    std::vector<float> data = Buffer608Alt(scene);
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::Camera608Alt, {0.25f, -0.5f});
    if (CheckDirectP608Alt(before, data))
    {
        return 1;
    }
    if (CheckJitteredWindow608Alt(data, 108, JitteredRows608Alt(scene.viewProjection)))
    {
        return 1;
    }
    if (CheckJitteredWindow608Alt(data, 92, JitteredRows608Alt(scene.projection)))
    {
        return 1;
    }
    return CheckOutside608AltUnchanged(before, data);
}

int TestInverseOverflow(const TestScene& scene)
{
    std::vector<float> data(64, 1e30f);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanInverseOf(data, references).empty())
    {
        return Fail("inverse rejects overflow");
    }
    return 0;
}

Matrix16 TestAffineLight()
{
    Matrix16 light{};
    light.m[0] = 0.01f;
    light.m[3] = 3.0f;
    light.m[5] = 0.02f;
    light.m[7] = -1.0f;
    light.m[10] = 0.005f;
    light.m[11] = 0.5f;
    light.m[15] = 1.0f;
    return light;
}

int TestAffineHit(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("affine helper inverts VP");
    }
    const Matrix16 combined = MultiplyRows(TestAffineLight(), *inverse);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<AffineScanHit> hits = ScanScreenToAffine(data, references);
    if (hits.size() != 1)
    {
        return Fail("affine scan finds one hit");
    }
    const AffineScanHit& hit = hits[0];
    if (hit.offset != 20 || hit.transposed || hit.reference != 0)
    {
        return Fail("affine hit fields");
    }
    return 0;
}

int TestAffineHitTransposed(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("affine helper inverts VP");
    }
    const Matrix16 combined = MultiplyRows(TestAffineLight(), *inverse);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, Transposed(combined));
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<AffineScanHit> hits = ScanScreenToAffine(data, references);
    if (hits.size() != 1)
    {
        return Fail("affine scan finds transposed hit");
    }
    const AffineScanHit& hit = hits[0];
    if (hit.offset != 20 || !hit.transposed || hit.reference != 0)
    {
        return Fail("affine transposed hit fields");
    }
    return 0;
}

int TestAffineInverseReject(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("affine helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, *inverse);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanScreenToAffine(data, references).empty())
    {
        return Fail("affine rejects exact inverse");
    }
    return 0;
}

int TestAffineSelfReject(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, scene.viewProjection);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanScreenToAffine(data, references).empty())
    {
        return Fail("VP itself is no affine hit");
    }
    return 0;
}

int TestAffineZeroReject(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanScreenToAffine(data, references).empty())
    {
        return Fail("affine rejects zeros");
    }
    return 0;
}

int TestAffineNaN(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestMatrix(scene.viewProjection);
    if (!inverse)
    {
        return Fail("affine helper inverts VP");
    }
    const Matrix16 combined = MultiplyRows(TestAffineLight(), *inverse);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    data[25] = std::numeric_limits<float>::quiet_NaN();
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    for (const AffineScanHit& hit : ScanScreenToAffine(data, references))
    {
        if (hit.offset == 20)
        {
            return Fail("affine skips NaN window");
        }
    }
    return 0;
}

int TestAffineRandomReject(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    for (size_t i = 0; i < 16; ++i)
    {
        data[20 + i] = static_cast<float>(1 + i);
    }
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanScreenToAffine(data, references).empty())
    {
        return Fail("affine rejects random window");
    }
    return 0;
}

int TestAffineSparseReject(const TestScene& scene)
{
    Matrix16 sparse{};
    sparse.m[3] = 1.0f;
    sparse.m[4] = 1.0f;
    sparse.m[9] = 1.0f;
    sparse.m[14] = 1.0f;
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, sparse);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanScreenToAffine(data, references).empty())
    {
        return Fail("affine rejects sparse window");
    }
    return 0;
}

Matrix16 TestScreenScale()
{
    Matrix16 scale{};
    scale.m[0] = 0.5f;
    scale.m[3] = 0.5f;
    scale.m[5] = -0.5f;
    scale.m[7] = 0.5f;
    scale.m[10] = 1.0f;
    scale.m[15] = 1.0f;
    return scale;
}

Matrix16 TestPixelScale()
{
    Matrix16 scale{};
    scale.m[0] = 880.0f;
    scale.m[5] = 495.0f;
    scale.m[10] = 1.0f;
    scale.m[15] = 1.0f;
    return scale;
}

bool HasForwardAffineHit(
    const std::vector<AffineScanHit>& hits, size_t offset, bool transposed, size_t reference)
{
    for (const AffineScanHit& hit : hits)
    {
        if (hit.offset == offset && hit.transposed == transposed && hit.reference == reference)
        {
            return true;
        }
    }
    return false;
}

int TestForwardAffineHit(const TestScene& scene)
{
    const Matrix16 combined = MultiplyRows(TestScreenScale(), scene.viewProjection);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<AffineScanHit> hits = ScanForwardAffine(data, references);
    if (hits.size() != 1)
    {
        return Fail("forward affine finds one hit");
    }
    const AffineScanHit& hit = hits[0];
    if (hit.offset != 20 || hit.transposed || hit.reference != 0)
    {
        return Fail("forward affine hit fields");
    }
    return 0;
}

int TestForwardAffineHitTransposed(const TestScene& scene)
{
    const Matrix16 combined = MultiplyRows(TestScreenScale(), scene.viewProjection);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, Transposed(combined));
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<AffineScanHit> hits = ScanForwardAffine(data, references);
    if (hits.size() != 1)
    {
        return Fail("forward affine finds transposed hit");
    }
    const AffineScanHit& hit = hits[0];
    if (hit.offset != 20 || !hit.transposed || hit.reference != 0)
    {
        return Fail("forward affine transposed hit fields");
    }
    return 0;
}

int TestForwardAffineProjection(const TestScene& scene)
{
    const Matrix16 combined = MultiplyRows(TestScreenScale(), scene.projection);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.projection)};
    const std::vector<AffineScanHit> hits = ScanForwardAffine(data, references);
    if (!HasForwardAffineHit(hits, 20, false, 0))
    {
        return Fail("forward affine finds S*P hit");
    }
    for (const AffineScanHit& hit : hits)
    {
        if (hit.offset != 20)
        {
            return Fail("forward affine S*P only at matrix");
        }
    }
    return 0;
}

int TestForwardAffinePixelScaled(const TestScene& scene)
{
    const Matrix16 combined
        = MultiplyRows(TestPixelScale(), MultiplyRows(TestScreenScale(), scene.viewProjection));
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    const std::vector<AffineScanHit> hits = ScanForwardAffine(data, references);
    if (hits.size() != 1)
    {
        return Fail("forward affine finds pixel-scaled hit");
    }
    const AffineScanHit& hit = hits[0];
    if (hit.offset != 20 || hit.transposed || hit.reference != 0)
    {
        return Fail("forward affine pixel-scaled hit fields");
    }
    return 0;
}

int TestForwardAffineSelfReject(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, scene.viewProjection);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanForwardAffine(data, references).empty())
    {
        return Fail("VP itself is no forward affine hit");
    }
    return 0;
}

int TestForwardAffinePermutationReject(const TestScene& scene)
{
    Matrix16 permutation{};
    permutation.m[0] = 1.0f;
    permutation.m[6] = 1.0f;
    permutation.m[9] = 1.0f;
    permutation.m[15] = 1.0f;
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, permutation);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanForwardAffine(data, references).empty())
    {
        return Fail("forward affine rejects permutation");
    }
    return 0;
}

int TestForwardAffineZeroReject(const TestScene& scene)
{
    std::vector<float> data(64, 0.0f);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanForwardAffine(data, references).empty())
    {
        return Fail("forward affine rejects zeros");
    }
    return 0;
}

int TestForwardAffineNaN(const TestScene& scene)
{
    const Matrix16 combined = MultiplyRows(TestScreenScale(), scene.viewProjection);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    data[25] = std::numeric_limits<float>::quiet_NaN();
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    for (const AffineScanHit& hit : ScanForwardAffine(data, references))
    {
        if (hit.offset == 20)
        {
            return Fail("forward affine skips NaN window");
        }
    }
    return 0;
}

using AugmentedDouble = std::array<std::array<double, 8>, 4>;

void AugmentDoubleMatrix(AugmentedDouble& augmented, const Matrix16& matrix)
{
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            augmented[row][column] = static_cast<double>(matrix.m[row * 4 + column]);
            augmented[row][4 + column] = (row == column) ? 1.0 : 0.0;
        }
    }
}

size_t DoublePivotRow(const AugmentedDouble& augmented, size_t column)
{
    size_t pivot = column;
    for (size_t row = column + 1; row < 4; ++row)
    {
        if (std::fabs(augmented[row][column]) > std::fabs(augmented[pivot][column]))
        {
            pivot = row;
        }
    }
    return pivot;
}

void SwapDoubleRows(AugmentedDouble& augmented, size_t a, size_t b)
{
    for (size_t k = 0; k < 8; ++k)
    {
        const double temp = augmented[a][k];
        augmented[a][k] = augmented[b][k];
        augmented[b][k] = temp;
    }
}

void NormalizeDoublePivot(AugmentedDouble& augmented, size_t column)
{
    const double divisor = augmented[column][column];
    for (size_t k = 0; k < 8; ++k)
    {
        augmented[column][k] /= divisor;
    }
}

void EliminateDoubleColumn(AugmentedDouble& augmented, size_t column)
{
    for (size_t row = 0; row < 4; ++row)
    {
        if (row == column)
        {
            continue;
        }
        const double factor = augmented[row][column];
        for (size_t k = 0; k < 8; ++k)
        {
            augmented[row][k] -= factor * augmented[column][k];
        }
    }
}

bool StepDoubleColumn(AugmentedDouble& augmented, size_t column)
{
    const size_t pivot = DoublePivotRow(augmented, column);
    if (std::fabs(augmented[pivot][column]) <= 1e-12)
    {
        return false;
    }
    SwapDoubleRows(augmented, column, pivot);
    NormalizeDoublePivot(augmented, column);
    EliminateDoubleColumn(augmented, column);
    return true;
}

std::optional<Matrix16> InvertTestDouble(const Matrix16& matrix)
{
    AugmentedDouble augmented{};
    AugmentDoubleMatrix(augmented, matrix);
    for (size_t column = 0; column < 4; ++column)
    {
        if (!StepDoubleColumn(augmented, column))
        {
            return std::nullopt;
        }
    }
    Matrix16 result{};
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            result.m[row * 4 + column] = static_cast<float>(augmented[row][4 + column]);
        }
    }
    return result;
}

int TestForwardAffineInverseReject(const TestScene& scene)
{
    const std::optional<Matrix16> inverse = InvertTestDouble(scene.viewProjection);
    if (!inverse)
    {
        return Fail("forward affine helper inverts VP");
    }
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, *inverse);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(scene.viewProjection)};
    if (!ScanForwardAffine(data, references).empty())
    {
        return Fail("inverse(VP) is no forward affine hit");
    }
    return 0;
}

int TestForwardAffineSingularReference(const TestScene& scene)
{
    const Matrix16 combined = MultiplyRows(TestScreenScale(), scene.viewProjection);
    std::vector<float> data(64, 0.0f);
    StoreRows(data, 20, combined);
    std::array<std::array<float, 16>, 1> references{};
    if (!ScanForwardAffine(data, references).empty())
    {
        return Fail("forward affine skips singular reference");
    }
    return 0;
}

float CornerRayForward()
{
    return TestProjection().m[14] > 0.0f ? 1.0f : -1.0f;
}

void StoreCornerRay(std::vector<float>& data, size_t offset, float x, float y, float z)
{
    data[offset] = x;
    data[offset + 1] = y;
    data[offset + 2] = z;
    data[offset + 3] = 0.0f;
}

std::vector<float> CornerRayBuffer(float scale)
{
    std::vector<float> data(32, 0.0f);
    StoreCornerRay(data, 8, -scale / kP00, -scale / kP11, CornerRayForward() * scale);
    StoreCornerRay(data, 12, scale / kP00, -scale / kP11, CornerRayForward() * scale);
    StoreCornerRay(data, 16, -scale / kP00, scale / kP11, CornerRayForward() * scale);
    StoreCornerRay(data, 20, scale / kP00, scale / kP11, CornerRayForward() * scale);
    return data;
}

int CheckCornerRayHit(const CornerRayHit& hit, size_t offset, float signX, float signY)
{
    if (hit.offset != offset || hit.reference != 0 || !Near(hit.ndcX, signX, 1e-3f)
        || !Near(hit.ndcY, signY, 1e-3f))
    {
        return Fail("corner ray hit fields");
    }
    return 0;
}

int TestCornerRayHits()
{
    const std::vector<float> data = CornerRayBuffer(1.0f);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(TestProjection())};
    const std::vector<CornerRayHit> hits = ScanCornerRays(data, references);
    if (hits.size() != 4)
    {
        return Fail("corner ray finds four hits");
    }
    if (CheckCornerRayHit(hits[0], 8, -1.0f, -1.0f) || CheckCornerRayHit(hits[1], 12, 1.0f, -1.0f)
        || CheckCornerRayHit(hits[2], 16, -1.0f, 1.0f) || CheckCornerRayHit(hits[3], 20, 1.0f, 1.0f))
    {
        return 1;
    }
    return 0;
}

std::vector<CornerRayHit> CornerRayProbe(float x, float y, float z)
{
    std::vector<float> data(8, 0.0f);
    StoreCornerRay(data, 4, x, y, z);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(TestProjection())};
    return ScanCornerRays(data, references);
}

int TestCornerRayReject()
{
    if (!CornerRayProbe(0.0f, 0.0f, CornerRayForward()).empty())
    {
        return Fail("corner ray rejects centre");
    }
    if (!CornerRayProbe(0.0f, 0.0f, 0.0f).empty())
    {
        return Fail("corner ray rejects zero");
    }
    if (!CornerRayProbe(std::numeric_limits<float>::quiet_NaN(), 0.0f, CornerRayForward()).empty())
    {
        return Fail("corner ray rejects NaN");
    }
    return 0;
}

int TestCornerRayScaled()
{
    const std::vector<float> data = CornerRayBuffer(37.0f);
    std::array<std::array<float, 16>, 1> references{ToFloatArray(TestProjection())};
    if (ScanCornerRays(data, references).size() != 4)
    {
        return Fail("corner ray ignores length");
    }
    return 0;
}

Matrix16 PixelScreenScale128()
{
    Matrix16 scale{};
    scale.m[0] = 880.0f;
    scale.m[3] = 880.0f;
    scale.m[5] = 495.0f;
    scale.m[7] = 495.0f;
    scale.m[10] = -1.0f;
    scale.m[11] = 2.0f;
    scale.m[15] = 1.0f;
    return scale;
}

Matrix16 UvScreenScale128()
{
    Matrix16 scale{};
    scale.m[0] = 0.5f;
    scale.m[3] = 0.5f;
    scale.m[5] = 0.5f;
    scale.m[7] = 0.5f;
    scale.m[10] = 1.0f;
    scale.m[15] = 1.0f;
    return scale;
}

Matrix16 PixelScreenScaleYFlipped128()
{
    Matrix16 scale{};
    scale.m[0] = 880.0f;
    scale.m[3] = 880.0f;
    scale.m[5] = -495.0f;
    scale.m[7] = 495.0f;
    scale.m[10] = -1.0f;
    scale.m[11] = 2.0f;
    scale.m[15] = 1.0f;
    return scale;
}

std::vector<float> Buffer128With(const Matrix16& matrix, size_t offset)
{
    std::vector<float> data = SentinelBuffer(32);
    StoreRows(data, offset, matrix);
    return data;
}

Matrix16 JitteredVp128()
{
    Matrix16 jittered = MultiplyRows(TestProjection(), TestView());
    for (size_t i = 0; i < 4; ++i)
    {
        jittered.m[i] += 0.25f * jittered.m[12 + i];
        jittered.m[4 + i] -= 0.5f * jittered.m[12 + i];
    }
    return jittered;
}

bool EntryNear128(float actual, float expected)
{
    const float difference = std::fabs(actual - expected);
    return difference <= 1e-4f * std::fabs(expected) || difference <= 1e-3f;
}

int CheckJittered128(const std::vector<float>& data, const Matrix16& scale)
{
    const Matrix16 expected = MultiplyRows(scale, JitteredVp128());
    for (size_t i = 0; i < 16; ++i)
    {
        if (!EntryNear128(data[i], expected.m[i]))
        {
            return Fail("128 jitter matches S*Jvp");
        }
    }
    return 0;
}

int CheckTail128Unchanged(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 16; i < after.size(); ++i)
    {
        if (after[i] != before[i])
        {
            return Fail("128 keeps tail floats");
        }
    }
    return 0;
}

int TestClassify128Scale(const Matrix16& scale, const char* message)
{
    const Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    const std::vector<float> data = Buffer128With(MultiplyRows(scale, viewProjection), 0);
    if (ClassifyCameraBuffer(data, kP00, kP11) != CameraBufferKind::ScreenViewProjection128)
    {
        return Fail(message);
    }
    return 0;
}

int TestClassify128()
{
    if (TestClassify128Scale(PixelScreenScale128(), "classify 128 pixel buffer"))
    {
        return 1;
    }
    if (TestClassify128Scale(UvScreenScale128(), "classify 128 uv buffer"))
    {
        return 1;
    }
    return TestClassify128Scale(PixelScreenScaleYFlipped128(), "classify 128 y-flipped buffer");
}

int TestReject128PlainVp()
{
    const Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    if (ClassifyCameraBuffer(Buffer128With(viewProjection, 0), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("128 rejects plain VP");
    }
    return 0;
}

int TestReject128NaN()
{
    const Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    std::vector<float> data = Buffer128With(MultiplyRows(PixelScreenScale128(), viewProjection), 0);
    data[5] = std::numeric_limits<float>::quiet_NaN();
    if (ClassifyCameraBuffer(data, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("128 rejects NaN window");
    }
    return 0;
}

int TestReject128Offset()
{
    const Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    const Matrix16 scaled = MultiplyRows(PixelScreenScale128(), viewProjection);
    if (ClassifyCameraBuffer(Buffer128With(scaled, 4), kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("128 only at float 0");
    }
    return 0;
}

int TestReject128In208()
{
    const Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    std::vector<float> data = SentinelBuffer(52);
    StoreRows(data, 0, MultiplyRows(PixelScreenScale128(), viewProjection));
    if (ClassifyCameraBuffer(data, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("208 rules ignore S*VP");
    }
    return 0;
}

int TestReject128()
{
    if (TestReject128PlainVp())
    {
        return 1;
    }
    if (TestReject128NaN())
    {
        return 1;
    }
    if (TestReject128Offset())
    {
        return 1;
    }
    return TestReject128In208();
}

int TestJitter128Scale(const Matrix16& scale)
{
    const Matrix16 viewProjection = MultiplyRows(TestProjection(), TestView());
    std::vector<float> data = Buffer128With(MultiplyRows(scale, viewProjection), 0);
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::ScreenViewProjection128, {0.25f, -0.5f});
    if (CheckJittered128(data, scale))
    {
        return 1;
    }
    return CheckTail128Unchanged(before, data);
}

int TestJitter128()
{
    if (TestJitter128Scale(PixelScreenScale128()))
    {
        return 1;
    }
    if (TestJitter128Scale(UvScreenScale128()))
    {
        return 1;
    }
    return TestJitter128Scale(PixelScreenScaleYFlipped128());
}

std::vector<float> Tan112Buffer()
{
    std::vector<float> data = SentinelBuffer(28);
    data[0] = 0.026777f;
    data[1] = 0.026777f;
    data[2] = -1.0f / kP00;
    data[3] = -1.0f / kP11;
    data[4] = 1.0f / kP00;
    data[5] = 1.0f / kP11;
    data[6] = 4500.0f;
    data[7] = 0.0f;
    return data;
}

std::vector<float> Tile7008Buffer()
{
    std::vector<float> data = SentinelBuffer(1752);
    data[4] = -1.0f / kP00;
    data[5] = -1.0f / kP11;
    data[6] = 0.013389f;
    data[7] = 0.013389f;
    data[8] = 0.018182f;
    data[9] = -0.032323f;
    data[10] = -0.999716f;
    data[11] = 1.000505f;
    return data;
}

std::vector<float> Tile5200Buffer()
{
    std::vector<float> data = SentinelBuffer(1300);
    data[1280] = -1.0f / kP00;
    data[1281] = -1.0f / kP11;
    data[1282] = 0.013389f;
    data[1283] = 0.013389f;
    data[1284] = -1.0f / kP00;
    data[1285] = -1.0f / kP11;
    data[1286] = 0.000837f;
    data[1287] = 0.000837f;
    data[1292] = 0.018182f;
    data[1293] = -0.032323f;
    data[1294] = -0.999716f;
    data[1295] = 1.000505f;
    return data;
}

int TestClassify112()
{
    if (ClassifyCameraBuffer(Tan112Buffer(), kP00, kP11) != CameraBufferKind::TanFrustum112)
    {
        return Fail("classify 112 buffer");
    }
    return 0;
}

int TestReject112Size()
{
    std::vector<float> wide = SentinelBuffer(32);
    const std::vector<float> narrow = Tan112Buffer();
    for (size_t i = 0; i < 8; ++i)
    {
        wide[i] = narrow[i];
    }
    if (ClassifyCameraBuffer(wide, kP00, kP11) == CameraBufferKind::TanFrustum112)
    {
        return Fail("112 values in 128 size are no tan frustum");
    }
    return 0;
}

int TestReject112()
{
    std::vector<float> max = Tan112Buffer();
    max[4] = 0.9f / kP00;
    if (ClassifyCameraBuffer(max, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("112 rejects wrong max");
    }
    std::vector<float> nan = Tan112Buffer();
    nan[3] = std::numeric_limits<float>::quiet_NaN();
    if (ClassifyCameraBuffer(nan, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("112 rejects NaN start");
    }
    return TestReject112Size();
}

int TestClassify7008()
{
    if (ClassifyCameraBuffer(Tile7008Buffer(), kP00, kP11) != CameraBufferKind::TileLighting7008)
    {
        return Fail("classify 7008 buffer");
    }
    return 0;
}

int TestReject7008()
{
    std::vector<float> data = Tile7008Buffer();
    data[7] = 0.02f;
    if (ClassifyCameraBuffer(data, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("7008 rejects split step");
    }
    return 0;
}

int TestClassify5200()
{
    if (ClassifyCameraBuffer(Tile5200Buffer(), kP00, kP11) != CameraBufferKind::TileLighting5200)
    {
        return Fail("classify 5200 buffer");
    }
    return 0;
}

int TestReject5200()
{
    std::vector<float> data = SentinelBuffer(1300);
    data[1280] = -1.0f / kP00;
    data[1281] = -1.0f / kP11;
    data[1282] = 0.013389f;
    data[1283] = 0.013389f;
    if (ClassifyCameraBuffer(data, kP00, kP11) != CameraBufferKind::None)
    {
        return Fail("5200 needs both pairs");
    }
    return 0;
}

int CheckJittered112(const std::vector<float>& data)
{
    if (!Near(data[2], -1.0f / kP00 - 0.25f / kP00, 1e-6f)
        || !Near(data[3], -1.0f / kP11 - 0.5f / kP11, 1e-6f)
        || !Near(data[4], 1.0f / kP00 - 0.25f / kP00, 1e-6f)
        || !Near(data[5], 1.0f / kP11 - 0.5f / kP11, 1e-6f))
    {
        return Fail("112 jitters tan edges");
    }
    return 0;
}

int CheckOutside112Unchanged(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 0; i < after.size(); ++i)
    {
        if (i >= 2 && i < 6)
        {
            continue;
        }
        if (after[i] != before[i])
        {
            return Fail("112 keeps other floats");
        }
    }
    return 0;
}

int TestJitter112()
{
    std::vector<float> data = Tan112Buffer();
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::TanFrustum112, {0.25f, -0.5f});
    if (CheckJittered112(data))
    {
        return 1;
    }
    return CheckOutside112Unchanged(before, data);
}

int CheckJittered7008(const std::vector<float>& data)
{
    if (!Near(data[4], -1.25f / kP00, 1e-6f) || !Near(data[5], -1.5f / kP11, 1e-6f))
    {
        return Fail("7008 jitters tan start");
    }
    return 0;
}

int CheckOutside7008Unchanged(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 0; i < after.size(); ++i)
    {
        if (i == 4 || i == 5)
        {
            continue;
        }
        if (after[i] != before[i])
        {
            return Fail("7008 keeps other floats");
        }
    }
    return 0;
}

int TestJitter7008()
{
    std::vector<float> data = Tile7008Buffer();
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::TileLighting7008, {0.25f, -0.5f});
    if (CheckJittered7008(data))
    {
        return 1;
    }
    return CheckOutside7008Unchanged(before, data);
}

int CheckJittered5200(const std::vector<float>& data)
{
    if (!Near(data[1280], -1.25f / kP00, 1e-6f) || !Near(data[1281], -1.5f / kP11, 1e-6f)
        || !Near(data[1284], -1.25f / kP00, 1e-6f) || !Near(data[1285], -1.5f / kP11, 1e-6f))
    {
        return Fail("5200 jitters tan starts");
    }
    return 0;
}

bool IsJittered5200(size_t i)
{
    return i == 1280 || i == 1281 || i == 1284 || i == 1285;
}

int CheckOutside5200Unchanged(const std::vector<float>& before, const std::vector<float>& after)
{
    for (size_t i = 0; i < after.size(); ++i)
    {
        if (IsJittered5200(i))
        {
            continue;
        }
        if (after[i] != before[i])
        {
            return Fail("5200 keeps other floats");
        }
    }
    return 0;
}

int TestJitter5200()
{
    std::vector<float> data = Tile5200Buffer();
    const std::vector<float> before = data;
    ApplyClipJitter(data, CameraBufferKind::TileLighting5200, {0.25f, -0.5f});
    if (CheckJittered5200(data))
    {
        return 1;
    }
    return CheckOutside5200Unchanged(before, data);
}

int TestMask608Full(const TestScene& scene)
{
    std::vector<float> masked = scene.buffer608;
    std::vector<float> clipped = scene.buffer608;
    ApplyCamera608Jitter(masked, {0.25f, -0.5f}, 0x1F);
    ApplyClipJitter(clipped, CameraBufferKind::Camera608, {0.25f, -0.5f});
    if (masked != clipped)
    {
        return Fail("608 mask 1F matches clip");
    }
    return 0;
}

int TestMask608View(const TestScene& scene)
{
    std::vector<float> full = scene.buffer608;
    ApplyCamera608Jitter(full, {0.25f, -0.5f}, 0x1F);
    std::vector<float> data = scene.buffer608;
    ApplyCamera608Jitter(data, {0.25f, -0.5f}, 0x02);
    for (size_t i = 0; i < data.size(); ++i)
    {
        const bool inRange = i >= 56 && i < 72;
        if (inRange && data[i] != full[i])
        {
            return Fail("608 mask 02 matches full");
        }
        if (!inRange && data[i] != scene.buffer608[i])
        {
            return Fail("608 mask 02 keeps others");
        }
    }
    if (data == scene.buffer608)
    {
        return Fail("608 mask 02 changes range");
    }
    return 0;
}

int TestMask608InvVp(const TestScene& scene)
{
    std::vector<float> full = scene.buffer608;
    ApplyCamera608Jitter(full, {0.25f, -0.5f}, 0x1F);
    std::vector<float> data = scene.buffer608;
    ApplyCamera608Jitter(data, {0.25f, -0.5f}, 0x10);
    for (size_t i = 0; i < data.size(); ++i)
    {
        const bool inRange = i >= 108 && i < 124;
        if (inRange && data[i] != full[i])
        {
            return Fail("608 mask 10 matches full");
        }
        if (!inRange && data[i] != scene.buffer608[i])
        {
            return Fail("608 mask 10 keeps others");
        }
    }
    if (data == scene.buffer608)
    {
        return Fail("608 mask 10 changes range");
    }
    return 0;
}

int TestMask608Empty(const TestScene& scene)
{
    std::vector<float> data = scene.buffer608;
    ApplyCamera608Jitter(data, {0.25f, -0.5f}, 0x00);
    if (data != scene.buffer608)
    {
        return Fail("608 mask 00 unchanged");
    }
    return 0;
}
}

int main()
{
    const std::optional<TestScene> scene = MakeScene();
    if (!scene)
    {
        return Fail("test scene invertible");
    }
    if (TestClassify(*scene) || TestReject(*scene) || TestClassify272() || TestReject272() || TestJitter208(*scene)
        || TestJitter608(*scene) || TestJitter272() || TestPixel() || TestScanRows(*scene) || TestScanTransposed(*scene)
        || TestScanDepthRow(*scene) || TestScanReject() || TestScanNaN(*scene) || TestInverseHit(*scene)
        || TestInverseHitTransposed(*scene) || TestInverseScaled(*scene) || TestInverseSelfReject(*scene)
        || TestInverseReferenceSelect(*scene) || TestInverseNaN(*scene) || TestInverseEmptyReferences(*scene)
        || TestClassify496() || TestReject496() || TestJitter496() || TestClassify4912() || TestReject4912()
        || TestJitter4912() || TestClassify608Alt(*scene) || TestReject608Alt(*scene) || TestJitter608Alt(*scene)
        || TestInverseOverflow(*scene) || TestAffineHit(*scene) || TestAffineHitTransposed(*scene)
        || TestAffineInverseReject(*scene) || TestAffineSelfReject(*scene) || TestAffineZeroReject(*scene)
        || TestAffineNaN(*scene) || TestAffineRandomReject(*scene) || TestAffineSparseReject(*scene)
        || TestForwardAffineHit(*scene) || TestForwardAffineHitTransposed(*scene) || TestForwardAffineProjection(*scene)
        || TestForwardAffinePixelScaled(*scene) || TestForwardAffineSelfReject(*scene)
        || TestForwardAffinePermutationReject(*scene) || TestForwardAffineZeroReject(*scene)
        || TestForwardAffineNaN(*scene) || TestForwardAffineInverseReject(*scene)
        || TestForwardAffineSingularReference(*scene) || TestCornerRayHits() || TestCornerRayReject()
        || TestCornerRayScaled() || TestClassify128() || TestReject128() || TestJitter128()
        || TestClassify112() || TestReject112() || TestJitter112() || TestClassify7008() || TestReject7008()
        || TestJitter7008() || TestClassify5200() || TestReject5200() || TestJitter5200()
        || TestMask608Full(*scene) || TestMask608View(*scene) || TestMask608InvVp(*scene)
        || TestMask608Empty(*scene))
    {
        return 1;
    }
    std::printf("OK CameraConstantsTests\n");
    return 0;
}
