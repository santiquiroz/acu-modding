#include "../src/CameraPatterns.h"

#include <cmath>
#include <cstdio>
#include <optional>
#include <vector>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

float At(const Matrix16& matrix, int row, int column)
{
    return matrix.m[column * 4 + row];
}

Matrix16 TestMultiply(const Matrix16& a, const Matrix16& b)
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

bool IsIdentity(const Matrix16& matrix)
{
    for (int i = 0; i < 16; ++i)
    {
        const float expected = (i % 5 == 0) ? 1.0f : 0.0f;
        if (std::fabs(matrix.m[i] - expected) > 1e-3f)
        {
            return false;
        }
    }
    return true;
}

std::optional<CameraSet> TestCamera()
{
    Matrix16 projection{};
    projection.m[0] = 1.357995f;
    projection.m[5] = 2.414214f;
    projection.m[10] = -1.000022f;
    projection.m[11] = -1.0f;
    projection.m[14] = -0.1000022f;
    constexpr float kEyeX = -363.0f;
    constexpr float kEyeY = 212.0f;
    constexpr float kEyeZ = 465.0f;
    const float cosine = std::cos(0.7f);
    const float sine = std::sin(0.7f);
    const Matrix16 view{{cosine, 0.0f, -sine, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, sine, 0.0f, cosine, 0.0f, kEyeX, kEyeY, kEyeZ, 1.0f}};
    Matrix16 invProjection{};
    invProjection.m[0] = 1.0f / projection.m[0];
    invProjection.m[5] = 1.0f / projection.m[5];
    const float determinant = -projection.m[14] * projection.m[11];
    invProjection.m[11] = -projection.m[11] / determinant;
    invProjection.m[14] = -projection.m[14] / determinant;
    invProjection.m[15] = projection.m[10] / determinant;
    Matrix16 invView{};
    invView.m[0] = cosine;
    invView.m[2] = sine;
    invView.m[5] = 1.0f;
    invView.m[8] = -sine;
    invView.m[10] = cosine;
    invView.m[12] = -(cosine * kEyeX - sine * kEyeZ);
    invView.m[13] = -kEyeY;
    invView.m[14] = -(sine * kEyeX + cosine * kEyeZ);
    invView.m[15] = 1.0f;
    if (!IsIdentity(TestMultiply(invProjection, projection)) || !IsIdentity(TestMultiply(invView, view)))
    {
        return std::nullopt;
    }
    const Matrix16 viewProjection = TestMultiply(projection, view);
    return CameraSet{viewProjection, projection, invProjection, TestMultiply(invView, invProjection)};
}

std::vector<float> GarbageBuffer(size_t floats)
{
    std::vector<float> data(floats);
    for (size_t i = 0; i < floats; ++i)
    {
        data[i] = 1000.0f + static_cast<float>(i);
    }
    return data;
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

bool IsSingleHit(const std::vector<PatternHit>& hits, const char* pattern, size_t offset, bool transposed)
{
    return hits.size() == 1 && hits[0].pattern == pattern && hits[0].floatOffset == offset && hits[0].transposed == transposed;
}

int TestFullMatrix(const CameraSet& camera)
{
    std::vector<float> data = GarbageBuffer(64);
    for (size_t i = 0; i < 16; ++i)
    {
        data[5 + i] = camera.viewProjection.m[i];
    }
    if (!IsSingleHit(FindCameraPatterns(data, camera, 1e-3f), "viewProjection", 5, false))
    {
        return Fail("full viewProjection at offset 5");
    }
    return 0;
}

int TestTransposedMatrix(const CameraSet& camera)
{
    std::vector<float> data = GarbageBuffer(64);
    const Matrix16 stored = Transposed(camera.viewProjection);
    for (size_t i = 0; i < 16; ++i)
    {
        data[5 + i] = stored.m[i];
    }
    if (!IsSingleHit(FindCameraPatterns(data, camera, 1e-3f), "viewProjection", 5, true))
    {
        return Fail("transposed viewProjection at offset 5");
    }
    return 0;
}

int TestCameraRelative(const CameraSet& camera)
{
    Matrix16 relative = camera.viewProjection;
    relative.m[12] = 0.0f;
    relative.m[13] = 0.0f;
    relative.m[14] = 0.0f;
    relative.m[15] = 1.0f;
    std::vector<float> direct = GarbageBuffer(64);
    for (size_t i = 0; i < 16; ++i)
    {
        direct[5 + i] = relative.m[i];
    }
    if (!IsSingleHit(FindCameraPatterns(direct, camera, 1e-3f), "viewProjectionLinear", 5, false))
    {
        return Fail("camera-relative viewProjection matches linear only");
    }
    std::vector<float> transposed = GarbageBuffer(64);
    const Matrix16 stored = Transposed(relative);
    for (size_t i = 0; i < 16; ++i)
    {
        transposed[5 + i] = stored.m[i];
    }
    if (!IsSingleHit(FindCameraPatterns(transposed, camera, 1e-3f), "viewProjectionLinear", 5, true))
    {
        return Fail("transposed camera-relative viewProjection matches linear only");
    }
    return 0;
}

int TestScales(const CameraSet& camera)
{
    const float p00 = camera.projection.m[0];
    const float p11 = camera.projection.m[5];
    const std::vector<float> scales{0.25f, p00, p11, -7.5f};
    if (!IsSingleHit(FindCameraPatterns(scales, camera, 1e-3f), "projectionScale", 1, false))
    {
        return Fail("projectionScale at offset 1");
    }
    const std::vector<float> inverse{1.0f / p00, 1.0f / p11};
    if (!IsSingleHit(FindCameraPatterns(inverse, camera, 1e-3f), "inverseProjectionScale", 0, false))
    {
        return Fail("inverseProjectionScale at offset 0");
    }
    return 0;
}

int TestEmpty(const CameraSet& camera)
{
    const std::vector<float> zeros(64, 0.0f);
    if (!FindCameraPatterns(zeros, camera, 1e-3f).empty())
    {
        return Fail("zero buffer has no hits");
    }
    const std::vector<float> shortBuffer{0.0f, camera.projection.m[0], camera.projection.m[5], 0.0f, 0.0f};
    if (!IsSingleHit(FindCameraPatterns(shortBuffer, camera, 1e-3f), "projectionScale", 1, false))
    {
        return Fail("short buffer matches projectionScale only");
    }
    return 0;
}
}

int main()
{
    const auto camera = TestCamera();
    if (!camera)
    {
        return Fail("test camera invertible");
    }
    if (TestFullMatrix(*camera) || TestTransposedMatrix(*camera) || TestCameraRelative(*camera) || TestScales(*camera)
        || TestEmpty(*camera))
    {
        return 1;
    }
    std::printf("OK CameraPatternsTests\n");
    return 0;
}
