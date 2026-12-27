#pragma once

#include <cstddef>
#include <cstdint>

namespace bw {

// Writes bytes safely with VirtualProtect + FlushInstructionCache.
bool WriteMemory(uintptr_t address, const void* data, size_t size);

// Fills a code range with x86 NOP (0x90).
bool PatchNop(uintptr_t address, size_t count);

// Replaces an IAT slot inside a loaded PE module and optionally returns the previous pointer.
bool PatchIatSlot(
    void* moduleBase,
    const char* importDllName,
    const char* importFuncName,
    void* replacement,
    void** originalOut
);

} // namespace bw
