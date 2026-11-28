#include "DxDiagBlock.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

namespace
{
HRESULT WINAPI RefuseDxDiagClassObject(REFCLSID, REFIID, LPVOID* ppv)
{
    if (ppv)
    {
        *ppv = nullptr;
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

bool WriteAbsoluteJump(BYTE* target, const void* destination)
{
    BYTE jump[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0}; // mov rax, imm64; jmp rax
    const auto address = reinterpret_cast<std::uintptr_t>(destination);
    std::memcpy(jump + 2, &address, sizeof(address));
    DWORD oldProtection = 0;
    if (!VirtualProtect(target, sizeof(jump), PAGE_EXECUTE_READWRITE, &oldProtection))
    {
        return false;
    }
    std::memcpy(target, jump, sizeof(jump));
    VirtualProtect(target, sizeof(jump), oldProtection, &oldProtection);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof(jump));
    return true;
}
}

// ACU's DxDiag hardware query makes dxdiagn create D3D12 devices on every GPU, and AMD's D3D12 driver
// crashes there (amdxc64 OpenAdapter12). COM always activates the provider through this export, whoever calls.
bool InstallDxDiagBlock()
{
    const HMODULE dxdiag = LoadLibraryExW(L"dxdiagn.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dxdiag)
    {
        return false;
    }
    auto* entry = reinterpret_cast<BYTE*>(GetProcAddress(dxdiag, "DllGetClassObject"));
    return entry && WriteAbsoluteJump(entry, reinterpret_cast<const void*>(&RefuseDxDiagClassObject));
}
