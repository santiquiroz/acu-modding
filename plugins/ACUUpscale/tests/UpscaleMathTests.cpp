#include "../src/UpscaleMath.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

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
}

int main()
{
    if (TestParse() || TestHalton() || TestNeedsComposite() || TestMatrices())
    {
        return 1;
    }
    std::printf("OK UpscaleMathTests\n");
    return 0;
}
