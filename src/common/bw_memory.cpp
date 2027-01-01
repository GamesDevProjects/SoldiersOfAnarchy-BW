#include "common/bw_memory.h"

#include <windows.h>

#include <cstddef>
#include <cstring>

namespace bw {

namespace {

bool IsRvaRangeInImage(uint32_t rva, size_t size, uint32_t imageSize) noexcept {
    if (rva == 0u || rva >= imageSize) {
        return false;
    }
    if (size > static_cast<size_t>(imageSize - rva)) {
        return false;
    }
    return true;
}

} // namespace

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
    if (dos->e_lfanew <= 0 || static_cast<uint32_t>(dos->e_lfanew) > 0x10000000u) return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return false;

    const uint32_t imageSize = nt->OptionalHeader.SizeOfImage;
    if (imageSize < sizeof(IMAGE_DOS_HEADER) + sizeof(IMAGE_NT_HEADERS32)) return false;
    if (static_cast<uint32_t>(dos->e_lfanew) > imageSize - sizeof(IMAGE_NT_HEADERS32)) return false;
    if (nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) return false;

    const auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (impDir.VirtualAddress == 0 || impDir.Size == 0) return false;
    if (!IsRvaRangeInImage(impDir.VirtualAddress, sizeof(IMAGE_IMPORT_DESCRIPTOR), imageSize)) return false;

    for (uint32_t descRva = impDir.VirtualAddress;
         IsRvaRangeInImage(descRva, sizeof(IMAGE_IMPORT_DESCRIPTOR), imageSize);
         descRva += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + descRva);
        if (desc->Name == 0) {
            break;
        }
        if (!IsRvaRangeInImage(desc->Name, 1u, imageSize)) {
            return false;
        }
        const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
        const size_t maxDllNameBytes = static_cast<size_t>(imageSize - desc->Name);
        if (::strnlen(dllName, maxDllNameBytes) == maxDllNameBytes) {
            return false;
        }
        if (_stricmp(dllName, importDllName) != 0) {
            continue;
        }

        // Reject bound/stripped import descriptors lacking an Import Name Table (OriginalFirstThunk == 0):
        // falling back to FirstThunk on a loaded module would interpret resolved function VAs as RVAs.
        if (desc->OriginalFirstThunk == 0 || desc->FirstThunk == 0) {
            return false;
        }
        if (!IsRvaRangeInImage(desc->OriginalFirstThunk, sizeof(IMAGE_THUNK_DATA32), imageSize) ||
            !IsRvaRangeInImage(desc->FirstThunk, sizeof(IMAGE_THUNK_DATA32), imageSize)) {
            return false;
        }

        uint32_t origThunkRva = desc->OriginalFirstThunk;
        uint32_t iatThunkRva = desc->FirstThunk;
        while (IsRvaRangeInImage(origThunkRva, sizeof(IMAGE_THUNK_DATA32), imageSize) &&
               IsRvaRangeInImage(iatThunkRva, sizeof(IMAGE_THUNK_DATA32), imageSize)) {
            const auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA32*>(base + origThunkRva);
            auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + iatThunkRva);
            if (origThunk->u1.AddressOfData == 0) {
                break;
            }
            if (!IMAGE_SNAP_BY_ORDINAL32(origThunk->u1.Ordinal)) {
                const uint32_t byNameRva = origThunk->u1.AddressOfData;
                constexpr size_t kNameFieldOffset = offsetof(IMAGE_IMPORT_BY_NAME, Name);
                if (!IsRvaRangeInImage(byNameRva, kNameFieldOffset + 1u, imageSize)) {
                    return false;
                }
                const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + byNameRva);
                const char* funcName = reinterpret_cast<const char*>(byName->Name);
                const size_t maxFuncNameBytes =
                    static_cast<size_t>(imageSize - (byNameRva + kNameFieldOffset));
                if (::strnlen(funcName, maxFuncNameBytes) == maxFuncNameBytes) {
                    return false;
                }
                if (std::strcmp(funcName, importFuncName) == 0) {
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
            origThunkRva += sizeof(IMAGE_THUNK_DATA32);
            iatThunkRva += sizeof(IMAGE_THUNK_DATA32);
        }
    }
    return false;
}

} // namespace bw
