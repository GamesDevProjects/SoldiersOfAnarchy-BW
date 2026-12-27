#include "common/bw_memory.h"

#include <windows.h>

#include <cstring>

namespace bw {

bool WriteMemory(uintptr_t address, const void* data, size_t size) {
    if (!address || !data || size == 0) return false;
    DWORD oldProtect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(address), size, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(address), data, size);
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(address), size, oldProtect, &ignored);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), size);
    return true;
}

bool PatchNop(uintptr_t address, size_t count) {
    if (!address || count == 0) return false;
    DWORD oldProtect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(address), count, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return false;
    }
    std::memset(reinterpret_cast<void*>(address), 0x90, count);
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(address), count, oldProtect, &ignored);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(address), count);
    return true;
}

bool PatchIatSlot(
    void* moduleBase,
    const char* importDllName,
    const char* importFuncName,
    void* replacement,
    void** originalOut
) {
    if (!moduleBase || !importDllName || !importFuncName || !replacement) return false;

    auto* base = static_cast<uint8_t*>(moduleBase);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (impDir.VirtualAddress == 0 || impDir.Size == 0) return false;

    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + impDir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dllName, importDllName) != 0) continue;

        const auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA32*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk)
        );
        auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL32(origThunk->u1.Ordinal)) continue;
            const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                base + origThunk->u1.AddressOfData
            );
            if (std::strcmp(reinterpret_cast<const char*>(byName->Name), importFuncName) == 0) {
                if (originalOut) {
                    *originalOut = reinterpret_cast<void*>(iatThunk->u1.Function);
                }
                const uint32_t newPtr = reinterpret_cast<uint32_t>(replacement);
                return WriteMemory(
                    reinterpret_cast<uintptr_t>(&iatThunk->u1.Function),
                    &newPtr,
                    sizeof(newPtr)
                );
            }
        }
    }
    return false;
}

} // namespace bw
