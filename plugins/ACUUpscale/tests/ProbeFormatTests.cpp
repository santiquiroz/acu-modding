#include "../src/ProbeFormat.h"

#include <algorithm>
#include <cstdio>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

bool IsMatch(const std::optional<MatrixMatch>& match, size_t offset, bool transposed)
{
    return match && match->floatOffset == offset && match->transposed == transposed;
}
}

int main()
{
    Matrix16 target{};
    for (size_t i = 0; i < 16; ++i)
    {
        target.m[i] = static_cast<float>(i + 1);
    }

    if (!IsMatch(FindMatrix(target.m, target, 0.001f), 0, false))
    {
        return Fail("matrix at offset zero");
    }

    std::array<float, 53> offsetData{};
    std::copy(std::begin(target.m), std::end(target.m), offsetData.begin() + 37);
    if (!IsMatch(FindMatrix(offsetData, target, 0.001f), 37, false))
    {
        return Fail("matrix at offset 37");
    }

    Matrix16 transposed{};
    for (size_t row = 0; row < 4; ++row)
    {
        for (size_t column = 0; column < 4; ++column)
        {
            transposed.m[row * 4 + column] = target.m[column * 4 + row];
        }
    }
    if (!IsMatch(FindMatrix(transposed.m, target, 0.001f), 0, true))
    {
        return Fail("transposed matrix");
    }

    Matrix16 outsideTolerance = target;
    outsideTolerance.m[0] += 0.01f;
    if (FindMatrix(outsideTolerance.m, target, 0.001f))
    {
        return Fail("matrix outside tolerance");
    }

    const std::array<float, 15> shortData{};
    if (FindMatrix(shortData, target, 0.001f))
    {
        return Fail("short matrix buffer");
    }

    PassKey base{};
    base.rtIds.fill(-1);
    base.dsvId = -1;
    base.viewport = {0.0f, 0.0f, 1920.0f, 1080.0f};
    base.contextId = 123;
    PassKey changedViewport = base;
    changedViewport.viewport.width = 1280.0f;
    if (SamePass(base, changedViewport))
    {
        return Fail("SamePass distinguishes viewport");
    }
    PassKey changedContext = base;
    changedContext.contextId = 456;
    if (SamePass(base, changedContext))
    {
        return Fail("SamePass distinguishes context");
    }

    PassRecord pass{};
    pass.index = 4;
    pass.key = base;
    pass.key.rtIds[0] = 7;
    pass.draws = 2;
    pass.dispatches = 3;
    pass.psSrvIdsAtFirstDraw = {8};
    pass.psShaderId = 9;
    const std::map<int, TextureInfo> resources{
        {7, {1920, 1080, 28, 1, 1, 0}},
        {8, {1024, 1024, 28, 1, 1, 0}},
    };
    if (FormatPassRow(pass, resources) != "4,123,7:1920x1080:28,,0:0:1920:1080,2,3,9,8:1024x1024:28")
    {
        return Fail("FormatPassRow exact CSV row");
    }

    std::printf("OK ProbeFormatTests\n");
    return 0;
}