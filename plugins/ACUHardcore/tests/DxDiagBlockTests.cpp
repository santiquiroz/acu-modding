#include <windows.h>
#include <objbase.h>

#include <cstdio>

#include "../src/DxDiagBlock.h"

namespace
{
const CLSID DxDiagProviderClsid = {0xA65B8071, 0x3BFE, 0x4213, {0x9A, 0x5B, 0x49, 0x1D, 0xA4, 0x46, 0x1C, 0xA7}};

int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

HRESULT Create(REFCLSID clsid, IUnknown** object)
{
    return CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IUnknown, reinterpret_cast<void**>(object));
}
}

int main()
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    {
        return Fail("CoInitializeEx");
    }

    IUnknown* before = nullptr;
    if (FAILED(Create(DxDiagProviderClsid, &before)) || !before)
    {
        return Fail("DxDiag provider should be creatable before the block");
    }
    before->Release();

    if (!InstallDxDiagBlock())
    {
        return Fail("InstallDxDiagBlock");
    }

    IUnknown* blocked = reinterpret_cast<IUnknown*>(static_cast<ULONG_PTR>(1));
    if (SUCCEEDED(Create(DxDiagProviderClsid, &blocked)) || blocked)
    {
        return Fail("DxDiag provider still creatable after the block");
    }

    IUnknown* other = nullptr;
    if (FAILED(Create(CLSID_StdGlobalInterfaceTable, &other)) || !other)
    {
        return Fail("other COM classes must still work");
    }
    other->Release();

    CoUninitialize();
    std::printf("OK dxdiag-block\n");
    return 0;
}
