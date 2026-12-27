#pragma once

#include "common/bw_config.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bw {

// Stock virtual design dimensions used by the retail engine (4:3).
inline constexpr float kStockDesignWidth = 800.0f;
inline constexpr float kStockDesignHeight = 600.0f;

// Default preferred PE32 image base of retail soa.exe (RU and EN v1.1.2.178).
inline constexpr uint32_t kDefaultGameImageBase = 0x00400000u;

// Process-stable virtual design space referenced directly by redirected x87 disp32 operands.
// Shared .rdata constants in soa.exe are NEVER mutated.
struct alignas(16) DesignSpace {
    float w = kStockDesignWidth;
    float h = kStockDesignHeight;
    float invW = 1.0f / kStockDesignWidth;
    float invH = 1.0f / kStockDesignHeight;
    float halfW = kStockDesignWidth * 0.5f;
    float halfH = kStockDesignHeight * 0.5f;
    float invHalfW = 2.0f / kStockDesignWidth;
    float invHalfH = 2.0f / kStockDesignHeight;
    float maxX = kStockDesignWidth - 1.0f;
    float maxY = kStockDesignHeight - 1.0f;
    float edgeX = kStockDesignWidth - 20.0f;
    float edgeY = kStockDesignHeight - 20.0f;
    float threeQuarterW = kStockDesignWidth * 0.75f;
    float threeQuarterH = kStockDesignHeight * 0.75f;
    float invQuarterW = 4.0f / kStockDesignWidth;
    float invQuarterH = 4.0f / kStockDesignHeight;
};

enum class DesignSpaceField : uint8_t {
    W,
    H,
    InvW,
    InvH,
    HalfW,
    HalfH,
    InvHalfW,
    InvHalfH,
    MaxX,
    MaxY,
    EdgeX,
    EdgeY,
    ThreeQuarterW,
    ThreeQuarterH,
    InvQuarterW,
    InvQuarterH,
};

// Recomputes all 16 fields of `ds` for physical resolution (physicalW, physicalH) and HudScale.
// Keeps stock 800x600 whenever widescreenEnabled is false, dimensions are invalid, or aspect <= 4:3.
// Always guarantees ds.w >= 800.0f and ds.h >= 600.0f.
void UpdateDesignSpace(
    DesignSpace& ds,
    uint32_t physicalW,
    uint32_t physicalH,
    HudScale hudScale,
    bool widescreenEnabled = true
);

// Resets `ds` back to stock 800x600 values.
void ResetDesignSpace(DesignSpace& ds);

// Returns the process-stable address of the specified field within `ds`.
const float* GetDesignSpaceFieldPtr(const DesignSpace& ds, DesignSpaceField field);

// Returns the expected original .rdata virtual address (at default image base 0x00400000)
// for the pooled retail float constant corresponding to `field` (identical in RU and EN).
uint32_t ExpectedStockRdataVa(DesignSpaceField field);

// Returns the expected stock float value stored at ExpectedStockRdataVa(field).
float ExpectedStockFloatValue(DesignSpaceField field);

// Descriptor for a single whitelisted 6-byte x87 [disp32] instruction relative to a function entry.
struct X87OperandSite {
    uint32_t offset = 0;
    uint8_t opcode0 = 0;
    uint8_t opcode1 = 0;
    DesignSpaceField field = DesignSpaceField::W;
};

// Resolved runtime x87 [disp32] site ready for validation and patching.
struct ResolvedX87Site {
    uintptr_t instrAddr = 0;
    uint8_t expectedOpcode0 = 0;
    uint8_t expectedOpcode1 = 0;
    uint32_t expectedOriginalVa = 0;
    DesignSpaceField field = DesignSpaceField::W;
};

// Recorded patch entry for clean full restoration on uninstall.
struct PatchedDisp32Record {
    uintptr_t disp32Addr = 0;
    uint32_t originalDisp32 = 0;
};

// Validates a 6-byte x87 [disp32] instruction: checks expectedOpcode0, expectedOpcode1,
// and that the 4-byte little-endian disp32 operand equals expectedOriginalVa.
bool VerifyX87Disp32Instruction(
    const uint8_t* instrBytes,
    size_t availableBytes,
    uint8_t expectedOpcode0,
    uint8_t expectedOpcode1,
    uint32_t expectedOriginalVa
);

// Atomic validate-all-before-write x87 disp32 operand patcher with full rollback and restore.
class X87Disp32Patcher {
public:
    // Validates every site in `sites` first. Only if ALL sites match their expected
    // x87 opcode and original .rdata VA does it patch each disp32 to &ds.<field>.
    // Rolls back all writes and returns false if any validation or WriteMemory fails.
    bool ApplyBatch(const std::vector<ResolvedX87Site>& sites, const DesignSpace& ds);

    // Restores all patched disp32 operands back to their original VAs and clears records.
    void RestoreAll();

    size_t PatchedCount() const noexcept { return patched_.size(); }

private:
    std::vector<PatchedDisp32Record> patched_;
};

} // namespace bw
