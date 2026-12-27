#include "hook/bw_design_space.h"

#include "common/bw_logger.h"
#include "common/bw_memory.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw {

namespace {

void FillDesignSpace(DesignSpace& ds, float w, float h) {
    ds.w = w;
    ds.h = h;
    ds.invW = 1.0f / w;
    ds.invH = 1.0f / h;
    ds.halfW = w * 0.5f;
    ds.halfH = h * 0.5f;
    ds.invHalfW = 2.0f / w;
    ds.invHalfH = 2.0f / h;
    ds.maxX = w - 1.0f;
    ds.maxY = h - 1.0f;
    ds.edgeX = w - 20.0f;
    ds.edgeY = h - 20.0f;
    ds.threeQuarterW = w * 0.75f;
    ds.threeQuarterH = h * 0.75f;
    ds.invQuarterW = 4.0f / w;
    ds.invQuarterH = 4.0f / h;
}

} // namespace

void ResetDesignSpace(DesignSpace& ds) {
    FillDesignSpace(ds, kStockDesignWidth, kStockDesignHeight);
}

void UpdateDesignSpace(
    DesignSpace& ds,
    uint32_t physicalW,
    uint32_t physicalH,
    HudScale hudScale,
    bool widescreenEnabled
) {
    if (!widescreenEnabled || physicalW == 0 || physicalH == 0) {
        ResetDesignSpace(ds);
        return;
    }

    // Keep stock 800x600 for 4:3 and narrower aspect ratios (W/H <= 4/3).
    if (static_cast<uint64_t>(physicalW) * 3u <= static_cast<uint64_t>(physicalH) * 4u) {
        ResetDesignSpace(ds);
        return;
    }

    const double requestedDh = static_cast<double>(HudScaleDesignHeight(hudScale));
    const double maxNonDownscaledDh = std::max(
        static_cast<double>(kStockDesignHeight),
        static_cast<double>(physicalH)
    );
    const double dh = std::clamp(
        requestedDh,
        static_cast<double>(kStockDesignHeight),
        maxNonDownscaledDh
    );

    const double aspect = static_cast<double>(physicalW) / static_cast<double>(physicalH);
    const double dw = std::max(
        static_cast<double>(kStockDesignWidth),
        std::round(dh * aspect)
    );

    FillDesignSpace(ds, static_cast<float>(dw), static_cast<float>(dh));
}

const float* GetDesignSpaceFieldPtr(const DesignSpace& ds, DesignSpaceField field) {
    switch (field) {
        case DesignSpaceField::W: return &ds.w;
        case DesignSpaceField::H: return &ds.h;
        case DesignSpaceField::InvW: return &ds.invW;
        case DesignSpaceField::InvH: return &ds.invH;
        case DesignSpaceField::HalfW: return &ds.halfW;
        case DesignSpaceField::HalfH: return &ds.halfH;
        case DesignSpaceField::InvHalfW: return &ds.invHalfW;
        case DesignSpaceField::InvHalfH: return &ds.invHalfH;
        case DesignSpaceField::MaxX: return &ds.maxX;
        case DesignSpaceField::MaxY: return &ds.maxY;
        case DesignSpaceField::EdgeX: return &ds.edgeX;
        case DesignSpaceField::EdgeY: return &ds.edgeY;
        case DesignSpaceField::ThreeQuarterW: return &ds.threeQuarterW;
        case DesignSpaceField::ThreeQuarterH: return &ds.threeQuarterH;
        case DesignSpaceField::InvQuarterW: return &ds.invQuarterW;
        case DesignSpaceField::InvQuarterH: return &ds.invQuarterH;
    }
    return nullptr;
}

uint32_t ExpectedStockRdataVa(DesignSpaceField field) {
    // Verified identical across RU Russobit-M and EN retail v1.1.2.178 binaries.
    switch (field) {
        case DesignSpaceField::W: return 0x007C6DCCu;             // 800.0f
        case DesignSpaceField::H: return 0x007C6954u;             // 600.0f
        case DesignSpaceField::InvW: return 0x007D059Cu;          // 1/800
        case DesignSpaceField::InvH: return 0x007D0598u;          // 1/600
        case DesignSpaceField::HalfW: return 0x007D10BCu;         // 400.0f
        case DesignSpaceField::HalfH: return 0x007D10B4u;         // 300.0f
        case DesignSpaceField::InvHalfW: return 0x007D10B8u;      // 1/400
        case DesignSpaceField::InvHalfH: return 0x007D10B0u;      // 1/300
        case DesignSpaceField::MaxX: return 0x007D32A0u;          // 799.0f
        case DesignSpaceField::MaxY: return 0x007D329Cu;          // 599.0f
        case DesignSpaceField::EdgeX: return 0x007D32A8u;         // 780.0f
        case DesignSpaceField::EdgeY: return 0x007D32A4u;         // 580.0f
        case DesignSpaceField::ThreeQuarterW: return 0x007C6954u; // 600.0f (3*800/4)
        case DesignSpaceField::ThreeQuarterH: return 0x007D3290u; // 450.0f (3*600/4)
        case DesignSpaceField::InvQuarterW: return 0x007D3298u;   // 1/200  (4/800)
        case DesignSpaceField::InvQuarterH: return 0x007D3294u;   // 1/150  (4/600)
    }
    return 0u;
}

float ExpectedStockFloatValue(DesignSpaceField field) {
    switch (field) {
        case DesignSpaceField::W: return 800.0f;
        case DesignSpaceField::H: return 600.0f;
        case DesignSpaceField::InvW: return 1.0f / 800.0f;
        case DesignSpaceField::InvH: return 1.0f / 600.0f;
        case DesignSpaceField::HalfW: return 400.0f;
        case DesignSpaceField::HalfH: return 300.0f;
        case DesignSpaceField::InvHalfW: return 1.0f / 400.0f;
        case DesignSpaceField::InvHalfH: return 1.0f / 300.0f;
        case DesignSpaceField::MaxX: return 799.0f;
        case DesignSpaceField::MaxY: return 599.0f;
        case DesignSpaceField::EdgeX: return 780.0f;
        case DesignSpaceField::EdgeY: return 580.0f;
        case DesignSpaceField::ThreeQuarterW: return 600.0f;
        case DesignSpaceField::ThreeQuarterH: return 450.0f;
        case DesignSpaceField::InvQuarterW: return 1.0f / 200.0f;
        case DesignSpaceField::InvQuarterH: return 1.0f / 150.0f;
    }
    return 0.0f;
}

bool VerifyX87Disp32Instruction(
    const uint8_t* instrBytes,
    size_t availableBytes,
    uint8_t expectedOpcode0,
    uint8_t expectedOpcode1,
    uint32_t expectedOriginalVa
) {
    if (!instrBytes || availableBytes < 6) {
        return false;
    }
    if (instrBytes[0] != expectedOpcode0 || instrBytes[1] != expectedOpcode1) {
        return false;
    }
    uint32_t actualDisp32 = 0;
    std::memcpy(&actualDisp32, instrBytes + 2, sizeof(actualDisp32));
    return actualDisp32 == expectedOriginalVa;
}

bool X87Disp32Patcher::ApplyBatch(const std::vector<ResolvedX87Site>& sites, const DesignSpace& ds) {
    if (sites.empty()) {
        return false;
    }

    // Phase 1: Validate every instruction BEFORE mutating a single byte.
    for (const auto& site : sites) {
        if (site.instrAddr == 0 || site.expectedOriginalVa == 0) {
            return false;
        }
        const float* const fieldPtr = GetDesignSpaceFieldPtr(ds, site.field);
        if (!fieldPtr) {
            return false;
        }
        const auto* instrBytes = reinterpret_cast<const uint8_t*>(site.instrAddr);
        if (!VerifyX87Disp32Instruction(
                instrBytes,
                6,
                site.expectedOpcode0,
                site.expectedOpcode1,
                site.expectedOriginalVa)) {
            uint32_t foundDisp32 = 0;
            std::memcpy(&foundDisp32, instrBytes + 2, sizeof(foundDisp32));
            BW_LOG_WARN(
                "DesignSpace: x87 verification mismatch at 0x%08X (got %02X %02X [0x%08X], expected %02X %02X [0x%08X]).",
                static_cast<unsigned>(site.instrAddr),
                static_cast<unsigned>(instrBytes[0]),
                static_cast<unsigned>(instrBytes[1]),
                static_cast<unsigned>(foundDisp32),
                static_cast<unsigned>(site.expectedOpcode0),
                static_cast<unsigned>(site.expectedOpcode1),
                static_cast<unsigned>(site.expectedOriginalVa)
            );
            return false;
        }
    }

    // Phase 2: Write redirected disp32 pointers and record originals for clean restore.
    const size_t initialCount = patched_.size();
    patched_.reserve(initialCount + sites.size());
    for (const auto& site : sites) {
        const float* const fieldPtr = GetDesignSpaceFieldPtr(ds, site.field);
        const uint32_t newDisp32 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fieldPtr));
        const uintptr_t dispAddr = site.instrAddr + 2u;

        if (!WriteMemory(dispAddr, &newDisp32, sizeof(newDisp32))) {
            BW_LOG_ERROR(
                "DesignSpace: WriteMemory failed for x87 disp32 at 0x%08X; rolling back batch.",
                static_cast<unsigned>(dispAddr)
            );
            while (patched_.size() > initialCount) {
                const PatchedDisp32Record rec = patched_.back();
                patched_.pop_back();
                WriteMemory(rec.disp32Addr, &rec.originalDisp32, sizeof(rec.originalDisp32));
            }
            return false;
        }
        patched_.push_back(PatchedDisp32Record{dispAddr, site.expectedOriginalVa});
    }

    return true;
}

void X87Disp32Patcher::RestoreAll() {
    for (auto it = patched_.rbegin(); it != patched_.rend(); ++it) {
        WriteMemory(it->disp32Addr, &it->originalDisp32, sizeof(it->originalDisp32));
    }
    patched_.clear();
}

} // namespace bw
