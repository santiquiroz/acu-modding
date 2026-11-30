#include "../src/D3D11VtableIndices.h"

#include <cstdio>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}
}

int main()
{
    using namespace D3D11VtableIndices;
    if (DrawIndexed != 12) return Fail("DrawIndexed");
    if (Draw != 13) return Fail("Draw");
    if (Map != 14) return Fail("Map");
    if (Unmap != 15) return Fail("Unmap");
    if (OMSetRenderTargets != 33) return Fail("OMSetRenderTargets");
    if (DrawIndexedInstancedIndirect != 39) return Fail("DrawIndexedInstancedIndirect");
    if (DrawInstancedIndirect != 40) return Fail("DrawInstancedIndirect");
    if (Dispatch != 41) return Fail("Dispatch");
    if (RSSetViewports != 44) return Fail("RSSetViewports");
    if (ClearRenderTargetView != 50) return Fail("ClearRenderTargetView");
    if (ExecuteCommandList != 58) return Fail("ExecuteCommandList");

    std::printf("OK VtableIndicesTests\n");
    return 0;
}