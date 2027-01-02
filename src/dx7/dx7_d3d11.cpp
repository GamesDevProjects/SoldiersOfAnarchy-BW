#include "dx7/dx7_d3d11.h"

#include "common/bw_logger.h"
#include "dx7/dx7_bridge.h"
#include "dx7/dx7_config.h"
#include "dx7/dx7_formats.h"
#include "dx7/dx7_surface.h"

#include <d3d10.h>
#include <d3dcompiler.h>
#include <mmsystem.h>
#include "stb_image.h"
#ifdef BW_ENABLE_CAPTURE_AB
#include <dxgi1_4.h>
#include <psapi.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <exception>
#include <new>
#include <vector>

namespace bw::dx7 {

namespace {

std::wstring TrimTrailingPathSeparators(std::wstring dir) {
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        if (dir.size() == 3u && dir[1] == L':') {
            break;
        }
        dir.pop_back();
    }
    return dir;
}

std::wstring ToWin32LongPath(const std::wstring& path) {
    if (path.empty()) {
        return {};
    }
    std::wstring normalized = path;
    for (wchar_t& ch : normalized) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    if (normalized.size() < MAX_PATH - 12u) {
        return normalized;
    }
    if (normalized.rfind(L"\\\\?\\", 0u) == 0u) {
        return normalized;
    }
    if (normalized.rfind(L"\\\\", 0u) == 0u) {
        return L"\\\\?\\UNC\\" + normalized.substr(2u);
    }
    if (normalized.size() >= 3u && normalized[1] == L':' && normalized[2] == L'\\') {
        return L"\\\\?\\" + normalized;
    }
    return normalized;
}

template <typename T>
struct ScopedComRelease {
    T* ptr = nullptr;
    explicit ScopedComRelease(T* p) noexcept : ptr(p) {}
    ~ScopedComRelease() {
        if (ptr) {
            ptr->Release();
        }
    }
    ScopedComRelease(const ScopedComRelease&) = delete;
    ScopedComRelease& operator=(const ScopedComRelease&) = delete;
};

struct ScopedTexture2DRelease {
    ID3D11Texture2D* tex = nullptr;
    explicit ScopedTexture2DRelease(ID3D11Texture2D* t) noexcept : tex(t) {}
    ~ScopedTexture2DRelease() {
        if (tex) {
            tex->Release();
        }
    }
    ScopedTexture2DRelease(const ScopedTexture2DRelease&) = delete;
    ScopedTexture2DRelease& operator=(const ScopedTexture2DRelease&) = delete;
};

struct ScopedContextUnmap {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Resource* res = nullptr;
    UINT subresource = 0u;
    ScopedContextUnmap(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub) noexcept
        : ctx(c), res(r), subresource(sub) {}
    ~ScopedContextUnmap() {
        if (ctx && res) {
            ctx->Unmap(res, subresource);
        }
    }
    ScopedContextUnmap(const ScopedContextUnmap&) = delete;
    ScopedContextUnmap& operator=(const ScopedContextUnmap&) = delete;
};

std::atomic<int64_t> g_liveGpuResourceCount{0};

struct PresentConstantData {
    float uvOffsetX;
    float uvOffsetY;
    float uvScaleX;
    float uvScaleY;
};
static_assert(sizeof(PresentConstantData) == 16, "PresentConstantData must be 16-byte aligned");

struct ClearConstantData {
    float color[4];
    float depth;
    float pad[3];
};

struct alignas(16) PauseBannerConstantData {
    float params[4]; // x=alphaMultiplier, yzw=unused
};
static_assert(sizeof(PauseBannerConstantData) == 16, "PauseBannerConstantData must be 16-byte aligned");
static_assert(sizeof(ClearConstantData) == 32, "ClearConstantData must be 16-byte aligned");

// Clean-room fullscreen-triangle clear shader for sub-rectangle D3D7 Clear (SM 4.0).
constexpr const char kClearHlslSource[] = R"HLSL(
cbuffer ClearCB : register(b0)
{
    float4 gClearColor;
    float  gClearDepth;
    float3 gClearPad;
};

float4 ClearVSMain(uint vid : SV_VertexID) : SV_Position
{
    float2 uv = float2((vid << 1) & 2, vid & 2);
    return float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, gClearDepth, 1.0f);
}

float4 ClearPSMain() : SV_Target
{
    return gClearColor;
}
)HLSL";

// Clean-room fullscreen-triangle present shader compiled via d3dcompiler_47 (SM 4.0).
constexpr const char kPresentHlslSource[] = R"HLSL(
cbuffer PresentCB : register(b0)
{
    float4 gUvRect;
};

cbuffer PauseBannerCB : register(b1)
{
    float4 gBannerParams;
};

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    float2 uv = float2((vid << 1) & 2, vid & 2);
    VSOut o;
    o.pos = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
    o.uv = gUvRect.xy + uv * gUvRect.zw;
    return o;
}

Texture2D gSrcTex : register(t0);
SamplerState gSrcSampler : register(s0);

float4 PSMain(VSOut i) : SV_Target
{
    float4 c = gSrcTex.SampleLevel(gSrcSampler, i.uv, 0.0f);
    return float4(c.rgb, 1.0f);
}

float4 PSPauseBanner(VSOut i) : SV_Target
{
    float4 c = gSrcTex.SampleLevel(gSrcSampler, i.uv, 0.0f);
    return float4(c.rgb, saturate(c.a * gBannerParams.x));
}
)HLSL";

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

const char* FeatureLevelToString(D3D_FEATURE_LEVEL fl) noexcept {
    switch (fl) {
        case D3D_FEATURE_LEVEL_11_1: return "11.1";
        case D3D_FEATURE_LEVEL_11_0: return "11.0";
        case D3D_FEATURE_LEVEL_10_1: return "10.1";
        case D3D_FEATURE_LEVEL_10_0: return "10.0";
        default: return "unknown";
    }
}

const char* DriverTypeToString(D3D_DRIVER_TYPE dt) noexcept {
    switch (dt) {
        case D3D_DRIVER_TYPE_HARDWARE: return "HARDWARE";
        case D3D_DRIVER_TYPE_WARP: return "WARP";
        case D3D_DRIVER_TYPE_REFERENCE: return "REFERENCE";
        default: return "UNKNOWN";
    }
}

std::string SanitizeAdapterName(const wchar_t* wideName) {
    if (!wideName) return "Unknown Adapter";
    std::string out;
    out.reserve(128);
    for (size_t i = 0; wideName[i] != L'\0'; ++i) {
        const wchar_t ch = wideName[i];
        if (ch >= 0x20 && ch <= 0x7E) {
            out.push_back(static_cast<char>(ch));
        } else if (ch == 0x2013 || ch == 0x2014) {
            out.push_back('-');
        }
    }
    return out.empty() ? std::string("Unknown Adapter") : out;
}

bool CompileShaderBlob(
    const char* hlslSource,
    const char* sourceName,
    const char* entryPoint,
    const char* profile,
    ID3DBlob** outBlob,
    const D3D_SHADER_MACRO* defines = nullptr
) {
    if (!outBlob || !hlslSource) return false;
    *outBlob = nullptr;

    ID3DBlob* codeBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;

    const HRESULT hr = D3DCompile(
        hlslSource,
        std::strlen(hlslSource),
        sourceName,
        defines,
        nullptr,
        entryPoint,
        profile,
        flags,
        0u,
        &codeBlob,
        &errBlob
    );

    if (FAILED(hr) || !codeBlob) {
        if (errBlob && errBlob->GetBufferPointer()) {
            BW_LOG_ERROR(
                "D3DCompile(%s:%s, %s) failed (hr=0x%08X): %s",
                sourceName ? sourceName : "<mem>",
                entryPoint,
                profile,
                static_cast<unsigned>(hr),
                static_cast<const char*>(errBlob->GetBufferPointer())
            );
        } else {
            BW_LOG_ERROR(
                "D3DCompile(%s:%s, %s) failed (hr=0x%08X)",
                sourceName ? sourceName : "<mem>",
                entryPoint,
                profile,
                static_cast<unsigned>(hr)
            );
        }
        SafeRelease(errBlob);
        SafeRelease(codeBlob);
        return false;
    }

    SafeRelease(errBlob);
    *outBlob = codeBlob;
    return true;
}

uint32_t AlignUpU32(uint32_t value, uint32_t alignment) noexcept {
    if (alignment <= 1u) return value;
    const uint32_t rem = value % alignment;
    return (rem == 0u) ? value : (value + (alignment - rem));
}

constexpr uint32_t kDefaultVertexRingBytes = 4u * 1024u * 1024u;
constexpr uint32_t kDefaultIndexRingBytes = 1u * 1024u * 1024u;

bool IsDeviceRemovedHr(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG ||
           hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

} // namespace

// ---------------------------------------------------------------------------
// Static GPU resource tracking
// ---------------------------------------------------------------------------

int64_t D3D11Backend::GetLiveGpuResourceCount() noexcept {
    return g_liveGpuResourceCount.load(std::memory_order_acquire);
}

void D3D11Backend::TrackGpuResourceCreated(int64_t count) noexcept {
    g_liveGpuResourceCount.fetch_add(count, std::memory_order_relaxed);
}

void D3D11Backend::TrackGpuResourceReleased(int64_t count) noexcept {
    g_liveGpuResourceCount.fetch_sub(count, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// QPC MaxFPS Frame Pacer
// ---------------------------------------------------------------------------

FramePacerStep ComputeFramePacerStep(
    int64_t nowTick,
    int64_t lastTargetTick,
    int64_t qpcFreq,
    int maxFps,
    int64_t coarseMarginMs
) noexcept {
    FramePacerStep step{};
    if (maxFps <= 0 || qpcFreq <= 0) {
        return step;
    }

    const int clampedFps = std::clamp(maxFps, 1, 500);
    const int64_t frameTicks = std::max<int64_t>(
        1,
        (qpcFreq + static_cast<int64_t>(clampedFps / 2)) / static_cast<int64_t>(clampedFps)
    );

    if (lastTargetTick <= 0) {
        step.nextTargetTick = nowTick;
        return step;
    }

    const int64_t candidateTarget = lastTargetTick + frameTicks;
    if (nowTick >= candidateTarget) {
        // Frame already exceeded target interval; clamp drift after stalls/hitches
        // so we never burst rapid catch-up frames.
        const int64_t behind = nowTick - candidateTarget;
        step.nextTargetTick = (behind > frameTicks) ? nowTick : candidateTarget;
        return step;
    }

    const int64_t remaining = candidateTarget - nowTick;
    if (remaining > frameTicks * 2) {
        // Guard against clock anomalies or stale future targets.
        step.nextTargetTick = nowTick;
        return step;
    }

    step.nextTargetTick = candidateTarget;
    step.remainingTicks = remaining;
    step.shouldWait = true;

    const int64_t safeMarginMs = std::max<int64_t>(0, coarseMarginMs);
    const int64_t marginTicks = (qpcFreq * safeMarginMs) / 1000;
    if (remaining > marginTicks) {
        const int64_t sleepTicks = remaining - marginTicks;
        const int64_t ms = (sleepTicks * 1000) / qpcFreq;
        step.sleepMs = (ms > 0) ? static_cast<uint32_t>(std::min<int64_t>(ms, 1000)) : 0u;
    }
    return step;
}

// ---------------------------------------------------------------------------
// DynamicUploadRing (D3D11_USAGE_DYNAMIC DISCARD / NO_OVERWRITE)
// ---------------------------------------------------------------------------

bool DynamicUploadRing::AllocateBuffer(ID3D11Device* device, uint32_t byteCapacity) {
    if (!device || byteCapacity == 0u || bindFlags_ == 0u) {
        return false;
    }

    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = byteCapacity;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = bindFlags_;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    ID3D11Buffer* newBuf = nullptr;
    const HRESULT hr = device->CreateBuffer(&desc, nullptr, &newBuf);
    if (FAILED(hr) || !newBuf) {
        BW_LOG_ERROR(
            "DynamicUploadRing::AllocateBuffer(%u bytes, bind=0x%X) failed (hr=0x%08X)",
            static_cast<unsigned>(byteCapacity),
            static_cast<unsigned>(bindFlags_),
            static_cast<unsigned>(hr)
        );
        return false;
    }

    SafeRelease(buffer_);
    buffer_ = newBuf;
    capacity_ = byteCapacity;
    writeOffset_ = 0u;
    needsDiscard_ = true;
    return true;
}

bool DynamicUploadRing::Initialize(ID3D11Device* device, UINT bindFlags, uint32_t initialCapacity) {
    Release();
    bindFlags_ = bindFlags;
    const uint32_t cap = std::max<uint32_t>(initialCapacity, 4096u);
    return AllocateBuffer(device, cap);
}

void DynamicUploadRing::Release() noexcept {
    SafeRelease(buffer_);
    bindFlags_ = 0u;
    capacity_ = 0u;
    writeOffset_ = 0u;
    needsDiscard_ = true;
    uploads_ = 0u;
    discards_ = 0u;
    noOverwrites_ = 0u;
    grows_ = 0u;
}

DynamicRingStats DynamicUploadRing::GetStats() const noexcept {
    DynamicRingStats s{};
    s.capacity = capacity_;
    s.writeOffset = writeOffset_;
    s.uploads = uploads_;
    s.discards = discards_;
    s.noOverwrites = noOverwrites_;
    s.grows = grows_;
    return s;
}

bool DynamicUploadRing::Upload(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const void* data,
    uint32_t byteSize,
    uint32_t alignment,
    ID3D11Buffer*& outBuffer,
    uint32_t& outByteOffset
) {
    outBuffer = nullptr;
    outByteOffset = 0u;
    if (!device || !context || !data || byteSize == 0u || !buffer_) {
        return false;
    }

    const uint32_t effectiveAlign = std::max<uint32_t>(alignment, 1u);
    uint32_t offset = AlignUpU32(writeOffset_, effectiveAlign);
    D3D11_MAP mapType = D3D11_MAP_WRITE_NO_OVERWRITE;

    if (byteSize > capacity_) {
        uint32_t grown = std::max<uint32_t>(capacity_ * 2u, AlignUpU32(byteSize, 65536u));
        if (grown < byteSize) {
            grown = byteSize;
        }
        if (!AllocateBuffer(device, grown)) {
            return false;
        }
        ++grows_;
        offset = 0u;
        mapType = D3D11_MAP_WRITE_DISCARD;
    } else if (needsDiscard_ || (offset > capacity_) || (byteSize > (capacity_ - offset))) {
        offset = 0u;
        mapType = D3D11_MAP_WRITE_DISCARD;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(buffer_, 0u, mapType, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        BW_LOG_ERROR("DynamicUploadRing::Map(type=%u) failed (hr=0x%08X)", static_cast<unsigned>(mapType), static_cast<unsigned>(hr));
        return false;
    }

    std::memcpy(static_cast<uint8_t*>(mapped.pData) + offset, data, byteSize);
    context->Unmap(buffer_, 0u);

    writeOffset_ = offset + byteSize;
    needsDiscard_ = false;
    ++uploads_;
    if (mapType == D3D11_MAP_WRITE_DISCARD) {
        ++discards_;
    } else {
        ++noOverwrites_;
    }

    outBuffer = buffer_;
    outByteOffset = offset;
    return true;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

D3D11Backend::ScopedOperation D3D11Backend::TryEnterOperation(
    std::shared_ptr<D3D11Backend> backend
) noexcept {
    if (!backend) {
        return ScopedOperation{};
    }
    {
        std::lock_guard<std::mutex> lock(backend->opDrainMutex_);
        if (backend->closingForShutdown_) {
            return ScopedOperation{};
        }
        ++backend->activeOpCount_;
    }
    return ScopedOperation(std::move(backend));
}

void D3D11Backend::ExitOperation() noexcept {
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(opDrainMutex_);
        if (activeOpCount_ > 0u) {
            --activeOpCount_;
        }
        notify = (activeOpCount_ == 0u && closingForShutdown_);
    }
    if (notify) {
        opDrainCv_.notify_all();
    }
}

void D3D11Backend::DrainActiveOperationsForShutdown() noexcept {
    std::unique_lock<std::mutex> lock(opDrainMutex_);
    closingForShutdown_ = true;
    opDrainCv_.wait(lock, [this]() { return activeOpCount_ == 0u; });
}

D3D11Backend::~D3D11Backend() {
    Shutdown();
}

bool D3D11Backend::Initialize(
    const D3D11BackendOptions& options,
    BlastMaskCpuSnapshot* initialBlastMask
) {
    {
        std::unique_lock<std::recursive_mutex> ctxLock(contextMutex_);
        if (IsInitialized()) {
            if (renderThreadId_.load(std::memory_order_acquire) == 0u) {
                renderThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
            }
            return true;
        }
        if (options.forceInitBadAllocForTest) {
            throw std::bad_alloc();
        }
        if (options.forceInitFailureForTest) {
            return false;
        }

        options_ = options;
        deviceLost_.store(false, std::memory_order_release);
        renderThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
        multithreadProtected_ = false;
        lastShutdownDeviceRefCount_ = 0;
        {
            std::lock_guard<std::mutex> opLock(opDrainMutex_);
            closingForShutdown_ = false;
        }
        needsShutdown_.store(true, std::memory_order_release);

        if (!CreateDeviceAndContext(options)) {
            ctxLock.unlock();
            Shutdown();
            return false;
        }

        if (!CreatePresentPipeline()) {
            ctxLock.unlock();
            Shutdown();
            return false;
        }

        if (!CreateFfpPipeline()) {
            ctxLock.unlock();
            Shutdown();
            return false;
        }

        if (!CreatePostProcessPipeline()) {
            ctxLock.unlock();
            Shutdown();
            return false;
        }

        if (!grassPass_.Initialize(device_, featureLevel_)) {
            BW_LOG_WARN("D3D11Backend::Initialize: procedural GPU grass pass failed to initialize; continuing without GPU grass");
        }

        if (!instancedMeshPass_.Initialize(device_, featureLevel_)) {
            BW_LOG_WARN("D3D11Backend::Initialize: instanced mesh pass failed to initialize; continuing without instanced mesh overrides");
        }

        if (!skinnedCharPass_.Initialize(device_, featureLevel_)) {
            BW_LOG_WARN("D3D11Backend::Initialize: skinned character pass failed to initialize; continuing without Stage 8 characters");
        }

        if (!vfxPass_.Initialize(device_, featureLevel_)) {
            BW_LOG_WARN("D3D11Backend::Initialize: Stage 9 VFX pass failed to initialize; continuing without Tier-3 VFX");
        }

        if (!blastMask_.EnsureGpuResources(device_)) {
            BW_LOG_WARN("D3D11Backend::Initialize: blast burn mask GPU init failed; continuing without burn mask");
        }
        blastMaskCbActive_ = false;
        RefreshSkinnedCharFastFlagsLocked();

        if (options.forceLateInitBadAllocForTest) {
            throw std::bad_alloc();
        }

        BW_LOG_INFO(
            "D3D11 backend ready: adapter='%s', driver=%s, featureLevel=%s, debugLayer=%d, multithread=%d",
            adapterName_.c_str(),
            DriverTypeToString(driverType_),
            FeatureLevelToString(featureLevel_),
            debugLayerActive_ ? 1 : 0,
            multithreadProtected_ ? 1 : 0
        );

        // Adopt any preserved blast mask snapshot strictly AFTER all potentially throwing
        // initialization steps have succeeded and strictly BEFORE registering bridge callbacks.
        if (initialBlastMask && initialBlastMask->valid) {
            (void)blastMask_.AdoptCpuSnapshot(*initialBlastMask);
        }
    }

    // Register bridge callbacks outside contextMutex_ (and strictly AFTER adopting any
    // preserved blast mask snapshot) to maintain clean lock ordering and prevent races.
    SetBlastPersistenceCallbacks(this, &D3D11Backend::OnBridgeBlastSave, &D3D11Backend::OnBridgeBlastLoad);
    SetSkinnedCharCallbacks(
        this,
        &D3D11Backend::OnBridgeSubmitSkinnedChar,
        &D3D11Backend::OnBridgeEvalCharSocket
    );
    SetVfxResolveCallback(this, &D3D11Backend::OnBridgeResolveVfxClass);
    SetVfxWeatherResolveCallback(this, &D3D11Backend::OnBridgeResolveVfxWeather);
    return true;
}

void D3D11Backend::Shutdown() {
    if (!needsShutdown_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    // Drain all active device operations (releasing local ComRef<T> handles, finishing
    // CaptureDualPassWorldEnd enqueues, and blocking DrainAndSyncBlastMask) BEFORE tearing
    // down capture workers, bridge callbacks, and the D3D11 device.
    DrainActiveOperationsForShutdown();

    // Disarm lock-free Stage 8/9 fast-paths and unregister ALL bridge callbacks BEFORE acquiring
    // contextMutex_ so any in-flight bridge call (including LoadBridgeBlastMask/SaveBridgeBlastMask)
    // completes cleanly without lock-order inversion.
    skinnedCharReadyFast_.store(false, std::memory_order_release);
    SetBridgeDualPassRecording(false);
    SetBridgeVfxReady(false);
    ClearBlastPersistenceCallbacks(this);
    ClearSkinnedCharCallbacks(this);
    ClearVfxResolveCallback(this);
    ClearVfxWeatherResolveCallback(this);

#ifdef BW_ENABLE_CAPTURE_AB
    // Drain remaining async staging slots & finalize video recording while device/context
    // are still alive, then drain and join screenshot worker outside contextMutex_.
    captureController_.StopVideoRecording(this);
    captureController_.Shutdown();
#endif

    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    SetBridgeCsmReady(false);
    SetBridgeVfxReady(false);
    blastMask_.ReleaseGpuResources();
    blastMaskCbActive_ = false;
#ifdef BW_ENABLE_CAPTURE_AB
    ReleaseCaptureHelpOverlayTexture();
    ReleaseCaptureAsyncRing();
    ReleaseCaptureScratchTargets();
#endif
    ReleaseSwapChain();
    pbrRegistry_.Reset();
    vfxPass_.Shutdown();
    skinnedCharPass_.Shutdown();
    instancedMeshPass_.ReleaseGpuResources();
    assetManager_.ReleaseAll();
    grassPass_.Release();
    ReleasePostProcessPipeline();
    ReleaseFfpPipeline();
    ReleaseAchievementToastTexture();
    achAtlasRgba_.clear();
    achAtlasRgba_.shrink_to_fit();
    achAtlasW_ = 0;
    achAtlasH_ = 0;
    achAtlasAttempted_ = false;
    achToastActive_ = false;
    ReleasePresentPipeline();

    if (context_) {
        context_->ClearState();
        context_->Flush();
        context_->Release();
        context_ = nullptr;
    }

    SafeRelease(dxgiFactory_);

    if (device_) {
        lastShutdownDeviceRefCount_ = device_->Release();
        device_ = nullptr;
        if (lastShutdownDeviceRefCount_ != 0u) {
            BW_LOG_WARN(
                "D3D11Backend::Shutdown: ID3D11Device still has %lu external ref(s)",
                static_cast<unsigned long>(lastShutdownDeviceRefCount_)
            );
        }
    }

    driverType_ = D3D_DRIVER_TYPE_UNKNOWN;
    featureLevel_ = D3D_FEATURE_LEVEL_11_0;
    debugLayerActive_ = false;
    multithreadProtected_ = false;
    adapterName_.clear();
    uploadScratch_.clear();
    uploadScratch_.shrink_to_fit();
    readbackScratch_.clear();
    readbackScratch_.shrink_to_fit();
    lootOverlayVerts_.clear();
    lootOverlayVerts_.shrink_to_fit();
    deviceLost_.store(false, std::memory_order_release);
    forceDepthSrvFailureForTest_.store(false, std::memory_order_release);
    blastLoadEnterHookForTest_.store(nullptr, std::memory_order_release);
    blastLoadEnterHookUserDataForTest_.store(nullptr, std::memory_order_release);
    blastSnapshotBeforeDetachHookForTest_.store(nullptr, std::memory_order_release);
    blastSnapshotBeforeDetachHookUserDataForTest_.store(nullptr, std::memory_order_release);
    renderThreadId_.store(0u, std::memory_order_release);
    {
        std::lock_guard<std::mutex> pacerLock(pacerMutex_);
        pacerLastTargetTick_ = 0;
    }
}

bool D3D11Backend::IsDeviceLost() const noexcept {
    if (deviceLost_.load(std::memory_order_acquire)) {
        return true;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (device_ != nullptr) {
        const HRESULT reason = device_->GetDeviceRemovedReason();
        if (FAILED(reason)) {
            deviceLost_.store(true, std::memory_order_release);
            SetBridgeCsmReady(false);
            return true;
        }
    }
    return false;
}

void D3D11Backend::SimulateDeviceLostForTest() noexcept {
    deviceLost_.store(true, std::memory_order_release);
    SetBridgeCsmReady(false);
}

void D3D11Backend::SetForceDepthSrvFailureForTest(bool force) noexcept {
    forceDepthSrvFailureForTest_.store(force, std::memory_order_release);
}

void D3D11Backend::SetVSyncOverride(bool enabled, bool vsyncValue) noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    options_.overrideVSync = enabled;
    options_.vsyncValue = vsyncValue;
}

bool D3D11Backend::GetEffectiveVSync() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (options_.overrideVSync) {
        return options_.vsyncValue;
    }
    return GetDx7Config().renderer.vsync;
}

void D3D11Backend::SetShadowsConfigOverride(bool enabled, const ShadowsConfig& cfg) noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    overrideShadowsConfig_ = enabled;
    shadowsConfigOverride_ = cfg;
}

ShadowsConfig D3D11Backend::GetEffectiveShadowsConfig() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (overrideShadowsConfig_) {
        return shadowsConfigOverride_;
    }
    return GetDx7Config().shadows;
}

void D3D11Backend::SetTerrainConfigOverride(bool enabled, const TerrainConfig& cfg) noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    overrideTerrainConfig_ = enabled;
    terrainConfigOverride_ = cfg;
}

TerrainConfig D3D11Backend::GetEffectiveTerrainConfig() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (overrideTerrainConfig_) {
        return terrainConfigOverride_;
    }
    return GetDx7Config().terrain;
}

void D3D11Backend::MaybeReloadGrassConfig() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (overrideTerrainConfig_) {
        return;
    }
    (void)MaybeReloadDx7GrassConfig();
}

void D3D11Backend::SetGraphicsConfigOverride(bool enabled, const GraphicsConfig& cfg) noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    overrideGraphicsConfig_ = enabled;
    graphicsConfigOverride_ = cfg;
    RefreshSkinnedCharFastFlagsLocked();
}

GraphicsConfig D3D11Backend::GetEffectiveGraphicsConfig() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (overrideGraphicsConfig_) {
        return graphicsConfigOverride_;
    }
    return GetDx7Config().graphics;
}

void D3D11Backend::SetAssetBaseDirOverride(bool enabled, const std::wstring& baseDir) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    overrideAssetBaseDir_ = enabled;
    assetBaseDirOverride_ = enabled ? baseDir : std::wstring{};
    pbrRegistry_.Reset();
    instancedMeshPass_.ResetRegistry();
    skinnedCharPass_.ResetRegistry();
    vfxPass_.ClearAssetCache();
    achAtlasAttempted_ = false;
    achAtlasRgba_.clear();
    achAtlasW_ = 0;
    achAtlasH_ = 0;
    ReleaseAchievementToastTexture();
    RefreshSkinnedCharFastFlagsLocked();
}

std::wstring D3D11Backend::GetEffectiveAssetBaseDir() const {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (overrideAssetBaseDir_) {
        return assetBaseDirOverride_;
    }
    return GetDx7BaseDirectory();
}

#ifdef BW_ENABLE_CAPTURE_AB
void D3D11Backend::SetCaptureConfigOverride(bool enabled, const Dx7CaptureConfig& cfg) noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    overrideCaptureConfig_ = enabled;
    captureConfigOverride_ = cfg;
    RefreshSkinnedCharFastFlagsLocked();
}

Dx7CaptureConfig D3D11Backend::GetEffectiveCaptureConfig() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (overrideCaptureConfig_) {
        return captureConfigOverride_;
    }
    return GetDx7Config().capture;
}

void D3D11Backend::ReleaseCaptureScratchTargets() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (context_) {
        UnbindPipelineViews();
    }
    SafeRelease(captureScratchDsv_);
    SafeRelease(captureScratchDepthTex_);
    SafeRelease(captureScratchSrv_);
    SafeRelease(captureScratchRtv_);
    SafeRelease(captureScratchColorTex_);
    captureScratchWidth_ = 0u;
    captureScratchHeight_ = 0u;
}

bool D3D11Backend::EnsureCaptureScratchTargets(uint32_t width, uint32_t height) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || width == 0u || height == 0u) {
        return false;
    }
    if (captureScratchColorTex_ != nullptr &&
        captureScratchRtv_ != nullptr &&
        captureScratchSrv_ != nullptr &&
        captureScratchDepthTex_ != nullptr &&
        captureScratchDsv_ != nullptr &&
        captureScratchWidth_ == width &&
        captureScratchHeight_ == height) {
        return true;
    }

    ReleaseCaptureScratchTargets();

    D3D11_TEXTURE2D_DESC colorDesc{};
    colorDesc.Width = width;
    colorDesc.Height = height;
    colorDesc.MipLevels = 1u;
    colorDesc.ArraySize = 1u;
    colorDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    colorDesc.SampleDesc.Count = 1u;
    colorDesc.SampleDesc.Quality = 0u;
    colorDesc.Usage = D3D11_USAGE_DEFAULT;
    colorDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = device_->CreateTexture2D(&colorDesc, nullptr, &captureScratchColorTex_);
    if (FAILED(hr) || !captureScratchColorTex_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("EnsureCaptureScratchTargets CreateTexture2D(color %ux%u) failed (hr=0x%08X)",
                     static_cast<unsigned>(width),
                     static_cast<unsigned>(height),
                     static_cast<unsigned>(hr));
        ReleaseCaptureScratchTargets();
        return false;
    }

    hr = device_->CreateRenderTargetView(captureScratchColorTex_, nullptr, &captureScratchRtv_);
    if (FAILED(hr) || !captureScratchRtv_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("EnsureCaptureScratchTargets CreateRenderTargetView failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseCaptureScratchTargets();
        return false;
    }

    hr = device_->CreateShaderResourceView(captureScratchColorTex_, nullptr, &captureScratchSrv_);
    if (FAILED(hr) || !captureScratchSrv_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("EnsureCaptureScratchTargets CreateShaderResourceView failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseCaptureScratchTargets();
        return false;
    }

    D3D11_TEXTURE2D_DESC depthDesc{};
    depthDesc.Width = width;
    depthDesc.Height = height;
    depthDesc.MipLevels = 1u;
    depthDesc.ArraySize = 1u;
    depthDesc.Format = DXGI_FORMAT_D32_FLOAT;
    depthDesc.SampleDesc.Count = 1u;
    depthDesc.SampleDesc.Quality = 0u;
    depthDesc.Usage = D3D11_USAGE_DEFAULT;
    depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    hr = device_->CreateTexture2D(&depthDesc, nullptr, &captureScratchDepthTex_);
    if (FAILED(hr) || !captureScratchDepthTex_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("EnsureCaptureScratchTargets CreateTexture2D(depth %ux%u) failed (hr=0x%08X)",
                     static_cast<unsigned>(width),
                     static_cast<unsigned>(height),
                     static_cast<unsigned>(hr));
        ReleaseCaptureScratchTargets();
        return false;
    }

    hr = device_->CreateDepthStencilView(captureScratchDepthTex_, nullptr, &captureScratchDsv_);
    if (FAILED(hr) || !captureScratchDsv_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("EnsureCaptureScratchTargets CreateDepthStencilView failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseCaptureScratchTargets();
        return false;
    }

    captureScratchWidth_ = width;
    captureScratchHeight_ = height;
    BW_LOG_INFO("Capture scratch targets allocated: %ux%u (R8G8B8A8_UNORM + D32_FLOAT)",
                static_cast<unsigned>(captureScratchWidth_),
                static_cast<unsigned>(captureScratchHeight_));
    return true;
}

bool D3D11Backend::PrepareCaptureScratchFromBackbuffer(
    Dx7Surface* mainBackbuffer,
    bool hasFullColorClear,
    bool hasFullDepthClear
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() ||
        !captureScratchColorTex_ || !captureScratchRtv_ || !captureScratchDsv_) {
        return false;
    }

    UnbindPipelineViews();

    if (!hasFullColorClear) {
        ComRef<ID3D11Texture2D> mainTex = mainBackbuffer ? mainBackbuffer->AcquireGpuTexture() : nullptr;
        bool copied = false;
        if (mainTex != nullptr) {
            D3D11_TEXTURE2D_DESC srcDesc{};
            mainTex->GetDesc(&srcDesc);
            if (srcDesc.Width == captureScratchWidth_ &&
                srcDesc.Height == captureScratchHeight_ &&
                srcDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
                context_->CopySubresourceRegion(captureScratchColorTex_, 0u, 0u, 0u, 0u, mainTex.Get(), 0u, nullptr);
                copied = true;
            }
        }
        if (!copied) {
            const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            context_->ClearRenderTargetView(captureScratchRtv_, black);
        }
    }

    if (!hasFullDepthClear) {
        context_->ClearDepthStencilView(captureScratchDsv_, D3D11_CLEAR_DEPTH, 1.0f, 0u);
    }

    return true;
}

void D3D11Backend::ReleaseCaptureAsyncRing() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (context_) {
        UnbindPipelineViews();
    }
    for (uint32_t i = 0u; i < kCaptureAsyncRingSize; ++i) {
        SafeRelease(captureRingStagingA_[i]);
        SafeRelease(captureRingStagingB_[i]);
        captureRingHasData_[i] = false;
    }
    SafeRelease(captureDownRtvA_);
    SafeRelease(captureDownTexA_);
    SafeRelease(captureDownRtvB_);
    SafeRelease(captureDownTexB_);
    captureRingWidth_ = 0u;
    captureRingHeight_ = 0u;
    captureRingWriteSlot_ = 0u;
}

bool D3D11Backend::EnsureCaptureAsyncRing(uint32_t captureW, uint32_t captureH) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || captureW < 2u || captureH < 2u) {
        return false;
    }

    bool allReady = (captureDownTexA_ != nullptr && captureDownRtvA_ != nullptr &&
                     captureDownTexB_ != nullptr && captureDownRtvB_ != nullptr &&
                     captureRingWidth_ == captureW && captureRingHeight_ == captureH);
    for (uint32_t i = 0u; i < kCaptureAsyncRingSize && allReady; ++i) {
        allReady = (captureRingStagingA_[i] != nullptr && captureRingStagingB_[i] != nullptr);
    }
    if (allReady) {
        return true;
    }

    ReleaseCaptureAsyncRing();

    D3D11_TEXTURE2D_DESC rtDesc{};
    rtDesc.Width = captureW;
    rtDesc.Height = captureH;
    rtDesc.MipLevels = 1u;
    rtDesc.ArraySize = 1u;
    rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtDesc.SampleDesc.Count = 1u;
    rtDesc.SampleDesc.Quality = 0u;
    rtDesc.Usage = D3D11_USAGE_DEFAULT;
    rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;

    auto createDownRt = [&](ID3D11Texture2D*& outTex, ID3D11RenderTargetView*& outRtv) -> bool {
        HRESULT hr = device_->CreateTexture2D(&rtDesc, nullptr, &outTex);
        if (FAILED(hr) || !outTex) {
            CheckDeviceRemoved(hr);
            return false;
        }
        hr = device_->CreateRenderTargetView(outTex, nullptr, &outRtv);
        if (FAILED(hr) || !outRtv) {
            CheckDeviceRemoved(hr);
            return false;
        }
        return true;
    };

    if (!createDownRt(captureDownTexA_, captureDownRtvA_) ||
        !createDownRt(captureDownTexB_, captureDownRtvB_)) {
        BW_LOG_ERROR("EnsureCaptureAsyncRing failed allocating downsample RTs (%ux%u)",
                     static_cast<unsigned>(captureW),
                     static_cast<unsigned>(captureH));
        ReleaseCaptureAsyncRing();
        return false;
    }

    D3D11_TEXTURE2D_DESC stgDesc{};
    stgDesc.Width = captureW;
    stgDesc.Height = captureH;
    stgDesc.MipLevels = 1u;
    stgDesc.ArraySize = 1u;
    stgDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    stgDesc.SampleDesc.Count = 1u;
    stgDesc.SampleDesc.Quality = 0u;
    stgDesc.Usage = D3D11_USAGE_STAGING;
    stgDesc.BindFlags = 0u;
    stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    for (uint32_t i = 0u; i < kCaptureAsyncRingSize; ++i) {
        HRESULT hr = device_->CreateTexture2D(&stgDesc, nullptr, &captureRingStagingA_[i]);
        if (FAILED(hr) || !captureRingStagingA_[i]) {
            CheckDeviceRemoved(hr);
            BW_LOG_ERROR("EnsureCaptureAsyncRing CreateTexture2D(stagingA[%u]) failed (hr=0x%08X)",
                         static_cast<unsigned>(i),
                         static_cast<unsigned>(hr));
            ReleaseCaptureAsyncRing();
            return false;
        }
        hr = device_->CreateTexture2D(&stgDesc, nullptr, &captureRingStagingB_[i]);
        if (FAILED(hr) || !captureRingStagingB_[i]) {
            CheckDeviceRemoved(hr);
            BW_LOG_ERROR("EnsureCaptureAsyncRing CreateTexture2D(stagingB[%u]) failed (hr=0x%08X)",
                         static_cast<unsigned>(i),
                         static_cast<unsigned>(hr));
            ReleaseCaptureAsyncRing();
            return false;
        }
        captureRingHasData_[i] = false;
    }

    captureRingWidth_ = captureW;
    captureRingHeight_ = captureH;
    captureRingWriteSlot_ = 0u;
    BW_LOG_INFO("Capture async staging ring allocated: %ux%u x %u paired slots (R8G8B8A8_UNORM)",
                static_cast<unsigned>(captureRingWidth_),
                static_cast<unsigned>(captureRingHeight_),
                static_cast<unsigned>(kCaptureAsyncRingSize));
    return true;
}

bool D3D11Backend::DownsampleTextureToRtvLocked(
    ID3D11Texture2D* srcTex,
    ID3D11RenderTargetView* dstRtv,
    uint32_t dstW,
    uint32_t dstH
) {
    if (!IsInitialized() || IsDeviceLost() || !AreCaptureDownsampleShadersReady() ||
        !srcTex || !dstRtv || dstW == 0u || dstH == 0u) {
        return false;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);
    if ((srcDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         srcDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) ||
        (srcDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0u) {
        return false;
    }

    ID3D11ShaderResourceView* srcSrv = nullptr;
    ID3D11ShaderResourceView* ownedSrv = nullptr;
    if (srcTex == captureScratchColorTex_ && captureScratchSrv_ != nullptr) {
        srcSrv = captureScratchSrv_;
    } else {
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = srcDesc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0u;
        srvDesc.Texture2D.MipLevels = 1u;
        const HRESULT srvHr = device_->CreateShaderResourceView(srcTex, &srvDesc, &ownedSrv);
        if (FAILED(srvHr) || !ownedSrv) {
            CheckDeviceRemoved(srvHr);
            return false;
        }
        srcSrv = ownedSrv;
    }

    UnbindPipelineViews();

    CaptureDownsampleConstants cb{};
    if (srcDesc.Width != dstW || srcDesc.Height != dstH) {
        cb.sampleOffset[0] = 0.25f / static_cast<float>(dstW);
        cb.sampleOffset[1] = 0.25f / static_cast<float>(dstH);
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT mapHr = context_->Map(captureDownCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(mapHr) || !mapped.pData) {
        CheckDeviceRemoved(mapHr);
        SafeRelease(ownedSrv);
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context_->Unmap(captureDownCb_, 0u);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(dstW);
    vp.Height = static_cast<float>(dstH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->OMSetRenderTargets(1u, &dstRtv, nullptr);
    context_->RSSetViewports(1u, &vp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(presentBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(captureDownVs_, nullptr, 0u);
    context_->PSSetShader(captureDownPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(0u, 1u, &captureDownCb_);
    context_->PSSetSamplers(0u, 1u, &linearSampler_);
    context_->PSSetShaderResources(0u, 1u, &srcSrv);
    context_->Draw(3u, 0u);

    UnbindPipelineViews();
    SafeRelease(ownedSrv);
    return true;
}

bool D3D11Backend::MapCaptureRingSlotLocked(
    uint32_t slotIndex,
    std::vector<uint8_t>& outVanillaRgba,
    std::vector<uint8_t>& outBwRgba
) {
    if (slotIndex >= kCaptureAsyncRingSize ||
        !captureRingStagingA_[slotIndex] ||
        !captureRingStagingB_[slotIndex] ||
        captureRingWidth_ == 0u ||
        captureRingHeight_ == 0u) {
        return false;
    }

    const size_t rowBytes = static_cast<size_t>(captureRingWidth_) * 4u;
    const size_t totalBytes = rowBytes * static_cast<size_t>(captureRingHeight_);

    auto copyStagingToCompact = [&](ID3D11Texture2D* stagingTex, std::vector<uint8_t>& outBuf) -> bool {
        outBuf.resize(totalBytes);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context_->Map(stagingTex, 0u, D3D11_MAP_READ, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            CheckDeviceRemoved(hr);
            return false;
        }
        struct ScopedStagingUnmap {
            ID3D11DeviceContext* ctx = nullptr;
            ID3D11Texture2D* tex = nullptr;
            ~ScopedStagingUnmap() noexcept {
                if (ctx && tex) {
                    ctx->Unmap(tex, 0u);
                }
            }
        } unmapGuard{context_, stagingTex};

        const auto* srcBytes = static_cast<const uint8_t*>(mapped.pData);
        if (mapped.RowPitch == rowBytes) {
            std::memcpy(outBuf.data(), srcBytes, totalBytes);
        } else {
            for (uint32_t y = 0u; y < captureRingHeight_; ++y) {
                std::memcpy(
                    outBuf.data() + static_cast<size_t>(y) * rowBytes,
                    srcBytes + static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes
                );
            }
        }
        return true;
    };

    return copyStagingToCompact(captureRingStagingA_[slotIndex], outVanillaRgba) &&
           copyStagingToCompact(captureRingStagingB_[slotIndex], outBwRgba);
}

bool D3D11Backend::SubmitCaptureVideoRingPair(
    ID3D11Texture2D* vanillaTex,
    ID3D11Texture2D* bwTex,
    uint32_t captureW,
    uint32_t captureH,
    std::vector<uint8_t>& outVanillaRgba,
    std::vector<uint8_t>& outBwRgba,
    bool& outHasReadback
) {
    outHasReadback = false;
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreCaptureDownsampleShadersReady() ||
        !vanillaTex || !bwTex || captureW < 2u || captureH < 2u) {
        return false;
    }

    if (!EnsureCaptureAsyncRing(captureW, captureH)) {
        return false;
    }

    if (!DownsampleTextureToRtvLocked(vanillaTex, captureDownRtvA_, captureW, captureH) ||
        !DownsampleTextureToRtvLocked(bwTex, captureDownRtvB_, captureW, captureH)) {
        return false;
    }

    const uint32_t writeSlot = captureRingWriteSlot_;
    context_->CopyResource(captureRingStagingA_[writeSlot], captureDownTexA_);
    context_->CopyResource(captureRingStagingB_[writeSlot], captureDownTexB_);
    captureRingHasData_[writeSlot] = true;

    const uint32_t readSlot = (writeSlot + 1u) % kCaptureAsyncRingSize;
    captureRingWriteSlot_ = readSlot;

    if (captureRingHasData_[readSlot]) {
        const bool mappedOk = MapCaptureRingSlotLocked(readSlot, outVanillaRgba, outBwRgba);
        captureRingHasData_[readSlot] = false;
        if (!mappedOk) {
            return false;
        }
        outHasReadback = true;
    }
    return true;
}

bool D3D11Backend::DrainNextCaptureVideoRingPair(
    std::vector<uint8_t>& outVanillaRgba,
    std::vector<uint8_t>& outBwRgba,
    uint32_t& outWidth,
    uint32_t& outHeight
) {
    outWidth = 0u;
    outHeight = 0u;
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || captureRingWidth_ == 0u || captureRingHeight_ == 0u) {
        return false;
    }

    for (uint32_t step = 0u; step < kCaptureAsyncRingSize; ++step) {
        const uint32_t slot = (captureRingWriteSlot_ + step) % kCaptureAsyncRingSize;
        if (!captureRingHasData_[slot]) {
            continue;
        }
        const bool mappedOk = MapCaptureRingSlotLocked(slot, outVanillaRgba, outBwRgba);
        captureRingHasData_[slot] = false;
        if (!mappedOk) {
            return false;
        }
        outWidth = captureRingWidth_;
        outHeight = captureRingHeight_;
        return true;
    }
    return false;
}

void D3D11Backend::DrawCaptureStatusDotIfNeeded() noexcept {
    const Dx7CaptureConfig capCfg = GetEffectiveCaptureConfig();
    if (!capCfg.enabled || !backBufferRtv_ || swapChainWidth_ == 0u || swapChainHeight_ == 0u) {
        return;
    }
    const bool recording = captureController_.IsVideoRecording(capCfg);
    const bool vanillaPreview = captureController_.IsLiveVanillaPreview(capCfg);
    if (!recording && !vanillaPreview) {
        return;
    }

    constexpr uint32_t kDotSize = 10u;
    constexpr uint32_t kDotMargin = 12u;
    if (swapChainWidth_ < kDotSize || swapChainHeight_ < kDotSize) {
        return;
    }

    const uint32_t marginX = (swapChainWidth_ >= kDotSize + kDotMargin * 2u) ? kDotMargin : 2u;
    const uint32_t marginY = (swapChainHeight_ >= kDotSize + kDotMargin * 2u) ? kDotMargin : 2u;
    const uint32_t x0 = (swapChainWidth_ > kDotSize + marginX) ? (swapChainWidth_ - kDotSize - marginX) : 0u;
    const uint32_t y0 = (swapChainHeight_ > kDotSize + marginY) ? marginY : 0u;
    const RECT dotRect{
        static_cast<LONG>(x0),
        static_cast<LONG>(y0),
        static_cast<LONG>(x0 + kDotSize),
        static_cast<LONG>(y0 + kDotSize)
    };

    // Red for active recording (highest priority), amber for live F9 Vanilla preview.
    const float kRedDot[4] = {0.92f, 0.14f, 0.14f, 1.0f};
    const float kAmberDot[4] = {0.96f, 0.68f, 0.10f, 1.0f};
    const float* color = recording ? kRedDot : kAmberDot;
    (void)ClearSurfaceRects(
        backBufferRtv_,
        nullptr,
        swapChainWidth_,
        swapChainHeight_,
        &dotRect,
        1u,
        /*clearColor=*/true,
        color,
        /*clearDepth=*/false,
        1.0f,
        /*clearStencil=*/false,
        0u
    );
}

void D3D11Backend::SampleCaptureHelpTelemetry(CaptureHelpTelemetry& out) const noexcept {
    out = CaptureHelpTelemetry{};

    // 32-bit process virtual address space (VAS).
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        out.vasTotalBytes = static_cast<uint64_t>(ms.ullTotalVirtual);
        out.vasUsedBytes = (ms.ullTotalVirtual >= ms.ullAvailVirtual)
            ? static_cast<uint64_t>(ms.ullTotalVirtual - ms.ullAvailVirtual)
            : 0ull;
    }

    // Process RAM Working Set & Private Commit (exported by kernel32.dll; zero psapi.lib needed).
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (K32GetProcessMemoryInfo(
            GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
            sizeof(pmc))) {
        out.ramWorkingSetBytes = static_cast<uint64_t>(pmc.WorkingSetSize);
        out.ramPrivateBytes = static_cast<uint64_t>(pmc.PrivateUsage);
    }

    // Transient local GPU VRAM query (immediate SafeRelease so zero COM refs stay pinned on device_)
    // plus live D3D11 external texture & instanced mesh cache counters.
    std::lock_guard<std::recursive_mutex> lock(contextMutex_);
    if (device_ != nullptr) {
        IDXGIDevice* dxgiDevice = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIAdapter3* adapter3 = nullptr;
        if (SUCCEEDED(device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice))) &&
            dxgiDevice != nullptr) {
            if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter != nullptr) {
                if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) &&
                    adapter3 != nullptr) {
                    DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
                    if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(
                            0u,
                            DXGI_MEMORY_SEGMENT_GROUP_LOCAL,
                            &vmi))) {
                        out.vramUsedBytes = static_cast<uint64_t>(vmi.CurrentUsage);
                        out.vramBudgetBytes = static_cast<uint64_t>(vmi.Budget);
                        out.vramAvailable = (vmi.Budget > 0u);
                    }
                }
            }
        }
        SafeRelease(adapter3);
        SafeRelease(adapter);
        SafeRelease(dxgiDevice);
    }

    out.cachedTextures = assetManager_.GetCachedEntryCount();
    out.cachedMeshes = instancedMeshPass_.GetCachedMeshCount() + skinnedCharPass_.GetCachedMeshCount();
    out.cacheClears = stats_.assetCacheClears;
}

void D3D11Backend::ReleaseCaptureHelpOverlayTexture() noexcept {
    SafeRelease(captureHelpOverlaySrv_);
    SafeRelease(captureHelpOverlayTex_);
    captureHelpOverlayTargetHeight_ = 0u;
    captureHelpOverlayContentHash_ = 0u;
    captureHelpOverlayTexW_ = 0u;
    captureHelpOverlayTexH_ = 0u;
    captureHelpOverlayWasVisible_ = false;
    captureHelpOverlayLastSampleMs_ = 0u;
    captureHelpTelemetry_ = {};
}

bool D3D11Backend::EnsureCaptureHelpOverlayTexture(
    const Dx7CaptureConfig& cfg,
    uint32_t targetHeight,
    const CaptureHelpTelemetry* telemetry
) {
    const uint32_t quantizedHeight = std::clamp(targetHeight, 480u, 4320u);
    const CaptureHelpOverlayContent content = BuildCaptureHelpOverlayLines(cfg, telemetry);

    uint64_t contentHash = 14695981039346656037ull;
    auto hashBytes = [&](const void* ptr, size_t len) noexcept {
        const auto* bytes = static_cast<const uint8_t*>(ptr);
        for (size_t i = 0u; i < len; ++i) {
            contentHash ^= static_cast<uint64_t>(bytes[i]);
            contentHash *= 1099511628211ull;
        }
    };
    const int keys[5] = {
        cfg.helpKey,
        cfg.spawnVehicleKey,
        cfg.toggleVanillaKey,
        cfg.screenshotKey,
        cfg.videoKey,
    };
    for (int k : keys) {
        const uint32_t u = static_cast<uint32_t>(k);
        hashBytes(&u, sizeof(u));
    }
    const uint32_t telemetryLineCount = static_cast<uint32_t>(content.telemetryLines.size());
    hashBytes(&telemetryLineCount, sizeof(telemetryLineCount));
    for (const std::wstring& line : content.telemetryLines) {
        const uint32_t len = static_cast<uint32_t>(line.size());
        hashBytes(&len, sizeof(len));
        if (!line.empty()) {
            hashBytes(line.data(), line.size() * sizeof(wchar_t));
        }
    }

    if (captureHelpOverlayTex_ && captureHelpOverlaySrv_ &&
        captureHelpOverlayTargetHeight_ == quantizedHeight &&
        captureHelpOverlayContentHash_ == contentHash) {
        return true;
    }

    // Release only the cached GPU texture/SRV/metadata here so visibility and throttle timestamps
    // remain intact across periodic telemetry rebuilds while F1 stays held.
    auto releaseOverlayGpu = [&]() noexcept {
        SafeRelease(captureHelpOverlaySrv_);
        SafeRelease(captureHelpOverlayTex_);
        captureHelpOverlayTargetHeight_ = 0u;
        captureHelpOverlayContentHash_ = 0u;
        captureHelpOverlayTexW_ = 0u;
        captureHelpOverlayTexH_ = 0u;
    };
    releaseOverlayGpu();
    if (!device_) {
        return false;
    }

    const float scale = std::clamp(static_cast<float>(quantizedHeight) / 1080.0f, 0.70f, 2.25f);
    const int titleFontPx = std::clamp(static_cast<int>(std::lround(22.0f * scale)), 16, 52);
    const int keyFontPx = std::clamp(static_cast<int>(std::lround(17.0f * scale)), 13, 40);
    const int descFontPx = std::clamp(static_cast<int>(std::lround(17.0f * scale)), 13, 40);
    const int footerFontPx = std::clamp(static_cast<int>(std::lround(14.0f * scale)), 11, 34);

    HDC memDc = CreateCompatibleDC(nullptr);
    if (!memDc) {
        return false;
    }

    auto createUiFont = [](int px, int weight) -> HFONT {
        HFONT f = CreateFontW(
            -px,
            0,
            0,
            0,
            weight,
            FALSE,
            FALSE,
            FALSE,
            DEFAULT_CHARSET,
            OUT_TT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_SWISS,
            L"Segoe UI"
        );
        if (!f) {
            f = CreateFontW(
                -px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial"
            );
        }
        return f;
    };

    auto createMonoFont = [](int px, int weight) -> HFONT {
        HFONT f = CreateFontW(
            -px,
            0,
            0,
            0,
            weight,
            FALSE,
            FALSE,
            FALSE,
            DEFAULT_CHARSET,
            OUT_TT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY,
            FIXED_PITCH | FF_MODERN,
            L"Consolas"
        );
        if (!f) {
            f = CreateFontW(
                -px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
            );
        }
        if (!f) {
            f = CreateFontW(
                -px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial"
            );
        }
        return f;
    };

    HFONT titleFont = createUiFont(titleFontPx, FW_BOLD);
    HFONT keyFont = createUiFont(keyFontPx, FW_BOLD);
    HFONT descFont = createUiFont(descFontPx, FW_SEMIBOLD);
    HFONT telemetryFont = createMonoFont(footerFontPx, FW_NORMAL);
    HFONT footerFont = createUiFont(footerFontPx, FW_NORMAL);
    if (!titleFont || !keyFont || !descFont || !telemetryFont || !footerFont) {
        if (footerFont) DeleteObject(footerFont);
        if (telemetryFont) DeleteObject(telemetryFont);
        if (descFont) DeleteObject(descFont);
        if (keyFont) DeleteObject(keyFont);
        if (titleFont) DeleteObject(titleFont);
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ origFont = SelectObject(memDc, titleFont);
    auto measureText = [&](HFONT font, const std::wstring& text) -> SIZE {
        SIZE sz{};
        if (!text.empty()) {
            SelectObject(memDc, font);
            GetTextExtentPoint32W(memDc, text.c_str(), static_cast<int>(text.size()), &sz);
        }
        return sz;
    };

    const SIZE titleSz = measureText(titleFont, content.title);
    int maxKeyW = 0;
    int maxKeyH = 0;
    int maxDescW = 0;
    int maxDescH = 0;
    for (const auto& row : content.rows) {
        const SIZE kSz = measureText(keyFont, row.keyLabel);
        const SIZE dSz = measureText(descFont, row.description);
        maxKeyW = std::max(maxKeyW, static_cast<int>(kSz.cx));
        maxKeyH = std::max(maxKeyH, static_cast<int>(kSz.cy));
        maxDescW = std::max(maxDescW, static_cast<int>(dSz.cx));
        maxDescH = std::max(maxDescH, static_cast<int>(dSz.cy));
    }
    int maxTelemetryW = 0;
    int maxTelemetryH = 0;
    for (const auto& line : content.telemetryLines) {
        const SIZE tSz = measureText(telemetryFont, line);
        maxTelemetryW = std::max(maxTelemetryW, static_cast<int>(tSz.cx));
        maxTelemetryH = std::max(maxTelemetryH, static_cast<int>(tSz.cy));
    }
    const SIZE footerSz = measureText(footerFont, content.footer);

    const int outerPadX = std::max(18, static_cast<int>(std::lround(24.0f * scale)));
    const int outerPadY = std::max(14, static_cast<int>(std::lround(18.0f * scale)));
    const int badgePadX = std::max(8, static_cast<int>(std::lround(11.0f * scale)));
    const int badgePadY = std::max(3, static_cast<int>(std::lround(5.0f * scale)));
    const int keyColW = maxKeyW + badgePadX * 2;
    const int colGap = std::max(12, static_cast<int>(std::lround(16.0f * scale)));
    const int rowHeight = std::max(maxKeyH + badgePadY * 2, maxDescH + badgePadY * 2);
    const int rowGap = std::max(6, static_cast<int>(std::lround(8.0f * scale)));
    const int headerGap = std::max(10, static_cast<int>(std::lround(14.0f * scale)));
    const int footerGap = std::max(10, static_cast<int>(std::lround(14.0f * scale)));

    const int rowCount = static_cast<int>(content.rows.size());
    const int rowsTotalH = (rowCount > 0) ? (rowCount * rowHeight + (rowCount - 1) * rowGap) : 0;

    const int telemetryCount = static_cast<int>(content.telemetryLines.size());
    const bool hasTelemetry = (telemetryCount > 0);
    const int telemetryLineGap = std::max(3, static_cast<int>(std::lround(4.0f * scale)));
    const int telemetryLineH = std::max(maxTelemetryH, footerFontPx);
    const int telemetrySectionGap = hasTelemetry ? footerGap : 0;
    const int telemetryTotalH = hasTelemetry
        ? (telemetryCount * telemetryLineH + (telemetryCount - 1) * telemetryLineGap)
        : 0;

    const int innerW = std::max({
        static_cast<int>(titleSz.cx),
        keyColW + colGap + maxDescW,
        maxTelemetryW,
        static_cast<int>(footerSz.cx),
    });
    const int texW = std::max(200, innerW + outerPadX * 2);
    const int texH = std::max(
        120,
        outerPadY + static_cast<int>(titleSz.cy) + headerGap + rowsTotalH +
            telemetrySectionGap + telemetryTotalH + footerGap +
            static_cast<int>(footerSz.cy) + outerPadY
    );

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = texW;
    bmi.bmiHeader.biHeight = -texH; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0u);
    if (!dib || !dibBits) {
        SelectObject(memDc, origFont);
        DeleteObject(footerFont);
        DeleteObject(telemetryFont);
        DeleteObject(descFont);
        DeleteObject(keyFont);
        DeleteObject(titleFont);
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ origBmp = SelectObject(memDc, dib);
    const size_t pixelCount = static_cast<size_t>(texW) * static_cast<size_t>(texH);
    const size_t dibByteSize = pixelCount * 4u;

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(255, 255, 255));

    const int titleY = outerPadY;
    const int rowsStartY = titleY + static_cast<int>(titleSz.cy) + headerGap;
    const int topDividerY = titleY + static_cast<int>(titleSz.cy) + headerGap / 2;
    const int telemetryDividerY = hasTelemetry ? (rowsStartY + rowsTotalH + telemetrySectionGap / 2) : -1000;
    const int telemetryStartY = rowsStartY + rowsTotalH + telemetrySectionGap;
    const int bottomDividerY = telemetryStartY + telemetryTotalH + footerGap / 2;
    const int footerY = telemetryStartY + telemetryTotalH + footerGap;

    std::vector<RECT> badgeRects;
    badgeRects.reserve(content.rows.size());
    for (int i = 0; i < rowCount; ++i) {
        const int ry = rowsStartY + i * (rowHeight + rowGap);
        badgeRects.push_back(RECT{outerPadX, ry, outerPadX + keyColW, ry + rowHeight});
    }

    auto extractCoverage = [&](std::vector<uint8_t>& outCov) {
        GdiFlush();
        outCov.resize(pixelCount);
        const auto* bgra = static_cast<const uint8_t*>(dibBits);
        for (size_t idx = 0u; idx < pixelCount; ++idx) {
            const uint8_t b = bgra[idx * 4u + 0u];
            const uint8_t g = bgra[idx * 4u + 1u];
            const uint8_t r = bgra[idx * 4u + 2u];
            outCov[idx] = std::max({r, g, b});
        }
    };

    // Pass 1: Header title + key badge labels (warm tactical amber).
    std::memset(dibBits, 0, dibByteSize);
    SelectObject(memDc, titleFont);
    RECT titleRc{outerPadX, titleY, texW - outerPadX, titleY + static_cast<int>(titleSz.cy) + 2};
    DrawTextW(
        memDc,
        content.title.c_str(),
        static_cast<int>(content.title.size()),
        &titleRc,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX
    );
    SelectObject(memDc, keyFont);
    for (int i = 0; i < rowCount; ++i) {
        RECT keyRc = badgeRects[static_cast<size_t>(i)];
        DrawTextW(
            memDc,
            content.rows[static_cast<size_t>(i)].keyLabel.c_str(),
            static_cast<int>(content.rows[static_cast<size_t>(i)].keyLabel.size()),
            &keyRc,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX
        );
    }
    std::vector<uint8_t> amberCov;
    extractCoverage(amberCov);

    // Pass 2: Hotkey descriptions + live monospace telemetry lines (crisp off-white).
    std::memset(dibBits, 0, dibByteSize);
    SelectObject(memDc, descFont);
    for (int i = 0; i < rowCount; ++i) {
        const int ry = rowsStartY + i * (rowHeight + rowGap);
        RECT descRc{outerPadX + keyColW + colGap, ry, texW - outerPadX, ry + rowHeight};
        DrawTextW(
            memDc,
            content.rows[static_cast<size_t>(i)].description.c_str(),
            static_cast<int>(content.rows[static_cast<size_t>(i)].description.size()),
            &descRc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX
        );
    }
    if (hasTelemetry) {
        SelectObject(memDc, telemetryFont);
        for (int i = 0; i < telemetryCount; ++i) {
            const int ty = telemetryStartY + i * (telemetryLineH + telemetryLineGap);
            RECT telRc{outerPadX, ty, texW - outerPadX, ty + telemetryLineH};
            DrawTextW(
                memDc,
                content.telemetryLines[static_cast<size_t>(i)].c_str(),
                static_cast<int>(content.telemetryLines[static_cast<size_t>(i)].size()),
                &telRc,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX
            );
        }
    }
    std::vector<uint8_t> whiteCov;
    extractCoverage(whiteCov);

    // Pass 3: Footer note (muted slate).
    std::memset(dibBits, 0, dibByteSize);
    SelectObject(memDc, footerFont);
    RECT footerRc{outerPadX, footerY, texW - outerPadX, footerY + static_cast<int>(footerSz.cy) + 2};
    DrawTextW(
        memDc,
        content.footer.c_str(),
        static_cast<int>(content.footer.size()),
        &footerRc,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX
    );
    std::vector<uint8_t> footerCov;
    extractCoverage(footerCov);

    SelectObject(memDc, origBmp);
    SelectObject(memDc, origFont);
    DeleteObject(dib);
    DeleteObject(footerFont);
    DeleteObject(telemetryFont);
    DeleteObject(descFont);
    DeleteObject(keyFont);
    DeleteObject(titleFont);
    DeleteDC(memDc);

    std::vector<uint8_t> rgba(pixelCount * 4u, 0u);
    const float radius = std::max(6.0f, 8.0f * scale);
    const float borderPx = std::max(1.0f, std::round(1.35f * scale));
    const float badgeRadius = std::max(3.0f, 4.0f * scale);
    const float badgeBorderPx = std::max(1.0f, std::round(1.0f * scale));
    const int dividerHalfH = (scale >= 1.5f) ? 1 : 0;
    const int shadowOff = std::max(1, static_cast<int>(std::lround(1.4f * scale)));
    const float halfW = 0.5f * static_cast<float>(texW);
    const float halfH = 0.5f * static_cast<float>(texH);

    auto blendOver = [](float dst[4], const float src[4]) noexcept {
        const float sa = std::clamp(src[3], 0.0f, 1.0f);
        const float da = std::clamp(dst[3], 0.0f, 1.0f);
        const float outA = sa + da * (1.0f - sa);
        if (outA <= 1.0e-5f) {
            dst[0] = dst[1] = dst[2] = dst[3] = 0.0f;
            return;
        }
        const float invOutA = 1.0f / outA;
        dst[0] = (src[0] * sa + dst[0] * da * (1.0f - sa)) * invOutA;
        dst[1] = (src[1] * sa + dst[1] * da * (1.0f - sa)) * invOutA;
        dst[2] = (src[2] * sa + dst[2] * da * (1.0f - sa)) * invOutA;
        dst[3] = outA;
    };

    auto roundedRectSdf = [](float px, float py, float cx, float cy, float hw, float hh, float r) noexcept -> float {
        const float qx = std::fabs(px - cx) - (hw - r);
        const float qy = std::fabs(py - cy) - (hh - r);
        const float ox = std::max(qx, 0.0f);
        const float oy = std::max(qy, 0.0f);
        return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
    };

    for (int y = 0; y < texH; ++y) {
        const RECT* activeBadge = nullptr;
        for (const RECT& rc : badgeRects) {
            if (y >= rc.top - 1 && y <= rc.bottom + 1) {
                activeBadge = &rc;
                break;
            }
        }
        const bool onDividerY =
            (std::abs(y - topDividerY) <= dividerHalfH) ||
            (hasTelemetry && std::abs(y - telemetryDividerY) <= dividerHalfH) ||
            (std::abs(y - bottomDividerY) <= dividerHalfH);

        for (int x = 0; x < texW; ++x) {
            const float fx = static_cast<float>(x) + 0.5f;
            const float fy = static_cast<float>(y) + 0.5f;
            const float dist = roundedRectSdf(fx, fy, halfW, halfH, halfW - 1.0f, halfH - 1.0f, radius);

            float out[4] = {0.0f, 0.0f, 0.0f, 0.0f};

            // 1. Dark military translucent plaque + warm hairline border.
            const float plaqueCov = std::clamp(0.5f - dist, 0.0f, 1.0f);
            if (plaqueCov > 0.0f) {
                const float bg[4] = {10.0f / 255.0f, 14.0f / 255.0f, 19.0f / 255.0f, 0.86f * plaqueCov};
                blendOver(out, bg);
                if (dist > -borderPx - 0.5f) {
                    const float innerEdge = std::clamp(dist + borderPx + 0.5f, 0.0f, 1.0f);
                    const float brd[4] = {228.0f / 255.0f, 198.0f / 255.0f, 128.0f / 255.0f, plaqueCov * innerEdge * 0.58f};
                    blendOver(out, brd);
                }

                // 2. Subtle horizontal header/telemetry/footer hairline dividers.
                if (onDividerY && x >= outerPadX && x < texW - outerPadX) {
                    const float div[4] = {228.0f / 255.0f, 198.0f / 255.0f, 128.0f / 255.0f, 0.30f * plaqueCov};
                    blendOver(out, div);
                }

                // 3. Key badge pill behind column 1 labels.
                if (activeBadge && x >= activeBadge->left - 1 && x <= activeBadge->right + 1) {
                    const float bcx = 0.5f * static_cast<float>(activeBadge->left + activeBadge->right);
                    const float bcy = 0.5f * static_cast<float>(activeBadge->top + activeBadge->bottom);
                    const float bhw = 0.5f * static_cast<float>(activeBadge->right - activeBadge->left);
                    const float bhh = 0.5f * static_cast<float>(activeBadge->bottom - activeBadge->top);
                    const float bDist = roundedRectSdf(fx, fy, bcx, bcy, bhw, bhh, badgeRadius);
                    const float bCov = std::clamp(0.5f - bDist, 0.0f, 1.0f);
                    if (bCov > 0.0f) {
                        const float pill[4] = {30.0f / 255.0f, 38.0f / 255.0f, 47.0f / 255.0f, 0.90f * bCov};
                        blendOver(out, pill);
                        if (bDist > -badgeBorderPx - 0.5f) {
                            const float bEdge = std::clamp(bDist + badgeBorderPx + 0.5f, 0.0f, 1.0f);
                            const float bBrd[4] = {228.0f / 255.0f, 198.0f / 255.0f, 128.0f / 255.0f, bCov * bEdge * 0.45f};
                            blendOver(out, bBrd);
                        }
                    }
                }
            }

            // 4. Soft dark drop-shadow behind all glyphs.
            uint8_t maxShadowByte = 0u;
            for (int sy = -1; sy <= 1; ++sy) {
                const int yy = y - shadowOff + sy;
                if (yy < 0 || yy >= texH) continue;
                const size_t rowBase = static_cast<size_t>(yy) * static_cast<size_t>(texW);
                for (int sx = -1; sx <= 1; ++sx) {
                    const int xx = x - shadowOff + sx;
                    if (xx < 0 || xx >= texW) continue;
                    const size_t sIdx = rowBase + static_cast<size_t>(xx);
                    const uint8_t m = std::max({amberCov[sIdx], whiteCov[sIdx], footerCov[sIdx]});
                    if (m > maxShadowByte) maxShadowByte = m;
                }
            }
            if (maxShadowByte > 0u) {
                const float shCov = static_cast<float>(maxShadowByte) / 255.0f;
                const float sh[4] = {3.0f / 255.0f, 5.0f / 255.0f, 7.0f / 255.0f, 0.85f * shCov};
                blendOver(out, sh);
            }

            // 5. Crisp foreground glyphs (amber title/keys, off-white descriptions/telemetry, muted footer).
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(texW) + static_cast<size_t>(x);
            if (footerCov[idx] > 0u) {
                const float fg[4] = {184.0f / 255.0f, 194.0f / 255.0f, 206.0f / 255.0f, static_cast<float>(footerCov[idx]) / 255.0f};
                blendOver(out, fg);
            }
            if (whiteCov[idx] > 0u) {
                const float fg[4] = {238.0f / 255.0f, 243.0f / 255.0f, 248.0f / 255.0f, static_cast<float>(whiteCov[idx]) / 255.0f};
                blendOver(out, fg);
            }
            if (amberCov[idx] > 0u) {
                const float fg[4] = {248.0f / 255.0f, 224.0f / 255.0f, 156.0f / 255.0f, static_cast<float>(amberCov[idx]) / 255.0f};
                blendOver(out, fg);
            }

            const size_t dstIdx = idx * 4u;
            rgba[dstIdx + 0u] = static_cast<uint8_t>(std::lround(std::clamp(out[0], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 1u] = static_cast<uint8_t>(std::lround(std::clamp(out[1], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 2u] = static_cast<uint8_t>(std::lround(std::clamp(out[2], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 3u] = static_cast<uint8_t>(std::lround(std::clamp(out[3], 0.0f, 1.0f) * 255.0f));
        }
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = static_cast<UINT>(texW);
    texDesc.Height = static_cast<UINT>(texH);
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = 1u;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1u;
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = rgba.data();
    initData.SysMemPitch = static_cast<UINT>(texW) * 4u;

    HRESULT hr = device_->CreateTexture2D(&texDesc, &initData, &captureHelpOverlayTex_);
    if (FAILED(hr) || !captureHelpOverlayTex_) {
        CheckDeviceRemoved(hr);
        return false;
    }

    hr = device_->CreateShaderResourceView(captureHelpOverlayTex_, nullptr, &captureHelpOverlaySrv_);
    if (FAILED(hr) || !captureHelpOverlaySrv_) {
        CheckDeviceRemoved(hr);
        releaseOverlayGpu();
        return false;
    }

    captureHelpOverlayTargetHeight_ = quantizedHeight;
    captureHelpOverlayContentHash_ = contentHash;
    captureHelpOverlayTexW_ = static_cast<uint32_t>(texW);
    captureHelpOverlayTexH_ = static_cast<uint32_t>(texH);
    return true;
}

void D3D11Backend::DrawCaptureHelpOverlayIfNeeded() noexcept {
    try {
        const Dx7CaptureConfig capCfg = GetEffectiveCaptureConfig();
        if (!captureController_.IsHelpOverlayVisible(capCfg)) {
            captureHelpOverlayWasVisible_ = false;
            return;
        }
        if (!IsInitialized() || IsDeviceLost() || !backBufferRtv_ ||
            !presentVs_ || !pauseBannerPs_ || !presentCb_ || !pauseBannerCb_ ||
            !presentRs_ || !presentDss_ || !pauseBannerBs_ || !linearSampler_ ||
            swapChainWidth_ == 0u || swapChainHeight_ == 0u) {
            return;
        }

        const uint64_t nowMs = GetTickCount64();
        if (ShouldRefreshCaptureTelemetry(
                captureHelpOverlayWasVisible_,
                captureHelpOverlayLastSampleMs_,
                nowMs,
                500u)) {
            SampleCaptureHelpTelemetry(captureHelpTelemetry_);
            captureHelpOverlayLastSampleMs_ = nowMs;
            captureHelpOverlayWasVisible_ = true;
        }

        if (!EnsureCaptureHelpOverlayTexture(capCfg, swapChainHeight_, &captureHelpTelemetry_) ||
            !captureHelpOverlaySrv_) {
            return;
        }

        const float maxW = std::max(1.0f, static_cast<float>(swapChainWidth_) * 0.92f);
        const float maxH = std::max(1.0f, static_cast<float>(swapChainHeight_) * 0.92f);
        float drawW = static_cast<float>(captureHelpOverlayTexW_);
        float drawH = static_cast<float>(captureHelpOverlayTexH_);
        if (drawW > maxW || drawH > maxH) {
            const float fit = std::min(maxW / drawW, maxH / drawH);
            drawW = std::max(1.0f, std::floor(drawW * fit));
            drawH = std::max(1.0f, std::floor(drawH * fit));
        }
        const float vpX = std::floor(0.5f * (static_cast<float>(swapChainWidth_) - drawW));
        const float vpY = std::floor(0.5f * (static_cast<float>(swapChainHeight_) - drawH));

        const PresentConstantData uvCb{0.0f, 0.0f, 1.0f, 1.0f};
        const PauseBannerConstantData alphaCb{1.0f, 0.0f, 0.0f, 0.0f};
        context_->UpdateSubresource(presentCb_, 0u, nullptr, &uvCb, 0u, 0u);
        context_->UpdateSubresource(pauseBannerCb_, 0u, nullptr, &alphaCb, 0u, 0u);

        D3D11_VIEWPORT vp{};
        vp.TopLeftX = vpX;
        vp.TopLeftY = vpY;
        vp.Width = drawW;
        vp.Height = drawH;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;

        const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        context_->OMSetRenderTargets(1u, &backBufferRtv_, nullptr);
        context_->RSSetViewports(1u, &vp);
        context_->RSSetState(presentRs_);
        context_->OMSetDepthStencilState(presentDss_, 0u);
        context_->OMSetBlendState(pauseBannerBs_, blendFactor, 0xFFFFFFFFu);
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(presentVs_, nullptr, 0u);
        context_->VSSetConstantBuffers(0u, 1u, &presentCb_);
        context_->PSSetShader(pauseBannerPs_, nullptr, 0u);
        context_->PSSetConstantBuffers(1u, 1u, &pauseBannerCb_);
        context_->PSSetSamplers(0u, 1u, &linearSampler_);
        context_->PSSetShaderResources(0u, 1u, &captureHelpOverlaySrv_);

        context_->Draw(3u, 0u);

        ID3D11Buffer* nullCb = nullptr;
        context_->PSSetConstantBuffers(1u, 1u, &nullCb);
        UnbindPipelineViews();
    } catch (...) {
        // Never allow exceptions across noexcept presentation boundary.
    }
}
#endif // BW_ENABLE_CAPTURE_AB

void D3D11Backend::PacePresentFrame(int maxFps) noexcept {
    std::lock_guard<std::mutex> lock(pacerMutex_);
    if (maxFps <= 0) {
        pacerLastTargetTick_ = 0;
        return;
    }

    if (pacerQpcFreq_ <= 0) {
        LARGE_INTEGER freq{};
        if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
            return;
        }
        pacerQpcFreq_ = freq.QuadPart;
    }

    LARGE_INTEGER now{};
    if (!QueryPerformanceCounter(&now)) {
        return;
    }

    const FramePacerStep step = ComputeFramePacerStep(
        now.QuadPart,
        pacerLastTargetTick_,
        pacerQpcFreq_,
        maxFps,
        2
    );
    pacerLastTargetTick_ = step.nextTargetTick;
    if (!step.shouldWait) {
        return;
    }

    if (step.sleepMs > 0u) {
        Sleep(step.sleepMs);
    }

    const int64_t yieldThresholdTicks = std::max<int64_t>(1, pacerQpcFreq_ / 1000);
    while (true) {
        LARGE_INTEGER cur{};
        if (!QueryPerformanceCounter(&cur)) {
            break;
        }
        const int64_t left = step.nextTargetTick - cur.QuadPart;
        if (left <= 0) {
            break;
        }
        if (left > yieldThresholdTicks) {
            SwitchToThread();
        } else {
            YieldProcessor();
        }
    }
}

void D3D11Backend::CheckDeviceRemoved(HRESULT hr) noexcept {
    if (IsDeviceRemovedHr(hr)) {
        deviceLost_.store(true, std::memory_order_release);
        SetBridgeCsmReady(false);
        BW_LOG_ERROR("D3D11 device lost/removed (hr=0x%08X)", static_cast<unsigned>(hr));
    }
}

bool D3D11Backend::CreateDeviceAndContext(const D3D11BackendOptions& options) {
    static constexpr D3D_FEATURE_LEVEL kFeatureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    static constexpr D3D_FEATURE_LEVEL kFeatureLevel100Only[] = {
        D3D_FEATURE_LEVEL_10_0,
    };

    const D3D_FEATURE_LEVEL* const requestedLevels =
        options.forceFeatureLevel100 ? kFeatureLevel100Only : kFeatureLevels;
    const UINT requestedCount = options.forceFeatureLevel100
        ? 1u
        : static_cast<UINT>(sizeof(kFeatureLevels) / sizeof(kFeatureLevels[0]));

    auto tryCreate = [&](D3D_DRIVER_TYPE driverType, UINT flags) -> HRESULT {
        D3D_FEATURE_LEVEL createdFl = D3D_FEATURE_LEVEL_11_0;
        HRESULT hr = D3D11CreateDevice(
            nullptr,
            driverType,
            nullptr,
            flags,
            requestedLevels,
            requestedCount,
            D3D11_SDK_VERSION,
            &device_,
            &createdFl,
            &context_
        );
        // On older runtimes without FL 11.1 support, E_INVALIDARG may be returned for the 11.1 entry.
        if (hr == E_INVALIDARG && !options.forceFeatureLevel100) {
            hr = D3D11CreateDevice(
                nullptr,
                driverType,
                nullptr,
                flags,
                kFeatureLevels + 1,
                static_cast<UINT>((sizeof(kFeatureLevels) / sizeof(kFeatureLevels[0])) - 1),
                D3D11_SDK_VERSION,
                &device_,
                &createdFl,
                &context_
            );
        }
        if (SUCCEEDED(hr)) {
            driverType_ = driverType;
            featureLevel_ = createdFl;
            debugLayerActive_ = (flags & D3D11_CREATE_DEVICE_DEBUG) != 0u;
        }
        return hr;
    };

    const UINT baseFlags = 0u;
    const UINT requestedFlags = options.debugLayer ? (baseFlags | D3D11_CREATE_DEVICE_DEBUG) : baseFlags;

    auto createWithDebugFallback = [&](D3D_DRIVER_TYPE dt) -> HRESULT {
        HRESULT hr = tryCreate(dt, requestedFlags);
        if (FAILED(hr) && options.debugLayer) {
            BW_LOG_WARN(
                "D3D11CreateDevice(%s) with DebugLayer failed (hr=0x%08X); retrying without debug layer",
                DriverTypeToString(dt),
                static_cast<unsigned>(hr)
            );
            hr = tryCreate(dt, baseFlags);
        }
        return hr;
    };

    HRESULT hr = E_FAIL;
    if (options.forceWarp) {
        hr = createWithDebugFallback(D3D_DRIVER_TYPE_WARP);
    } else {
        hr = createWithDebugFallback(D3D_DRIVER_TYPE_HARDWARE);
        if (FAILED(hr)) {
            BW_LOG_WARN(
                "D3D11CreateDevice(HARDWARE) failed (hr=0x%08X); falling back to WARP",
                static_cast<unsigned>(hr)
            );
            hr = createWithDebugFallback(D3D_DRIVER_TYPE_WARP);
        }
    }

    if (FAILED(hr) || !device_ || !context_) {
        BW_LOG_ERROR("D3D11CreateDevice failed completely (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // Defense-in-depth: enable D3D11 driver-level multithread protection in addition to contextMutex_.
    ID3D10Multithread* multithread = nullptr;
    if (SUCCEEDED(device_->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void**>(&multithread))) &&
        multithread != nullptr) {
        multithread->SetMultithreadProtected(TRUE);
        multithreadProtected_ = (multithread->GetMultithreadProtected() != FALSE);
        SafeRelease(multithread);
    } else if (SUCCEEDED(context_->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void**>(&multithread))) &&
               multithread != nullptr) {
        multithread->SetMultithreadProtected(TRUE);
        multithreadProtected_ = (multithread->GetMultithreadProtected() != FALSE);
        SafeRelease(multithread);
    } else {
        multithreadProtected_ = false;
        BW_LOG_WARN("ID3D10Multithread not supported on D3D11 device; relying on contextMutex_ serialization");
    }

    // Retrieve the parent IDXGIFactory and adapter description from the created device.
    IDXGIDevice* dxgiDevice = nullptr;
    hr = device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice));
    if (FAILED(hr) || !dxgiDevice) {
        BW_LOG_ERROR("ID3D11Device::QueryInterface(IDXGIDevice) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    ScopedComRelease<IDXGIDevice> dxgiDeviceGuard(dxgiDevice);

    IDXGIAdapter* adapter = nullptr;
    hr = dxgiDevice->GetAdapter(&adapter);
    if (FAILED(hr) || !adapter) {
        BW_LOG_ERROR("IDXGIDevice::GetAdapter failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    ScopedComRelease<IDXGIAdapter> adapterGuard(adapter);

    DXGI_ADAPTER_DESC adapterDesc{};
    if (SUCCEEDED(adapter->GetDesc(&adapterDesc))) {
        adapterName_ = SanitizeAdapterName(adapterDesc.Description);
    } else {
        adapterName_ = "Unknown Adapter";
    }

    hr = adapter->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&dxgiFactory_));
    if (FAILED(hr) || !dxgiFactory_) {
        BW_LOG_ERROR("IDXGIAdapter::GetParent(IDXGIFactory) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    return true;
}

bool D3D11Backend::CreatePresentPipeline() {
    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;

    if (!CompileShaderBlob(kPresentHlslSource, "bw_dx7_present.hlsl", "VSMain", "vs_4_0", &vsBlob)) {
        return false;
    }
    if (!CompileShaderBlob(kPresentHlslSource, "bw_dx7_present.hlsl", "PSMain", "ps_4_0", &psBlob)) {
        SafeRelease(vsBlob);
        return false;
    }

    HRESULT hr = device_->CreateVertexShader(
        vsBlob->GetBufferPointer(),
        vsBlob->GetBufferSize(),
        nullptr,
        &presentVs_
    );
    SafeRelease(vsBlob);
    if (FAILED(hr) || !presentVs_) {
        SafeRelease(psBlob);
        BW_LOG_ERROR("CreateVertexShader failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(
        psBlob->GetBufferPointer(),
        psBlob->GetBufferSize(),
        nullptr,
        &presentPs_
    );
    SafeRelease(psBlob);
    if (FAILED(hr) || !presentPs_) {
        BW_LOG_ERROR("CreatePixelShader failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(PresentConstantData);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = device_->CreateBuffer(&cbDesc, nullptr, &presentCb_);
    if (FAILED(hr) || !presentCb_) {
        BW_LOG_ERROR("CreateBuffer(PresentCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device_->CreateSamplerState(&sampDesc, &pointSampler_);
    if (FAILED(hr) || !pointSampler_) {
        BW_LOG_ERROR("CreateSamplerState(point) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    hr = device_->CreateSamplerState(&sampDesc, &linearSampler_);
    if (FAILED(hr) || !linearSampler_) {
        BW_LOG_ERROR("CreateSamplerState(linear) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = FALSE;
    rsDesc.ScissorEnable = FALSE;
    hr = device_->CreateRasterizerState(&rsDesc, &presentRs_);
    if (FAILED(hr) || !presentRs_) {
        BW_LOG_ERROR("CreateRasterizerState(present) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dssDesc{};
    dssDesc.DepthEnable = FALSE;
    dssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dssDesc.StencilEnable = FALSE;
    hr = device_->CreateDepthStencilState(&dssDesc, &presentDss_);
    if (FAILED(hr) || !presentDss_) {
        BW_LOG_ERROR("CreateDepthStencilState(present) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BLEND_DESC bsDesc{};
    bsDesc.RenderTarget[0].BlendEnable = FALSE;
    bsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device_->CreateBlendState(&bsDesc, &presentBs_);
    if (FAILED(hr) || !presentBs_) {
        BW_LOG_ERROR("CreateBlendState(present) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // Sub-rect clear shader & state objects (base D3D11.0).
    ID3DBlob* clearVsBlob = nullptr;
    ID3DBlob* clearPsBlob = nullptr;
    if (!CompileShaderBlob(kClearHlslSource, "bw_dx7_clear.hlsl", "ClearVSMain", "vs_4_0", &clearVsBlob)) {
        return false;
    }
    if (!CompileShaderBlob(kClearHlslSource, "bw_dx7_clear.hlsl", "ClearPSMain", "ps_4_0", &clearPsBlob)) {
        SafeRelease(clearVsBlob);
        return false;
    }

    hr = device_->CreateVertexShader(
        clearVsBlob->GetBufferPointer(),
        clearVsBlob->GetBufferSize(),
        nullptr,
        &clearVs_
    );
    SafeRelease(clearVsBlob);
    if (FAILED(hr) || !clearVs_) {
        SafeRelease(clearPsBlob);
        BW_LOG_ERROR("CreateVertexShader(clear) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(
        clearPsBlob->GetBufferPointer(),
        clearPsBlob->GetBufferSize(),
        nullptr,
        &clearPs_
    );
    SafeRelease(clearPsBlob);
    if (FAILED(hr) || !clearPs_) {
        BW_LOG_ERROR("CreatePixelShader(clear) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BUFFER_DESC clearCbDesc{};
    clearCbDesc.ByteWidth = sizeof(ClearConstantData);
    clearCbDesc.Usage = D3D11_USAGE_DEFAULT;
    clearCbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = device_->CreateBuffer(&clearCbDesc, nullptr, &clearCb_);
    if (FAILED(hr) || !clearCb_) {
        BW_LOG_ERROR("CreateBuffer(ClearCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BLEND_DESC noColorBsDesc{};
    noColorBsDesc.RenderTarget[0].BlendEnable = FALSE;
    noColorBsDesc.RenderTarget[0].RenderTargetWriteMask = 0u;
    hr = device_->CreateBlendState(&noColorBsDesc, &clearNoColorBs_);
    if (FAILED(hr) || !clearNoColorBs_) {
        BW_LOG_ERROR("CreateBlendState(clearNoColor) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC clearDepthDssDesc{};
    clearDepthDssDesc.DepthEnable = TRUE;
    clearDepthDssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    clearDepthDssDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
    clearDepthDssDesc.StencilEnable = FALSE;
    hr = device_->CreateDepthStencilState(&clearDepthDssDesc, &clearDepthDss_);
    if (FAILED(hr) || !clearDepthDss_) {
        BW_LOG_ERROR("CreateDepthStencilState(clearDepth) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // Pulsing PAUSE / ПАУЗА TopCenter banner pixel shader & alpha blend state (base D3D11.0).
    ID3DBlob* pauseBannerPsBlob = nullptr;
    if (!CompileShaderBlob(kPresentHlslSource, "bw_dx7_present.hlsl", "PSPauseBanner", "ps_4_0", &pauseBannerPsBlob)) {
        return false;
    }
    hr = device_->CreatePixelShader(
        pauseBannerPsBlob->GetBufferPointer(),
        pauseBannerPsBlob->GetBufferSize(),
        nullptr,
        &pauseBannerPs_
    );
    SafeRelease(pauseBannerPsBlob);
    if (FAILED(hr) || !pauseBannerPs_) {
        BW_LOG_ERROR("CreatePixelShader(pauseBanner) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BUFFER_DESC bannerCbDesc{};
    bannerCbDesc.ByteWidth = sizeof(PauseBannerConstantData);
    bannerCbDesc.Usage = D3D11_USAGE_DEFAULT;
    bannerCbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = device_->CreateBuffer(&bannerCbDesc, nullptr, &pauseBannerCb_);
    if (FAILED(hr) || !pauseBannerCb_) {
        BW_LOG_ERROR("CreateBuffer(PauseBannerCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BLEND_DESC bannerBsDesc{};
    bannerBsDesc.RenderTarget[0].BlendEnable = TRUE;
    bannerBsDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bannerBsDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bannerBsDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bannerBsDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bannerBsDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bannerBsDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bannerBsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device_->CreateBlendState(&bannerBsDesc, &pauseBannerBs_);
    if (FAILED(hr) || !pauseBannerBs_) {
        BW_LOG_ERROR("CreateBlendState(pauseBanner) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    return true;
}

void D3D11Backend::ReleasePauseBannerTexture() noexcept {
    SafeRelease(pauseBannerSrv_);
    SafeRelease(pauseBannerTex_);
    pauseBannerLang_ = 0xFFFFFFFFu;
    pauseBannerTargetHeight_ = 0u;
    pauseBannerTexW_ = 0u;
    pauseBannerTexH_ = 0u;
}

void D3D11Backend::ReleasePresentPipeline() {
    ReleasePauseBannerTexture();
    pauseBannerWasActive_ = false;
    pauseBannerStartTick_ = 0;
    SafeRelease(pauseBannerBs_);
    SafeRelease(pauseBannerCb_);
    SafeRelease(pauseBannerPs_);
    SafeRelease(clearDepthDss_);
    SafeRelease(clearNoColorBs_);
    SafeRelease(clearCb_);
    SafeRelease(clearPs_);
    SafeRelease(clearVs_);
    SafeRelease(presentBs_);
    SafeRelease(presentDss_);
    SafeRelease(presentRs_);
    SafeRelease(linearSampler_);
    SafeRelease(pointSampler_);
    SafeRelease(presentCb_);
    SafeRelease(presentPs_);
    SafeRelease(presentVs_);
}

bool D3D11Backend::CreateFfpPipeline() {
    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;

    if (!CompileShaderBlob(kFfpHlslSource, "bw_dx7_ffp.hlsl", "FfpVSMain", "vs_4_0", &vsBlob)) {
        return false;
    }
    const bool supportsPs41 = (featureLevel_ >= D3D_FEATURE_LEVEL_10_1);
    static constexpr D3D_SHADER_MACRO kFallback100Defines[] = {
        {"BW_NO_TEX2DARRAY_CMP", "1"},
        {nullptr, nullptr},
    };
    if (!CompileShaderBlob(
            kFfpHlslSource,
            "bw_dx7_ffp.hlsl",
            "FfpPSMain",
            supportsPs41 ? "ps_4_1" : "ps_4_0",
            &psBlob,
            supportsPs41 ? nullptr : kFallback100Defines)) {
        SafeRelease(vsBlob);
        return false;
    }

    HRESULT hr = device_->CreateVertexShader(
        vsBlob->GetBufferPointer(),
        vsBlob->GetBufferSize(),
        nullptr,
        &ffpVs_
    );
    if (FAILED(hr) || !ffpVs_) {
        SafeRelease(vsBlob);
        SafeRelease(psBlob);
        BW_LOG_ERROR("CreateVertexShader(FFP) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreateInputLayout(
        kNormalizedFfpInputElements,
        kNormalizedFfpInputElementCount,
        vsBlob->GetBufferPointer(),
        vsBlob->GetBufferSize(),
        &ffpInputLayout_
    );
    SafeRelease(vsBlob);
    if (FAILED(hr) || !ffpInputLayout_) {
        SafeRelease(psBlob);
        BW_LOG_ERROR("CreateInputLayout(FFP) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(
        psBlob->GetBufferPointer(),
        psBlob->GetBufferSize(),
        nullptr,
        &ffpPs_
    );
    SafeRelease(psBlob);
    if (FAILED(hr) || !ffpPs_) {
        BW_LOG_ERROR("CreatePixelShader(FFP) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // Stage 6 Clean-Room PBR Pixel Shader (optional companion PS; reuses FfpVSMain).
    {
        static constexpr D3D_SHADER_MACRO kPbrDefinesFl101[] = {
            {"BW_PBR_PIXEL_SHADER", "1"},
            {nullptr, nullptr},
        };
        static constexpr D3D_SHADER_MACRO kPbrDefinesFl100[] = {
            {"BW_PBR_PIXEL_SHADER", "1"},
            {"BW_NO_TEX2DARRAY_CMP", "1"},
            {nullptr, nullptr},
        };
        ID3DBlob* pbrPsBlob = nullptr;
        if (CompileShaderBlob(
                kFfpHlslSource,
                "bw_dx7_ffp.hlsl",
                "PbrPSMain",
                supportsPs41 ? "ps_4_1" : "ps_4_0",
                &pbrPsBlob,
                supportsPs41 ? kPbrDefinesFl101 : kPbrDefinesFl100)) {
            const HRESULT pbrHr = device_->CreatePixelShader(
                pbrPsBlob->GetBufferPointer(),
                pbrPsBlob->GetBufferSize(),
                nullptr,
                &pbrPs_
            );
            SafeRelease(pbrPsBlob);
            if (FAILED(pbrHr) || !pbrPs_) {
                BW_LOG_WARN("CreatePixelShader(PBR) failed (hr=0x%08X); falling back to FFP.", static_cast<unsigned>(pbrHr));
                SafeRelease(pbrPs_);
            }
        }
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(FfpVsConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = device_->CreateBuffer(&cbDesc, nullptr, &ffpVsCb_);
    if (FAILED(hr) || !ffpVsCb_) {
        BW_LOG_ERROR("CreateBuffer(FfpVsCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    cbDesc.ByteWidth = sizeof(FfpPsConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &ffpPsCb_);
    if (FAILED(hr) || !ffpPsCb_) {
        BW_LOG_ERROR("CreateBuffer(FfpPsCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    cbDesc.ByteWidth = sizeof(PbrMaterialConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &pbrMatCb_);
    if (FAILED(hr) || !pbrMatCb_) {
        BW_LOG_WARN("CreateBuffer(PbrMaterialCB) failed (hr=0x%08X); PBR materials disabled.", static_cast<unsigned>(hr));
        SafeRelease(pbrMatCb_);
    }

    cbDesc.ByteWidth = sizeof(DynamicLightsConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &dynamicLightsCb_);
    if (FAILED(hr) || !dynamicLightsCb_) {
        BW_LOG_ERROR("CreateBuffer(DynamicLightsCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    {
        DynamicLightsConstants zeroDyn{};
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context_->Map(dynamicLightsCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) && mapped.pData) {
            std::memcpy(mapped.pData, &zeroDyn, sizeof(zeroDyn));
            context_->Unmap(dynamicLightsCb_, 0u);
        }
    }

    cbDesc.ByteWidth = sizeof(RotorShadowConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &rotorShadowCb_);
    if (FAILED(hr) || !rotorShadowCb_) {
        BW_LOG_ERROR("CreateBuffer(RotorShadowCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    {
        RotorShadowConstants zeroRotor{};
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context_->Map(rotorShadowCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) && mapped.pData) {
            std::memcpy(mapped.pData, &zeroRotor, sizeof(zeroRotor));
            context_->Unmap(rotorShadowCb_, 0u);
        }
        rotorShadowCbActive_ = false;
    }

    if (!vertexRing_.Initialize(device_, D3D11_BIND_VERTEX_BUFFER, kDefaultVertexRingBytes)) {
        return false;
    }
    if (!indexRing_.Initialize(device_, D3D11_BIND_INDEX_BUFFER, kDefaultIndexRingBytes)) {
        return false;
    }

    // Shadow pass shaders (opaque + alpha-tested foliage casters) and CSM pipeline objects.
    static constexpr D3D_SHADER_MACRO kShadowPassDefines[] = {
        {"BW_SHADOW_PASS_SHADER", "1"},
        {nullptr, nullptr},
    };
    ID3DBlob* shadowVsBlob = nullptr;
    ID3DBlob* shadowPsBlob = nullptr;
    if (!CompileShaderBlob(kFfpHlslSource, "bw_dx7_ffp.hlsl", "ShadowVSMain", "vs_4_0", &shadowVsBlob, kShadowPassDefines)) {
        return false;
    }
    if (!CompileShaderBlob(kFfpHlslSource, "bw_dx7_ffp.hlsl", "ShadowPSMain", "ps_4_0", &shadowPsBlob, kShadowPassDefines)) {
        SafeRelease(shadowVsBlob);
        return false;
    }

    hr = device_->CreateVertexShader(
        shadowVsBlob->GetBufferPointer(),
        shadowVsBlob->GetBufferSize(),
        nullptr,
        &shadowVs_
    );
    SafeRelease(shadowVsBlob);
    if (FAILED(hr) || !shadowVs_) {
        SafeRelease(shadowPsBlob);
        BW_LOG_ERROR("CreateVertexShader(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(
        shadowPsBlob->GetBufferPointer(),
        shadowPsBlob->GetBufferSize(),
        nullptr,
        &shadowPs_
    );
    SafeRelease(shadowPsBlob);
    if (FAILED(hr) || !shadowPs_) {
        BW_LOG_ERROR("CreatePixelShader(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    cbDesc.ByteWidth = sizeof(ShadowPassConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &shadowPassCb_);
    if (FAILED(hr) || !shadowPassCb_) {
        BW_LOG_ERROR("CreateBuffer(ShadowPassCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    cbDesc.ByteWidth = sizeof(CsmTerrainConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &csmTerrainCb_);
    if (FAILED(hr) || !csmTerrainCb_) {
        BW_LOG_ERROR("CreateBuffer(CsmTerrainCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_SAMPLER_DESC csmSampDesc{};
    csmSampDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    csmSampDesc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
    csmSampDesc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
    csmSampDesc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    csmSampDesc.MaxAnisotropy = 1u;
    csmSampDesc.BorderColor[0] = 1.0f;
    csmSampDesc.BorderColor[1] = 1.0f;
    csmSampDesc.BorderColor[2] = 1.0f;
    csmSampDesc.BorderColor[3] = 1.0f;
    csmSampDesc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    csmSampDesc.MinLOD = 0.0f;
    csmSampDesc.MaxLOD = 0.0f;
    hr = device_->CreateSamplerState(&csmSampDesc, &csmCmpSampler_);
    if (FAILED(hr) || !csmCmpSampler_) {
        BW_LOG_ERROR("CreateSamplerState(CSM) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_RASTERIZER_DESC shadowRsDesc{};
    shadowRsDesc.FillMode = D3D11_FILL_SOLID;
    shadowRsDesc.CullMode = D3D11_CULL_NONE;
    shadowRsDesc.FrontCounterClockwise = FALSE;
    shadowRsDesc.DepthBias = 1000;
    shadowRsDesc.DepthBiasClamp = 0.01f;
    shadowRsDesc.SlopeScaledDepthBias = 2.0f;
    shadowRsDesc.DepthClipEnable = FALSE;
    shadowRsDesc.ScissorEnable = FALSE;
    hr = device_->CreateRasterizerState(&shadowRsDesc, &shadowRs_);
    if (FAILED(hr) || !shadowRs_) {
        BW_LOG_ERROR("CreateRasterizerState(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC shadowDssDesc{};
    shadowDssDesc.DepthEnable = TRUE;
    shadowDssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    shadowDssDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    shadowDssDesc.StencilEnable = FALSE;
    hr = device_->CreateDepthStencilState(&shadowDssDesc, &shadowDss_);
    if (FAILED(hr) || !shadowDss_) {
        BW_LOG_ERROR("CreateDepthStencilState(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    return true;
}

void D3D11Backend::ReleaseCsmResources() noexcept {
    SafeRelease(csmSrv_);
    for (uint32_t i = 0u; i < kCsmCascadeCount; ++i) {
        SafeRelease(csmDsv_[i]);
    }
    SafeRelease(csmTextureArray_);
    csmResolution_ = 0u;
}

void D3D11Backend::ReleaseFfpPipeline() {
    ReleaseCsmResources();
    SafeRelease(shadowDss_);
    SafeRelease(shadowRs_);
    SafeRelease(csmCmpSampler_);
    SafeRelease(csmTerrainCb_);
    SafeRelease(shadowPassCb_);
    SafeRelease(shadowPs_);
    SafeRelease(shadowVs_);

    stateCache_.Reset();
    indexRing_.Release();
    vertexRing_.Release();
    SafeRelease(rotorShadowCb_);
    rotorShadowCbActive_ = false;
    SafeRelease(dynamicLightsCb_);
    SafeRelease(pbrMatCb_);
    SafeRelease(ffpPsCb_);
    SafeRelease(ffpVsCb_);
    SafeRelease(ffpInputLayout_);
    SafeRelease(pbrPs_);
    SafeRelease(ffpPs_);
    SafeRelease(ffpVs_);
}

bool D3D11Backend::CreatePostProcessPipeline() {
    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* ssaoBlob = nullptr;
    ID3DBlob* blurBlob = nullptr;
    ID3DBlob* compBlob = nullptr;
    ID3DBlob* fxaaBlob = nullptr;

    auto releaseBlobs = [&]() noexcept {
        SafeRelease(fxaaBlob);
        SafeRelease(compBlob);
        SafeRelease(blurBlob);
        SafeRelease(ssaoBlob);
        SafeRelease(vsBlob);
    };

    if (!CompileShaderBlob(kPostProcessHlslSource, "bw_dx7_post.hlsl", "PostProcessVSMain", "vs_4_0", &vsBlob) ||
        !CompileShaderBlob(kPostProcessHlslSource, "bw_dx7_post.hlsl", "SsaoPSMain", "ps_4_0", &ssaoBlob) ||
        !CompileShaderBlob(kPostProcessHlslSource, "bw_dx7_post.hlsl", "SsaoBlurPSMain", "ps_4_0", &blurBlob) ||
        !CompileShaderBlob(kPostProcessHlslSource, "bw_dx7_post.hlsl", "SsaoCompositePSMain", "ps_4_0", &compBlob) ||
        !CompileShaderBlob(kPostProcessHlslSource, "bw_dx7_post.hlsl", "FxaaPSMain", "ps_4_0", &fxaaBlob)) {
        releaseBlobs();
        return false;
    }

    HRESULT hr = device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &postVs_);
    if (FAILED(hr) || !postVs_) {
        releaseBlobs();
        BW_LOG_ERROR("CreateVertexShader(PostProcess) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(ssaoBlob->GetBufferPointer(), ssaoBlob->GetBufferSize(), nullptr, &ssaoPs_);
    if (FAILED(hr) || !ssaoPs_) {
        releaseBlobs();
        BW_LOG_ERROR("CreatePixelShader(SSAO) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(blurBlob->GetBufferPointer(), blurBlob->GetBufferSize(), nullptr, &ssaoBlurPs_);
    if (FAILED(hr) || !ssaoBlurPs_) {
        releaseBlobs();
        BW_LOG_ERROR("CreatePixelShader(SsaoBlur) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(compBlob->GetBufferPointer(), compBlob->GetBufferSize(), nullptr, &ssaoCompositePs_);
    if (FAILED(hr) || !ssaoCompositePs_) {
        releaseBlobs();
        BW_LOG_ERROR("CreatePixelShader(SsaoComposite) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(fxaaBlob->GetBufferPointer(), fxaaBlob->GetBufferSize(), nullptr, &fxaaPs_);
    releaseBlobs();
    if (FAILED(hr) || !fxaaPs_) {
        BW_LOG_ERROR("CreatePixelShader(FXAA) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(SsaoConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = device_->CreateBuffer(&cbDesc, nullptr, &ssaoCb_);
    if (FAILED(hr) || !ssaoCb_) {
        BW_LOG_ERROR("CreateBuffer(SsaoCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    cbDesc.ByteWidth = sizeof(FxaaConstants);
    hr = device_->CreateBuffer(&cbDesc, nullptr, &fxaaCb_);
    if (FAILED(hr) || !fxaaCb_) {
        BW_LOG_ERROR("CreateBuffer(FxaaCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // Multiplicative RGB blend (out.rgb = aoFactor * dst.rgb, alpha preserved) directly onto world RT.
    D3D11_BLEND_DESC mulBsDesc{};
    mulBsDesc.RenderTarget[0].BlendEnable = TRUE;
    mulBsDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_DEST_COLOR;
    mulBsDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    mulBsDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    mulBsDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    mulBsDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    mulBsDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    mulBsDesc.RenderTarget[0].RenderTargetWriteMask =
        D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    hr = device_->CreateBlendState(&mulBsDesc, &ssaoMultiplyBs_);
    if (FAILED(hr) || !ssaoMultiplyBs_) {
        BW_LOG_ERROR("CreateBlendState(ssaoMultiply) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // Batched screen-space loot highlight overlay shaders, input layout, and alpha-blend state.
    ID3DBlob* lootVsBlob = nullptr;
    ID3DBlob* lootPsBlob = nullptr;
    if (!CompileShaderBlob(kLootOverlayHlslSource, "bw_dx7_loot_overlay.hlsl", "LootOverlayVSMain", "vs_4_0", &lootVsBlob)) {
        return false;
    }
    if (!CompileShaderBlob(kLootOverlayHlslSource, "bw_dx7_loot_overlay.hlsl", "LootOverlayPSMain", "ps_4_0", &lootPsBlob)) {
        SafeRelease(lootVsBlob);
        return false;
    }

    hr = device_->CreateVertexShader(
        lootVsBlob->GetBufferPointer(),
        lootVsBlob->GetBufferSize(),
        nullptr,
        &lootOverlayVs_
    );
    if (FAILED(hr) || !lootOverlayVs_) {
        SafeRelease(lootVsBlob);
        SafeRelease(lootPsBlob);
        BW_LOG_ERROR("CreateVertexShader(LootOverlay) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreateInputLayout(
        kLootOverlayInputElements,
        kLootOverlayInputElementCount,
        lootVsBlob->GetBufferPointer(),
        lootVsBlob->GetBufferSize(),
        &lootOverlayInputLayout_
    );
    SafeRelease(lootVsBlob);
    if (FAILED(hr) || !lootOverlayInputLayout_) {
        SafeRelease(lootPsBlob);
        BW_LOG_ERROR("CreateInputLayout(LootOverlay) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(
        lootPsBlob->GetBufferPointer(),
        lootPsBlob->GetBufferSize(),
        nullptr,
        &lootOverlayPs_
    );
    SafeRelease(lootPsBlob);
    if (FAILED(hr) || !lootOverlayPs_) {
        BW_LOG_ERROR("CreatePixelShader(LootOverlay) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BLEND_DESC lootBsDesc{};
    lootBsDesc.RenderTarget[0].BlendEnable = TRUE;
    lootBsDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    lootBsDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    lootBsDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    lootBsDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    lootBsDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    lootBsDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    lootBsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device_->CreateBlendState(&lootBsDesc, &lootOverlayBs_);
    if (FAILED(hr) || !lootOverlayBs_) {
        BW_LOG_ERROR("CreateBlendState(lootOverlay) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

#ifdef BW_ENABLE_CAPTURE_AB
    // Capture downsample fullscreen shader & constant buffer (SM 4.0).
    ID3DBlob* downVsBlob = nullptr;
    ID3DBlob* downPsBlob = nullptr;
    if (!CompileShaderBlob(
            kCaptureDownsampleHlslSource,
            "bw_dx7_capture_downsample.hlsl",
            "CaptureDownsampleVSMain",
            "vs_4_0",
            &downVsBlob)) {
        return false;
    }
    if (!CompileShaderBlob(
            kCaptureDownsampleHlslSource,
            "bw_dx7_capture_downsample.hlsl",
            "CaptureDownsamplePSMain",
            "ps_4_0",
            &downPsBlob)) {
        SafeRelease(downVsBlob);
        return false;
    }

    hr = device_->CreateVertexShader(
        downVsBlob->GetBufferPointer(),
        downVsBlob->GetBufferSize(),
        nullptr,
        &captureDownVs_
    );
    SafeRelease(downVsBlob);
    if (FAILED(hr) || !captureDownVs_) {
        SafeRelease(downPsBlob);
        BW_LOG_ERROR("CreateVertexShader(CaptureDownsample) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreatePixelShader(
        downPsBlob->GetBufferPointer(),
        downPsBlob->GetBufferSize(),
        nullptr,
        &captureDownPs_
    );
    SafeRelease(downPsBlob);
    if (FAILED(hr) || !captureDownPs_) {
        BW_LOG_ERROR("CreatePixelShader(CaptureDownsample) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    D3D11_BUFFER_DESC downCbDesc{};
    downCbDesc.ByteWidth = sizeof(CaptureDownsampleConstants);
    downCbDesc.Usage = D3D11_USAGE_DYNAMIC;
    downCbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    downCbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = device_->CreateBuffer(&downCbDesc, nullptr, &captureDownCb_);
    if (FAILED(hr) || !captureDownCb_) {
        BW_LOG_ERROR("CreateBuffer(CaptureDownsampleCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
#endif

    return true;
}

void D3D11Backend::ReleasePostProcessTargets() noexcept {
    SafeRelease(ssaoBlurSrv_);
    SafeRelease(ssaoBlurRtv_);
    SafeRelease(ssaoBlurTex_);
    SafeRelease(ssaoRawSrv_);
    SafeRelease(ssaoRawRtv_);
    SafeRelease(ssaoRawTex_);
    ssaoWidth_ = 0u;
    ssaoHeight_ = 0u;

    SafeRelease(fxaaScratchSrv_);
    SafeRelease(fxaaScratchTex_);
    fxaaWidth_ = 0u;
    fxaaHeight_ = 0u;
}

void D3D11Backend::ReleasePostProcessPipeline() {
    ReleasePostProcessTargets();
#ifdef BW_ENABLE_CAPTURE_AB
    ReleaseCaptureHelpOverlayTexture();
    SafeRelease(captureDownCb_);
    SafeRelease(captureDownPs_);
    SafeRelease(captureDownVs_);
#endif
    SafeRelease(lootOverlayBs_);
    SafeRelease(lootOverlayInputLayout_);
    SafeRelease(lootOverlayPs_);
    SafeRelease(lootOverlayVs_);
    SafeRelease(ssaoMultiplyBs_);
    SafeRelease(fxaaCb_);
    SafeRelease(ssaoCb_);
    SafeRelease(fxaaPs_);
    SafeRelease(ssaoCompositePs_);
    SafeRelease(ssaoBlurPs_);
    SafeRelease(ssaoPs_);
    SafeRelease(postVs_);
}

bool D3D11Backend::EnsureSsaoTargets(uint32_t vpWidth, uint32_t vpHeight) {
    if (!IsInitialized() || IsDeviceLost() || vpWidth == 0u || vpHeight == 0u) {
        return false;
    }

    const uint32_t targetW = std::max<uint32_t>(1u, (vpWidth + 1u) / 2u);
    const uint32_t targetH = std::max<uint32_t>(1u, (vpHeight + 1u) / 2u);
    if (ssaoRawTex_ != nullptr && ssaoRawRtv_ != nullptr && ssaoRawSrv_ != nullptr &&
        ssaoBlurTex_ != nullptr && ssaoBlurRtv_ != nullptr && ssaoBlurSrv_ != nullptr &&
        ssaoWidth_ == targetW && ssaoHeight_ == targetH) {
        return true;
    }

    UnbindPipelineViews();
    SafeRelease(ssaoBlurSrv_);
    SafeRelease(ssaoBlurRtv_);
    SafeRelease(ssaoBlurTex_);
    SafeRelease(ssaoRawSrv_);
    SafeRelease(ssaoRawRtv_);
    SafeRelease(ssaoRawTex_);
    ssaoWidth_ = 0u;
    ssaoHeight_ = 0u;

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = targetW;
    texDesc.Height = targetH;
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = 1u;
    texDesc.Format = DXGI_FORMAT_R8_UNORM;
    texDesc.SampleDesc.Count = 1u;
    texDesc.SampleDesc.Quality = 0u;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    auto createTarget = [&](ID3D11Texture2D*& outTex, ID3D11RenderTargetView*& outRtv, ID3D11ShaderResourceView*& outSrv) -> bool {
        HRESULT hr = device_->CreateTexture2D(&texDesc, nullptr, &outTex);
        if (FAILED(hr) || !outTex) {
            CheckDeviceRemoved(hr);
            return false;
        }
        hr = device_->CreateRenderTargetView(outTex, nullptr, &outRtv);
        if (FAILED(hr) || !outRtv) {
            CheckDeviceRemoved(hr);
            return false;
        }
        hr = device_->CreateShaderResourceView(outTex, nullptr, &outSrv);
        if (FAILED(hr) || !outSrv) {
            CheckDeviceRemoved(hr);
            return false;
        }
        return true;
    };

    if (!createTarget(ssaoRawTex_, ssaoRawRtv_, ssaoRawSrv_) ||
        !createTarget(ssaoBlurTex_, ssaoBlurRtv_, ssaoBlurSrv_)) {
        SafeRelease(ssaoBlurSrv_);
        SafeRelease(ssaoBlurRtv_);
        SafeRelease(ssaoBlurTex_);
        SafeRelease(ssaoRawSrv_);
        SafeRelease(ssaoRawRtv_);
        SafeRelease(ssaoRawTex_);
        BW_LOG_ERROR("EnsureSsaoTargets(%ux%u) failed", static_cast<unsigned>(targetW), static_cast<unsigned>(targetH));
        return false;
    }

    ssaoWidth_ = targetW;
    ssaoHeight_ = targetH;
    BW_LOG_INFO("SSAO half-res ping-pong targets allocated: %ux%u (R8_UNORM)",
                static_cast<unsigned>(ssaoWidth_),
                static_cast<unsigned>(ssaoHeight_));
    return true;
}

bool D3D11Backend::EnsureFxaaScratch(uint32_t width, uint32_t height) {
    if (!IsInitialized() || IsDeviceLost() || width == 0u || height == 0u) {
        return false;
    }
    if (fxaaScratchTex_ != nullptr && fxaaScratchSrv_ != nullptr &&
        fxaaWidth_ == width && fxaaHeight_ == height) {
        return true;
    }

    UnbindPipelineViews();
    SafeRelease(fxaaScratchSrv_);
    SafeRelease(fxaaScratchTex_);
    fxaaWidth_ = 0u;
    fxaaHeight_ = 0u;

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = width;
    texDesc.Height = height;
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = 1u;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1u;
    texDesc.SampleDesc.Quality = 0u;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = device_->CreateTexture2D(&texDesc, nullptr, &fxaaScratchTex_);
    if (FAILED(hr) || !fxaaScratchTex_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("EnsureFxaaScratch CreateTexture2D(%ux%u) failed (hr=0x%08X)",
                     static_cast<unsigned>(width),
                     static_cast<unsigned>(height),
                     static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreateShaderResourceView(fxaaScratchTex_, nullptr, &fxaaScratchSrv_);
    if (FAILED(hr) || !fxaaScratchSrv_) {
        CheckDeviceRemoved(hr);
        SafeRelease(fxaaScratchTex_);
        BW_LOG_ERROR("EnsureFxaaScratch CreateShaderResourceView failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    fxaaWidth_ = width;
    fxaaHeight_ = height;
    BW_LOG_INFO("FXAA scratch texture allocated: %ux%u (R8G8B8A8_UNORM)",
                static_cast<unsigned>(fxaaWidth_),
                static_cast<unsigned>(fxaaHeight_));
    return true;
}

bool D3D11Backend::UploadDynamicVertices(
    const void* data,
    uint32_t byteSize,
    uint32_t alignment,
    ID3D11Buffer*& outBuffer,
    uint32_t& outByteOffset
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost()) {
        outBuffer = nullptr;
        outByteOffset = 0u;
        return false;
    }
    return vertexRing_.Upload(device_, context_, data, byteSize, alignment, outBuffer, outByteOffset);
}

bool D3D11Backend::UploadDynamicIndices(
    const void* data,
    uint32_t byteSize,
    uint32_t alignment,
    ID3D11Buffer*& outBuffer,
    uint32_t& outByteOffset
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost()) {
        outBuffer = nullptr;
        outByteOffset = 0u;
        return false;
    }
    return indexRing_.Upload(device_, context_, data, byteSize, alignment, outBuffer, outByteOffset);
}

bool D3D11Backend::UpdateFfpConstants(const FfpVsConstants& vsCb, const FfpPsConstants& psCb) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreFfpShadersReady()) {
        return false;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = context_->Map(ffpVsCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    std::memcpy(mapped.pData, &vsCb, sizeof(FfpVsConstants));
    context_->Unmap(ffpVsCb_, 0u);

    mapped = {};
    hr = context_->Map(ffpPsCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    std::memcpy(mapped.pData, &psCb, sizeof(FfpPsConstants));
    context_->Unmap(ffpPsCb_, 0u);

    return true;
}

bool D3D11Backend::UpdateCsmTerrainConstants(const CsmTerrainConstants& csmCb) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !csmTerrainCb_) {
        return false;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(csmTerrainCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    std::memcpy(mapped.pData, &csmCb, sizeof(CsmTerrainConstants));
    context_->Unmap(csmTerrainCb_, 0u);
    return true;
}

bool D3D11Backend::UpdateDynamicLightsConstants(const DynamicLightsConstants& dynCb) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !dynamicLightsCb_) {
        return false;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(dynamicLightsCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    std::memcpy(mapped.pData, &dynCb, sizeof(DynamicLightsConstants));
    context_->Unmap(dynamicLightsCb_, 0u);
    return true;
}

bool D3D11Backend::UpdateRotorShadowConstants(const RotorShadowConstants& cb) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !rotorShadowCb_) {
        return false;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(rotorShadowCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(RotorShadowConstants));
    context_->Unmap(rotorShadowCb_, 0u);
    rotorShadowCbActive_ = (cb.info[0] > 0u);
    return true;
}

void D3D11Backend::ClearRotorShadowConstantsIfActive() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!rotorShadowCbActive_) {
        return;
    }
    if (!IsInitialized() || IsDeviceLost() || !rotorShadowCb_) {
        rotorShadowCbActive_ = false;
        return;
    }
    RotorShadowConstants zeroCb{};
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(rotorShadowCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return;
    }
    std::memcpy(mapped.pData, &zeroCb, sizeof(RotorShadowConstants));
    context_->Unmap(rotorShadowCb_, 0u);
    rotorShadowCbActive_ = false;
}

bool D3D11Backend::OnBridgeBlastSave(void* ctx, const wchar_t* path) {
    auto* self = static_cast<D3D11Backend*>(ctx);
    if (!self) {
        return false;
    }
    self->blastMask_.DrainBridgeOps();
    return self->blastMask_.SaveSidecar(path);
}

bool D3D11Backend::OnBridgeBlastLoad(void* ctx, const wchar_t* path) {
    auto* self = static_cast<D3D11Backend*>(ctx);
    if (!self) {
        return false;
    }
    if (const BlastTestHook hook =
            self->blastLoadEnterHookForTest_.load(std::memory_order_acquire)) {
        hook(self->blastLoadEnterHookUserDataForTest_.load(std::memory_order_acquire));
    }
    self->blastMask_.DrainBridgeOps();
    return self->blastMask_.LoadSidecar(path);
}

bool D3D11Backend::DrainAndSyncBlastMask() {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> opLock(opDrainMutex_);
        if (closingForShutdown_) {
            return false;
        }
    }
    (void)blastMask_.DrainBridgeOps();
    return blastMask_.SyncToGpu(device_, context_);
}

bool D3D11Backend::QueryBlastMaskState(
    float& outMapW,
    float& outMapH,
    bool& outHasAnyBurn
) const noexcept {
    outMapW = 0.0f;
    outMapH = 0.0f;
    outHasAnyBurn = false;
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost()) {
        return false;
    }
    outHasAnyBurn = blastMask_.HasAnyBurn();
    return blastMask_.GetMapBounds(outMapW, outMapH);
}

bool D3D11Backend::DetachAndTakeBlastMaskSnapshot(BlastMaskCpuSnapshot& outSnapshot) noexcept {
    if (const BlastTestHook hook =
            blastSnapshotBeforeDetachHookForTest_.load(std::memory_order_acquire)) {
        hook(blastSnapshotBeforeDetachHookUserDataForTest_.load(std::memory_order_acquire));
    }
    // Ensure no active device operation can race with bridge drain or snapshot transfer.
    DrainActiveOperationsForShutdown();
    // Synchronously wait for any active SaveBridgeBlastMask/LoadBridgeBlastMask callback
    // and unregister callbacks BEFORE draining pending bridge ops and moving the CPU grid.
    ClearBlastPersistenceCallbacks(this);
    (void)blastMask_.DrainBridgeOps();
    return blastMask_.TakeCpuSnapshot(outSnapshot);
}

void D3D11Backend::SetBlastLoadEnterHookForTest(
    BlastTestHook hook,
    void* userData
) noexcept {
    blastLoadEnterHookUserDataForTest_.store(userData, std::memory_order_release);
    blastLoadEnterHookForTest_.store(hook, std::memory_order_release);
}

void D3D11Backend::SetBlastSnapshotBeforeDetachHookForTest(
    BlastTestHook hook,
    void* userData
) noexcept {
    blastSnapshotBeforeDetachHookUserDataForTest_.store(userData, std::memory_order_release);
    blastSnapshotBeforeDetachHookForTest_.store(hook, std::memory_order_release);
}

bool D3D11Backend::UpdateBlastMaskConstants(const BlastMaskConstants& cb) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost()) {
        return false;
    }
    if (!blastMask_.EnsureGpuResources(device_)) {
        return false;
    }
    if (!blastMask_.UpdateConstants(context_, cb)) {
        return false;
    }
    const uint32_t flags = std::bit_cast<uint32_t>(cb.mapParams[3]);
    blastMaskCbActive_ = (flags != 0u);
    return true;
}

void D3D11Backend::ClearBlastMaskConstantsIfActive() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!blastMaskCbActive_) {
        return;
    }
    if (!IsInitialized() || IsDeviceLost() || !blastMask_.HasGpuResources()) {
        blastMaskCbActive_ = false;
        return;
    }
    const BlastMaskConstants zeroCb = MakeBlastMaskConstants(0.0f, 0.0f, 0.0f, 0u);
    if (blastMask_.UpdateConstants(context_, zeroCb)) {
        blastMaskCbActive_ = false;
    }
}

bool D3D11Backend::EnsureCsmResources(uint32_t resolution) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreShadowShadersReady()) {
        return false;
    }

    const uint32_t targetRes = SanitizeCsmResolution(resolution);
    bool allDsvsReady = (csmTextureArray_ != nullptr && csmSrv_ != nullptr && csmResolution_ == targetRes);
    for (uint32_t c = 0u; c < kCsmCascadeCount && allDsvsReady; ++c) {
        allDsvsReady = (csmDsv_[c] != nullptr);
    }
    if (allDsvsReady) {
        return true;
    }

    UnbindPipelineViews();
    ReleaseCsmResources();

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = targetRes;
    texDesc.Height = targetRes;
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = kCsmCascadeCount;
    texDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    texDesc.SampleDesc.Count = 1u;
    texDesc.SampleDesc.Quality = 0u;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = device_->CreateTexture2D(&texDesc, nullptr, &csmTextureArray_);
    if (FAILED(hr) || !csmTextureArray_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR(
            "CreateTexture2D(CSM %ux%u x%u) failed (hr=0x%08X)",
            static_cast<unsigned>(targetRes),
            static_cast<unsigned>(targetRes),
            static_cast<unsigned>(kCsmCascadeCount),
            static_cast<unsigned>(hr)
        );
        ReleaseCsmResources();
        return false;
    }

    for (uint32_t c = 0u; c < kCsmCascadeCount; ++c) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.MipSlice = 0u;
        dsvDesc.Texture2DArray.FirstArraySlice = c;
        dsvDesc.Texture2DArray.ArraySize = 1u;

        hr = device_->CreateDepthStencilView(csmTextureArray_, &dsvDesc, &csmDsv_[c]);
        if (FAILED(hr) || !csmDsv_[c]) {
            CheckDeviceRemoved(hr);
            BW_LOG_ERROR("CreateDepthStencilView(CSM slice %u) failed (hr=0x%08X)", static_cast<unsigned>(c), static_cast<unsigned>(hr));
            ReleaseCsmResources();
            return false;
        }
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srvDesc.Texture2DArray.MostDetailedMip = 0u;
    srvDesc.Texture2DArray.MipLevels = 1u;
    srvDesc.Texture2DArray.FirstArraySlice = 0u;
    srvDesc.Texture2DArray.ArraySize = kCsmCascadeCount;

    hr = device_->CreateShaderResourceView(csmTextureArray_, &srvDesc, &csmSrv_);
    if (FAILED(hr) || !csmSrv_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("CreateShaderResourceView(CSM) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseCsmResources();
        return false;
    }

    csmResolution_ = targetRes;
    BW_LOG_INFO(
        "CSM shadow map array allocated: %ux%u x %u (D32_FLOAT)",
        static_cast<unsigned>(csmResolution_),
        static_cast<unsigned>(csmResolution_),
        static_cast<unsigned>(kCsmCascadeCount)
    );
    return true;
}

bool D3D11Backend::BeginCsmCascadePass(uint32_t cascadeIndex, uint32_t resolution) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (cascadeIndex >= kCsmCascadeCount || !IsInitialized() || IsDeviceLost() || !AreShadowShadersReady()) {
        return false;
    }
    if (!EnsureCsmResources(resolution)) {
        return false;
    }

    UnbindPipelineViews();

    ID3D11DepthStencilView* dsv = csmDsv_[cascadeIndex];
    context_->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0u);
    context_->OMSetRenderTargets(0u, nullptr, dsv);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(csmResolution_);
    vp.Height = static_cast<float>(csmResolution_);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1u, &vp);

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->RSSetState(shadowRs_);
    context_->OMSetDepthStencilState(shadowDss_, 0u);
    context_->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFFu);

    context_->IASetInputLayout(ffpInputLayout_);
    context_->VSSetShader(shadowVs_, nullptr, 0u);
    context_->VSSetConstantBuffers(3u, 1u, &shadowPassCb_);
    context_->PSSetConstantBuffers(3u, 1u, &shadowPassCb_);
    ++stats_.csmPassesRendered;
    return true;
}

bool D3D11Backend::DrawCsmCaster(
    const FfpState& state,
    const D3DMATRIX& lightViewProj,
    D3D11_PRIMITIVE_TOPOLOGY topology,
    const NormalizedFfpVertex* vertices,
    uint32_t vertexCount,
    const uint16_t* indices,
    uint32_t indexCount,
    ID3D11ShaderResourceView* tex0
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreShadowShadersReady() || !vertices || vertexCount == 0u) {
        return false;
    }
    if (indices != nullptr && indexCount == 0u) {
        return false;
    }

    ID3D11Buffer* vb = nullptr;
    uint32_t vbOffset = 0u;
    const uint32_t vbBytes = vertexCount * static_cast<uint32_t>(sizeof(NormalizedFfpVertex));
    if (!UploadDynamicVertices(vertices, vbBytes, static_cast<uint32_t>(sizeof(NormalizedFfpVertex)), vb, vbOffset)) {
        return false;
    }

    ID3D11Buffer* ib = nullptr;
    uint32_t ibOffset = 0u;
    if (indices != nullptr) {
        const uint32_t ibBytes = indexCount * static_cast<uint32_t>(sizeof(uint16_t));
        if (!UploadDynamicIndices(indices, ibBytes, static_cast<uint32_t>(sizeof(uint16_t)), ib, ibOffset)) {
            return false;
        }
    }

    ShadowPassConstants shadowCb{};
    PopulateShadowPassConstants(state, lightViewProj, tex0 != nullptr, shadowCb);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(shadowPassCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    std::memcpy(mapped.pData, &shadowCb, sizeof(ShadowPassConstants));
    context_->Unmap(shadowPassCb_, 0u);

    const bool alphaTest = (state.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u);
    if (alphaTest) {
        ID3D11SamplerState* samp0 = stateCache_.GetSamplerState(
            device_,
            BuildSamplerStateKey(state.stages[0], 1u)
        );
        if (!samp0) {
            return false;
        }
        context_->PSSetShader(shadowPs_, nullptr, 0u);
        context_->PSSetSamplers(0u, 1u, &samp0);
        context_->PSSetShaderResources(0u, 1u, &tex0);
    } else {
        ID3D11ShaderResourceView* nullSrv = nullptr;
        context_->PSSetShader(nullptr, nullptr, 0u);
        context_->PSSetShaderResources(0u, 1u, &nullSrv);
    }

    const UINT stride = static_cast<UINT>(sizeof(NormalizedFfpVertex));
    const UINT offset = static_cast<UINT>(vbOffset);
    context_->IASetPrimitiveTopology(topology);
    context_->IASetVertexBuffers(0u, 1u, &vb, &stride, &offset);

    if (indices != nullptr) {
        context_->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, ibOffset);
        context_->DrawIndexed(indexCount, 0u, 0);
    } else {
        context_->Draw(vertexCount, 0u);
    }

    ++stats_.csmCasterDraws;
    return true;
}

void D3D11Backend::EndCsmCascadePass() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    UnbindPipelineViews();
}

bool D3D11Backend::ResolvePbrMaterialForSurface(
    const Dx7Surface* tex0Surface,
    uint32_t modelTagHash,
    bool alphaTestActive,
    ResolvedPbrMaterial& outMaterial
) {
    outMaterial = {};
    if (!tex0Surface || !tex0Surface->HasTextureTag()) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !ArePbrShadersReady()) {
        return false;
    }
    std::string texKey;
    std::string biome;
    if (!tex0Surface->GetTextureTag(texKey, biome)) {
        return false;
    }
    const std::wstring baseDir = GetEffectiveAssetBaseDir();
    return pbrRegistry_.ResolveForDraw(
        device_,
        assetManager_,
        baseDir,
        texKey,
        biome,
        modelTagHash,
        alphaTestActive,
        outMaterial
    );
}

bool D3D11Backend::BindFfpPipeline(
    const FfpState& state,
    DWORD fvf,
    ID3D11RenderTargetView* targetRtv,
    ID3D11DepthStencilView* targetDsv,
    ID3D11ShaderResourceView* tex0,
    ID3D11ShaderResourceView* tex1,
    uint32_t anisotropyOverride,
    const CsmTerrainConstants* csmCb,
    float fogDensityOverride,
    const ResolvedPbrMaterial* pbrMat
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreFfpShadersReady() || !targetRtv) {
        return false;
    }

    const FvfLayout layout = DescribeFvf(fvf);
    if (!layout.valid) {
        return false;
    }

    const bool usePbr =
        (pbrMat != nullptr) &&
        (pbrMat->albedoSrv != nullptr) &&
        ArePbrShadersReady();
    ID3D11ShaderResourceView* const effectiveTex0 = usePbr ? pbrMat->albedoSrv : tex0;

    FfpVsConstants vsCb{};
    FfpPsConstants psCb{};
    PopulateFfpConstants(state, fvf, effectiveTex0 != nullptr, tex1 != nullptr, vsCb, psCb);
    if (fogDensityOverride >= 0.0f && std::isfinite(fogDensityOverride)) {
        vsCb.fogParams[2] = fogDensityOverride;
        psCb.fogParams[2] = fogDensityOverride;
    }
    if (!UpdateFfpConstants(vsCb, psCb)) {
        return false;
    }

    CsmTerrainConstants effectiveCsm{};
    if (csmCb != nullptr) {
        effectiveCsm = *csmCb;
    }

    if (usePbr) {
        PbrMaterialConstants pbrCb{};
        float globalAmb[4]{};
        UnpackD3DColorRgba(state.renderStates[kD3DRENDERSTATE_AMBIENT], globalAmb);

        bool hasDirSun = false;
        float liveSunDir[3]{0.0f, 0.0f, 0.0f};
        for (uint32_t li = 0u; li < kMaxLights; ++li) {
            const uint8_t bit = static_cast<uint8_t>(1u << li);
            if ((state.lightEnabledMask & bit) != 0u &&
                (state.lightSetMask & bit) != 0u &&
                state.lights[li].dltType == kD3DLIGHT_DIRECTIONAL) {
                const D3DLIGHT7& sun = state.lights[li];
                pbrCb.sunDiffuse[0] = std::isfinite(sun.dcvDiffuse.r) ? std::max(0.0f, sun.dcvDiffuse.r) : 0.0f;
                pbrCb.sunDiffuse[1] = std::isfinite(sun.dcvDiffuse.g) ? std::max(0.0f, sun.dcvDiffuse.g) : 0.0f;
                pbrCb.sunDiffuse[2] = std::isfinite(sun.dcvDiffuse.b) ? std::max(0.0f, sun.dcvDiffuse.b) : 0.0f;
                pbrCb.sunDiffuse[3] = 1.0f;
                pbrCb.sunAmbient[0] = std::max(0.0f, globalAmb[0] + (std::isfinite(sun.dcvAmbient.r) ? sun.dcvAmbient.r : 0.0f));
                pbrCb.sunAmbient[1] = std::max(0.0f, globalAmb[1] + (std::isfinite(sun.dcvAmbient.g) ? sun.dcvAmbient.g : 0.0f));
                pbrCb.sunAmbient[2] = std::max(0.0f, globalAmb[2] + (std::isfinite(sun.dcvAmbient.b) ? sun.dcvAmbient.b : 0.0f));
                pbrCb.sunAmbient[3] = 1.0f;
                const float dx = sun.dvDirection.x;
                const float dy = sun.dvDirection.y;
                const float dz = sun.dvDirection.z;
                const float lenSq = dx * dx + dy * dy + dz * dz;
                if (std::isfinite(lenSq) && lenSq > 1.0e-12f) {
                    const float invLen = 1.0f / std::sqrt(lenSq);
                    liveSunDir[0] = dx * invLen;
                    liveSunDir[1] = dy * invLen;
                    liveSunDir[2] = dz * invLen;
                    // Fill sunDirWorld if CSM/caller didn't supply one (e.g. Editor or non-0 directional slot).
                    const float curLenSq =
                        effectiveCsm.sunDirWorld[0] * effectiveCsm.sunDirWorld[0] +
                        effectiveCsm.sunDirWorld[1] * effectiveCsm.sunDirWorld[1] +
                        effectiveCsm.sunDirWorld[2] * effectiveCsm.sunDirWorld[2];
                    if (curLenSq <= 1.0e-6f) {
                        effectiveCsm.sunDirWorld[0] = liveSunDir[0];
                        effectiveCsm.sunDirWorld[1] = liveSunDir[1];
                        effectiveCsm.sunDirWorld[2] = liveSunDir[2];
                    }
                }
                hasDirSun = true;
                break;
            }
        }
        if (!hasDirSun) {
            pbrCb.sunDiffuse[0] = 0.72f;
            pbrCb.sunDiffuse[1] = 0.70f;
            pbrCb.sunDiffuse[2] = 0.66f;
            pbrCb.sunDiffuse[3] = 0.0f;
            pbrCb.sunAmbient[0] = std::max(0.25f, globalAmb[0]);
            pbrCb.sunAmbient[1] = std::max(0.25f, globalAmb[1]);
            pbrCb.sunAmbient[2] = std::max(0.25f, globalAmb[2]);
            pbrCb.sunAmbient[3] = 1.0f;
        }

        pbrCb.matParams[0] = pbrMat->normalStrength;
        pbrCb.matParams[1] = pbrMat->roughScale;
        pbrCb.matParams[2] = pbrMat->metalScale;
        pbrCb.matParams[3] = pbrMat->aoStrength;

        pbrCb.matTint[0] = (state.renderStates[kD3DRENDERSTATE_LIGHTING] != 0u) ? std::clamp(state.material.diffuse.r, 0.0f, 2.0f) : 1.0f;
        pbrCb.matTint[1] = (state.renderStates[kD3DRENDERSTATE_LIGHTING] != 0u) ? std::clamp(state.material.diffuse.g, 0.0f, 2.0f) : 1.0f;
        pbrCb.matTint[2] = (state.renderStates[kD3DRENDERSTATE_LIGHTING] != 0u) ? std::clamp(state.material.diffuse.b, 0.0f, 2.0f) : 1.0f;
        pbrCb.matTint[3] = pbrMat->emissiveIntensity;

        uint32_t pf = 0u;
        if (pbrMat->normalSrv)   pf |= kPbrFlagHasNormal;
        if (pbrMat->ormSrv)      pf |= kPbrFlagHasOrm;
        if (pbrMat->emissiveSrv) pf |= kPbrFlagHasEmissive;
        if (pbrMat->flipNormalY) pf |= kPbrFlagFlipNormalY;
        if (pbrMat->normalIsBc5) pf |= kPbrFlagBc5Normal;
        if (layout.hasNormal)    pf |= kPbrFlagHasVertexNormal;
        if (pbrMat->windowParallax && pbrMat->ormSrv != nullptr) {
            pf |= kPbrFlagWindowParallax;
        }
        pbrCb.pbrFlags[0] = pf;

        pbrCb.windowParams[0] = std::isfinite(pbrMat->windowDepth)
            ? std::clamp(pbrMat->windowDepth, 0.2f, 6.0f) : 2.2f;
        pbrCb.windowParams[1] = std::isfinite(pbrMat->windowRoomSize)
            ? std::clamp(pbrMat->windowRoomSize, 1.0f, 10.0f) : 3.2f;
        pbrCb.windowParams[2] = std::isfinite(pbrMat->windowGlassRough)
            ? std::clamp(pbrMat->windowGlassRough, 0.04f, 0.50f) : 0.10f;
        pbrCb.windowParams[3] = std::isfinite(pbrMat->windowNightGlow)
            ? std::clamp(pbrMat->windowNightGlow, 0.0f, 2.0f) : 0.35f;

        if (stats_.pbrDrawsRendered == 0u) {
            BW_LOG_INFO(
                "PBR first-draw lighting: hasDirSun=%d lighting=%u stage0Op=%u csm=%u "
                "sunDiff=(%.2f,%.2f,%.2f) sunAmb=(%.2f,%.2f,%.2f) globalAmb=(%.2f,%.2f,%.2f) "
                "matDiff=(%.2f,%.2f,%.2f) matAmb=(%.2f,%.2f,%.2f) matEmis=(%.2f,%.2f,%.2f) "
                "sunDir=(%.2f,%.2f,%.2f)",
                hasDirSun ? 1 : 0,
                static_cast<unsigned>(state.renderStates[kD3DRENDERSTATE_LIGHTING]),
                static_cast<unsigned>(state.stages[0].colorOp),
                static_cast<unsigned>((effectiveCsm.csmFlags[0] & kCsmFlagActive) != 0u ? 1u : 0u),
                pbrCb.sunDiffuse[0], pbrCb.sunDiffuse[1], pbrCb.sunDiffuse[2],
                pbrCb.sunAmbient[0], pbrCb.sunAmbient[1], pbrCb.sunAmbient[2],
                globalAmb[0], globalAmb[1], globalAmb[2],
                state.material.diffuse.r, state.material.diffuse.g, state.material.diffuse.b,
                state.material.ambient.r, state.material.ambient.g, state.material.ambient.b,
                state.material.emissive.r, state.material.emissive.g, state.material.emissive.b,
                effectiveCsm.sunDirWorld[0], effectiveCsm.sunDirWorld[1], effectiveCsm.sunDirWorld[2]
            );
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT mapHr = context_->Map(pbrMatCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(mapHr) || !mapped.pData) {
            CheckDeviceRemoved(mapHr);
            return false;
        }
        std::memcpy(mapped.pData, &pbrCb, sizeof(pbrCb));
        context_->Unmap(pbrMatCb_, 0u);
    }

    if (!UpdateCsmTerrainConstants(effectiveCsm)) {
        return false;
    }

    const uint32_t effectiveAniso = (anisotropyOverride > 0u)
        ? anisotropyOverride
        : GetDx7Config().renderer.anisotropy;

    ID3D11BlendState* bs = stateCache_.GetBlendState(device_, BuildBlendStateKey(state));
    ID3D11DepthStencilState* dss = stateCache_.GetDepthStencilState(
        device_,
        BuildDepthStencilStateKey(state, targetDsv != nullptr)
    );
    ID3D11RasterizerState* rs = stateCache_.GetRasterizerState(
        device_,
        BuildRasterizerStateKey(state, layout.isTransformed)
    );
    ID3D11SamplerState* samp0 = stateCache_.GetSamplerState(
        device_,
        BuildSamplerStateKey(state.stages[0], effectiveAniso)
    );
    ID3D11SamplerState* samp1 = stateCache_.GetSamplerState(
        device_,
        BuildSamplerStateKey(state.stages[1], effectiveAniso)
    );
    if (!bs || !dss || !rs || !samp0 || !samp1) {
        return false;
    }

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(state.viewport.dwX);
    vp.TopLeftY = static_cast<float>(state.viewport.dwY);
    vp.Width = static_cast<float>(state.viewport.dwWidth);
    vp.Height = static_cast<float>(state.viewport.dwHeight);
    vp.MinDepth = state.viewport.dvMinZ;
    vp.MaxDepth = state.viewport.dvMaxZ;

    const bool bindCsmSrv = ((effectiveCsm.csmFlags[0] & kCsmFlagActive) != 0u) && (csmSrv_ != nullptr);
    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ID3D11SamplerState* samplers[4] = {
        samp0,
        samp1,
        csmCmpSampler_,
        usePbr ? nullptr : blastMask_.GetSampler(),
    };
    ID3D11ShaderResourceView* srvs[7] = {
        effectiveTex0,
        tex1,
        bindCsmSrv ? csmSrv_ : nullptr,
        usePbr ? pbrMat->normalSrv : nullptr,
        usePbr ? pbrMat->ormSrv : nullptr,
        usePbr ? pbrMat->emissiveSrv : nullptr,
        usePbr ? nullptr : blastMask_.GetSrv(),
    };
    ID3D11Buffer* psCbs[6] = {
        ffpPsCb_,
        csmTerrainCb_,
        dynamicLightsCb_,
        usePbr ? pbrMatCb_ : nullptr,
        usePbr ? nullptr : blastMask_.GetConstantBuffer(),
        rotorShadowCb_,
    };

    context_->OMSetRenderTargets(1u, &targetRtv, targetDsv);
    context_->RSSetViewports(1u, &vp);
    context_->RSSetState(rs);
    context_->OMSetDepthStencilState(dss, 0u);
    context_->OMSetBlendState(bs, blendFactor, 0xFFFFFFFFu);

    context_->IASetInputLayout(ffpInputLayout_);
    context_->VSSetShader(ffpVs_, nullptr, 0u);
    context_->VSSetConstantBuffers(0u, 1u, &ffpVsCb_);
    context_->PSSetShader(usePbr ? pbrPs_ : ffpPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(1u, 6u, psCbs);
    context_->PSSetSamplers(0u, 4u, samplers);
    context_->PSSetShaderResources(0u, 7u, srvs);
    if (usePbr) {
        ++stats_.pbrDrawsRendered;
    }
    return true;
}

bool D3D11Backend::DrawFfpPrimitives(
    const FfpState& state,
    DWORD fvf,
    D3D11_PRIMITIVE_TOPOLOGY topology,
    const NormalizedFfpVertex* vertices,
    uint32_t vertexCount,
    const uint16_t* indices,
    uint32_t indexCount,
    ID3D11RenderTargetView* targetRtv,
    ID3D11DepthStencilView* targetDsv,
    ID3D11ShaderResourceView* tex0,
    ID3D11ShaderResourceView* tex1,
    uint32_t anisotropyOverride,
    const CsmTerrainConstants* csmCb,
    float fogDensityOverride,
    const ResolvedPbrMaterial* pbrMat
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!vertices || vertexCount == 0u) {
        return false;
    }
    if (indices != nullptr && indexCount == 0u) {
        return false;
    }

    ID3D11Buffer* vb = nullptr;
    uint32_t vbOffset = 0u;
    const uint32_t vbBytes = vertexCount * static_cast<uint32_t>(sizeof(NormalizedFfpVertex));
    if (!UploadDynamicVertices(vertices, vbBytes, static_cast<uint32_t>(sizeof(NormalizedFfpVertex)), vb, vbOffset)) {
        return false;
    }

    ID3D11Buffer* ib = nullptr;
    uint32_t ibOffset = 0u;
    if (indices != nullptr) {
        const uint32_t ibBytes = indexCount * static_cast<uint32_t>(sizeof(uint16_t));
        if (!UploadDynamicIndices(indices, ibBytes, static_cast<uint32_t>(sizeof(uint16_t)), ib, ibOffset)) {
            return false;
        }
    }

    if (!BindFfpPipeline(state, fvf, targetRtv, targetDsv, tex0, tex1, anisotropyOverride, csmCb, fogDensityOverride, pbrMat)) {
        return false;
    }

    const UINT stride = static_cast<UINT>(sizeof(NormalizedFfpVertex));
    const UINT offset = static_cast<UINT>(vbOffset);
    context_->IASetPrimitiveTopology(topology);
    context_->IASetVertexBuffers(0u, 1u, &vb, &stride, &offset);

    if (indices != nullptr) {
        context_->IASetIndexBuffer(ib, DXGI_FORMAT_R16_UINT, ibOffset);
        context_->DrawIndexed(indexCount, 0u, 0);
    } else {
        context_->Draw(vertexCount, 0u);
    }

    // Unbind SRVs and RTVs immediately so surfaces can safely transition between SRV and RTV/DSV.
    UnbindPipelineViews();
    return true;
}

void D3D11Backend::UnbindPipelineViews() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!context_) {
        return;
    }
    ID3D11ShaderResourceView* nullSrvs[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11SamplerState* nullSamps[4] = {nullptr, nullptr, nullptr, nullptr};
    ID3D11Buffer* nullPsCbs[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    context_->PSSetShaderResources(0u, 7u, nullSrvs);
    context_->PSSetSamplers(0u, 4u, nullSamps);
    context_->PSSetConstantBuffers(1u, 6u, nullPsCbs);
    context_->OMSetRenderTargets(0u, nullptr, nullptr);
    context_->VSSetShader(nullptr, nullptr, 0u);
    context_->PSSetShader(nullptr, nullptr, 0u);
    context_->IASetInputLayout(nullptr);
}

void D3D11Backend::ClearAssetCaches() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (context_ && !IsDeviceLost()) {
        UnbindPipelineViews();
    }
    const size_t releasedTextures = assetManager_.GetCachedEntryCount();
    const size_t releasedMeshes = instancedMeshPass_.GetCachedMeshCount();
    const size_t releasedCharMeshes = skinnedCharPass_.GetCachedMeshCount();
    const size_t releasedCharAnims = skinnedCharPass_.GetCachedAnimBankCount();
    const size_t releasedVfxPresets = vfxPass_.GetLoadedPresetCount();
    instancedMeshPass_.ClearMeshCache();
    skinnedCharPass_.ClearAssetCache();
    vfxPass_.ClearAssetCache();
    SetBridgeVfxReady(false);
    assetManager_.ReleaseAll();
    if (releasedTextures > 0u || releasedMeshes > 0u ||
        releasedCharMeshes > 0u || releasedCharAnims > 0u ||
        releasedVfxPresets > 0u) {
        ++stats_.assetCacheClears;
        if (context_ && !IsDeviceLost()) {
            context_->Flush();
        }
        BW_LOG_INFO(
            "D3D11Backend: cleared per-level asset caches (%zu textures, %zu meshes, %zu char meshes, %zu char anim banks, %zu vfx presets).",
            releasedTextures,
            releasedMeshes,
            releasedCharMeshes,
            releasedCharAnims,
            releasedVfxPresets
        );
    }
}

bool D3D11Backend::ClearSurfaceRects(
    ID3D11RenderTargetView* targetRtv,
    ID3D11DepthStencilView* targetDsv,
    uint32_t targetWidth,
    uint32_t targetHeight,
    const RECT* rects,
    uint32_t rectCount,
    bool clearColor,
    const float colorRgba[4],
    bool clearDepth,
    float clearDepthValue,
    bool clearStencil,
    uint8_t clearStencilValue
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || targetWidth == 0u || targetHeight == 0u) {
        return false;
    }
    if (rectCount == 0u || !rects) {
        return true;
    }

    const bool doColor = clearColor && (targetRtv != nullptr);
    const bool doDepth = clearDepth && (targetDsv != nullptr);
    bool doStencil = false;
    if (clearStencil && targetDsv != nullptr) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        targetDsv->GetDesc(&dsvDesc);
        doStencil = (dsvDesc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT);
    }

    if (!doColor && !doDepth && !doStencil) {
        return true;
    }

    UnbindPipelineViews();

    const float clampedDepth = std::clamp(clearDepthValue, 0.0f, 1.0f);
    const bool isFullTarget =
        (rectCount == 1u) &&
        (rects[0].left == 0) &&
        (rects[0].top == 0) &&
        (static_cast<uint32_t>(rects[0].right) == targetWidth) &&
        (static_cast<uint32_t>(rects[0].bottom) == targetHeight);

    if (isFullTarget) {
        if (doColor) {
            context_->ClearRenderTargetView(targetRtv, colorRgba);
        }
        if (doDepth || doStencil) {
            UINT clearFlags = 0u;
            if (doDepth) clearFlags |= D3D11_CLEAR_DEPTH;
            if (doStencil) clearFlags |= D3D11_CLEAR_STENCIL;
            if (clearFlags != 0u) {
                context_->ClearDepthStencilView(targetDsv, clearFlags, clampedDepth, clearStencilValue);
            }
        }
        return true;
    }

    // Sub-rectangle clear via clipped fullscreen triangle per rect on base D3D11.0.
    if (!clearVs_ || !clearPs_ || !clearCb_ || !clearNoColorBs_ || !clearDepthDss_ ||
        !presentRs_ || !presentBs_ || !presentDss_) {
        return false;
    }

    ClearConstantData cb{};
    if (colorRgba) {
        cb.color[0] = colorRgba[0];
        cb.color[1] = colorRgba[1];
        cb.color[2] = colorRgba[2];
        cb.color[3] = colorRgba[3];
    }
    cb.depth = clampedDepth;
    context_->UpdateSubresource(clearCb_, 0u, nullptr, &cb, 0u, 0u);

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (doColor) {
        context_->OMSetRenderTargets(1u, &targetRtv, doDepth ? targetDsv : nullptr);
    } else {
        context_->OMSetRenderTargets(0u, nullptr, doDepth ? targetDsv : nullptr);
    }

    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(doDepth ? clearDepthDss_ : presentDss_, 0u);
    context_->OMSetBlendState(doColor ? presentBs_ : clearNoColorBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(clearVs_, nullptr, 0u);
    context_->VSSetConstantBuffers(0u, 1u, &clearCb_);
    context_->PSSetShader(doColor ? clearPs_ : nullptr, nullptr, 0u);
    context_->PSSetConstantBuffers(0u, 1u, &clearCb_);

    for (uint32_t i = 0u; i < rectCount; ++i) {
        const RECT& r = rects[i];
        if (r.left >= r.right || r.top >= r.bottom) {
            continue;
        }
        D3D11_VIEWPORT vp{};
        vp.TopLeftX = static_cast<float>(r.left);
        vp.TopLeftY = static_cast<float>(r.top);
        vp.Width = static_cast<float>(r.right - r.left);
        vp.Height = static_cast<float>(r.bottom - r.top);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        context_->RSSetViewports(1u, &vp);
        context_->Draw(3u, 0u);
    }

    UnbindPipelineViews();
    return true;
}

void D3D11Backend::ExitFullscreenIfActive() {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!swapChain_) return;

    BOOL isFullscreen = FALSE;
    IDXGIOutput* targetOutput = nullptr;
    if (SUCCEEDED(swapChain_->GetFullscreenState(&isFullscreen, &targetOutput))) {
        SafeRelease(targetOutput);
        if (isFullscreen != FALSE) {
            const HRESULT hr = swapChain_->SetFullscreenState(FALSE, nullptr);
            if (FAILED(hr)) {
                BW_LOG_WARN("IDXGISwapChain::SetFullscreenState(FALSE) failed (hr=0x%08X)", static_cast<unsigned>(hr));
            }
        }
    }
    swapChainExclusive_ = false;
}

void D3D11Backend::ReleaseSwapChain() {
    if (context_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
    }
#ifdef BW_ENABLE_CAPTURE_AB
    ReleaseCaptureScratchTargets();
#endif
    SafeRelease(backBufferRtv_);
    if (swapChain_) {
        ExitFullscreenIfActive();
        SafeRelease(swapChain_);
    }
    swapChainHwnd_ = nullptr;
    swapChainWidth_ = 0;
    swapChainHeight_ = 0;
    swapChainExclusive_ = false;
}

bool D3D11Backend::CreateBackBufferRtv() {
    SafeRelease(backBufferRtv_);
    if (!swapChain_ || !device_) return false;

    ID3D11Texture2D* backBuf = nullptr;
    HRESULT hr = swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf));
    if (FAILED(hr) || !backBuf) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("IDXGISwapChain::GetBuffer(0) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_->CreateRenderTargetView(backBuf, nullptr, &backBufferRtv_);
    SafeRelease(backBuf);
    if (FAILED(hr) || !backBufferRtv_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR("CreateRenderTargetView(backBuffer) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    return true;
}

bool D3D11Backend::EnsureSwapChain(HWND hwnd, uint32_t width, uint32_t height, bool exclusiveFullscreen) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost()) return false;
    if (!hwnd || !IsWindow(hwnd) || width == 0u || height == 0u) return false;

    const bool wantDxgiFullscreen =
        exclusiveFullscreen &&
        driverType_ != D3D_DRIVER_TYPE_WARP &&
        IsWindowVisible(hwnd) != FALSE;

    if (swapChain_ != nullptr && swapChainHwnd_ == hwnd) {
        // Handle fullscreen transition if mode changed.
        bool fullscreenChanged = false;
        if (swapChainExclusive_ != wantDxgiFullscreen) {
            if (!wantDxgiFullscreen) {
                ExitFullscreenIfActive();
                fullscreenChanged = true;
            } else {
                const HRESULT fsHr = swapChain_->SetFullscreenState(TRUE, nullptr);
                if (SUCCEEDED(fsHr)) {
                    swapChainExclusive_ = true;
                    fullscreenChanged = true;
                } else {
                    BW_LOG_WARN(
                        "IDXGISwapChain::SetFullscreenState(TRUE) declined (hr=0x%08X); staying windowed",
                        static_cast<unsigned>(fsHr)
                    );
                }
            }
        }

        if (!fullscreenChanged && swapChainWidth_ == width && swapChainHeight_ == height && backBufferRtv_ != nullptr) {
            return true;
        }

        // Unbind and release RTV prior to ResizeBuffers.
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        SafeRelease(backBufferRtv_);

        const HRESULT hr = swapChain_->ResizeBuffers(
            0u,
            width,
            height,
            DXGI_FORMAT_UNKNOWN,
            swapChainFlags_
        );
        if (FAILED(hr)) {
            CheckDeviceRemoved(hr);
            BW_LOG_ERROR(
                "IDXGISwapChain::ResizeBuffers(%ux%u) failed (hr=0x%08X)",
                static_cast<unsigned>(width),
                static_cast<unsigned>(height),
                static_cast<unsigned>(hr)
            );
            return false;
        }

        if (!CreateBackBufferRtv()) {
            return false;
        }

#ifdef BW_ENABLE_CAPTURE_AB
        if (swapChainWidth_ != width || swapChainHeight_ != height) {
            ReleaseCaptureScratchTargets();
        }
#endif
        swapChainWidth_ = width;
        swapChainHeight_ = height;
        ++stats_.resizeCalls;
        BW_LOG_INFO(
            "D3D11 swapchain resized to %ux%u (exclusive=%d)",
            static_cast<unsigned>(width),
            static_cast<unsigned>(height),
            swapChainExclusive_ ? 1 : 0
        );
        return true;
    }

    // Create new swapchain (or recreate for a different HWND).
    ReleaseSwapChain();

    DXGI_SWAP_CHAIN_DESC scDesc{};
    scDesc.BufferDesc.Width = width;
    scDesc.BufferDesc.Height = height;
    scDesc.BufferDesc.RefreshRate.Numerator = 0u;
    scDesc.BufferDesc.RefreshRate.Denominator = 1u;
    scDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scDesc.SampleDesc.Count = 1u;
    scDesc.SampleDesc.Quality = 0u;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 1u;
    scDesc.OutputWindow = hwnd;
    scDesc.Windowed = TRUE;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    scDesc.Flags = swapChainFlags_;

    HRESULT hr = dxgiFactory_->CreateSwapChain(device_, &scDesc, &swapChain_);
    if (FAILED(hr) || !swapChain_) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR(
            "IDXGIFactory::CreateSwapChain(%ux%u, hwnd=0x%08X) failed (hr=0x%08X)",
            static_cast<unsigned>(width),
            static_cast<unsigned>(height),
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(hwnd)),
            static_cast<unsigned>(hr)
        );
        return false;
    }

    // Prevent DXGI from hijacking Alt+Enter or mutating window styles behind soa.exe's back.
    dxgiFactory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);

    swapChainHwnd_ = hwnd;
    swapChainWidth_ = width;
    swapChainHeight_ = height;
    swapChainExclusive_ = false;

    if (wantDxgiFullscreen) {
        const HRESULT fsHr = swapChain_->SetFullscreenState(TRUE, nullptr);
        if (SUCCEEDED(fsHr)) {
            swapChainExclusive_ = true;
            // Resize buffers to match the requested fullscreen resolution after mode transition.
            const HRESULT rHr = swapChain_->ResizeBuffers(0u, width, height, DXGI_FORMAT_UNKNOWN, swapChainFlags_);
            if (FAILED(rHr)) {
                BW_LOG_WARN("Post-fullscreen ResizeBuffers failed (hr=0x%08X)", static_cast<unsigned>(rHr));
            }
        } else {
            BW_LOG_WARN(
                "IDXGISwapChain::SetFullscreenState(TRUE) declined (hr=0x%08X); continuing in borderless/windowed swapchain",
                static_cast<unsigned>(fsHr)
            );
        }
    }

    if (!CreateBackBufferRtv()) {
        ReleaseSwapChain();
        return false;
    }

    BW_LOG_INFO(
        "D3D11 swapchain created: %ux%u, hwnd=0x%08X, exclusive=%d",
        static_cast<unsigned>(width),
        static_cast<unsigned>(height),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(hwnd)),
        swapChainExclusive_ ? 1 : 0
    );
    return true;
}

// ---------------------------------------------------------------------------
// Render-thread lazy GPU texture / RTV / DSV synchronization
// ---------------------------------------------------------------------------

bool D3D11Backend::SyncSurfaceTextureLocked(
    Dx7Surface* surface,
    bool wantRenderTarget,
    ComRef<ID3D11ShaderResourceView>* outSrv,
    ComRef<ID3D11RenderTargetView>* outRtv,
    ComRef<ID3D11Texture2D>* outTex
) {
    if (outSrv) outSrv->Reset();
    if (outRtv) outRtv->Reset();
    if (outTex) outTex->Reset();

    if (!IsInitialized() || IsDeviceLost() || !surface) {
        return false;
    }
    if (IsDepthFormat(surface->GetPixelFormatEnum())) {
        return false;
    }

    ++stats_.syncCalls;

    // Collect mip chain starting at surface (levels 0..mipCount-1).
    std::vector<Dx7Surface*> levels;
    levels.reserve(12);
    for (Dx7Surface* cur = surface; cur != nullptr; cur = cur->GetNextMipLevel()) {
        levels.push_back(cur);
    }
    if (levels.empty()) {
        return false;
    }

    const uint32_t rootW = surface->GetWidth();
    const uint32_t rootH = surface->GetHeight();
    const uint32_t levelCount = static_cast<uint32_t>(levels.size());
    const DDSCAPS2 rootCaps = surface->GetCapsStruct();
    const bool needRtv = wantRenderTarget || (outRtv != nullptr) ||
        ((rootCaps.dwCaps & (kDDSCAPS_3DDEVICE | kDDSCAPS_BACKBUFFER | kDDSCAPS_PRIMARYSURFACE)) != 0u);

    const bool rootHasCk = surface->HasSrcBltColorKey();
    const DDCOLORKEY rootCk = rootHasCk ? surface->GetSrcBltColorKey() : DDCOLORKEY{};

    Dx7Surface::GpuCache& gpu = surface->GpuCacheRef();
    std::lock_guard<std::mutex> gpuLock(surface->GpuMutex());

    const bool needsCreate =
        (gpu.deviceTag != device_) ||
        (gpu.texture == nullptr) ||
        (gpu.srv == nullptr) ||
        (gpu.width != rootW) ||
        (gpu.height != rootH) ||
        (gpu.mipCount != levelCount) ||
        (needRtv && gpu.rtv == nullptr);

    if (needsCreate) {
        gpu.ReleaseAll();

        D3D11_TEXTURE2D_DESC texDesc{};
        texDesc.Width = rootW;
        texDesc.Height = rootH;
        texDesc.MipLevels = levelCount;
        texDesc.ArraySize = 1u;
        texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texDesc.SampleDesc.Count = 1u;
        texDesc.SampleDesc.Quality = 0u;
        texDesc.Usage = D3D11_USAGE_DEFAULT;
        texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (needRtv ? D3D11_BIND_RENDER_TARGET : 0u);
        texDesc.CPUAccessFlags = 0u;
        texDesc.MiscFlags = 0u;

        HRESULT hr = device_->CreateTexture2D(&texDesc, nullptr, &gpu.texture);
        if (FAILED(hr) || !gpu.texture) {
            CheckDeviceRemoved(hr);
            BW_LOG_ERROR(
                "CreateTexture2D(%ux%u, mips=%u) failed (hr=0x%08X)",
                static_cast<unsigned>(rootW),
                static_cast<unsigned>(rootH),
                static_cast<unsigned>(levelCount),
                static_cast<unsigned>(hr)
            );
            return false;
        }
        TrackGpuResourceCreated(1);

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0u;
        srvDesc.Texture2D.MipLevels = levelCount;

        hr = device_->CreateShaderResourceView(gpu.texture, &srvDesc, &gpu.srv);
        if (FAILED(hr) || !gpu.srv) {
            CheckDeviceRemoved(hr);
            gpu.ReleaseAll();
            BW_LOG_ERROR("CreateShaderResourceView failed (hr=0x%08X)", static_cast<unsigned>(hr));
            return false;
        }
        TrackGpuResourceCreated(1);

        if (needRtv) {
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
            rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rtvDesc.Texture2D.MipSlice = 0u;

            hr = device_->CreateRenderTargetView(gpu.texture, &rtvDesc, &gpu.rtv);
            if (FAILED(hr) || !gpu.rtv) {
                CheckDeviceRemoved(hr);
                gpu.ReleaseAll();
                BW_LOG_ERROR("CreateRenderTargetView(surface) failed (hr=0x%08X)", static_cast<unsigned>(hr));
                return false;
            }
            TrackGpuResourceCreated(1);
        }

        gpu.deviceTag = device_;
        gpu.width = rootW;
        gpu.height = rootH;
        gpu.mipCount = levelCount;
        gpu.uploadedMipGens.assign(levelCount, 0u);
        gpu.uploadedHasRootColorKey = false;
        gpu.uploadedRootColorKey = DDCOLORKEY{};
        ++stats_.textureAllocations;
    }

    const bool rootColorKeyChanged =
        (gpu.uploadedHasRootColorKey != rootHasCk) ||
        (rootHasCk &&
         (gpu.uploadedRootColorKey.dwColorSpaceLowValue != rootCk.dwColorSpaceLowValue ||
          gpu.uploadedRootColorKey.dwColorSpaceHighValue != rootCk.dwColorSpaceHighValue));

    for (uint32_t i = 0; i < levelCount; ++i) {
        if (i == 0u && gpu.gpuAuthoritative) {
            // Preserve GPU-rendered backbuffer / RTT mip 0; never clobber with stale CPU pixels.
            continue;
        }
        Dx7Surface* mip = levels[i];
        const uint64_t currentGen = mip->GetDirtyGeneration();
        const bool inheritsRootCk = (i == 0u) || !mip->HasSrcBltColorKey();
        const bool dirty = (gpu.uploadedMipGens[i] != currentGen) ||
                           (rootColorKeyChanged && inheritsRootCk);

        if (!dirty) {
            continue;
        }

        uint32_t mw = 0u;
        uint32_t mh = 0u;
        uint64_t snapGen = 0u;
        const DDCOLORKEY* fallbackCk = (i > 0u && rootHasCk) ? &rootCk : nullptr;
        if (!mip->CopyPixelsAsRgba8WithFallbackColorKey(uploadScratch_, mw, mh, snapGen, fallbackCk)) {
            BW_LOG_WARN("SyncSurfaceTexture: RGBA8 snapshot failed for mip %u", static_cast<unsigned>(i));
            continue;
        }

        context_->UpdateSubresource(
            gpu.texture,
            i,
            nullptr,
            uploadScratch_.data(),
            mw * 4u,
            0u
        );
        gpu.uploadedMipGens[i] = snapGen;
        ++stats_.mipUploads;
    }

    gpu.uploadedHasRootColorKey = rootHasCk;
    gpu.uploadedRootColorKey = rootCk;

    if (outSrv) {
        *outSrv = ComRef<ID3D11ShaderResourceView>::CopyFrom(gpu.srv);
    }
    if (outRtv) {
        *outRtv = ComRef<ID3D11RenderTargetView>::CopyFrom(gpu.rtv);
    }
    if (outTex) {
        *outTex = ComRef<ID3D11Texture2D>::CopyFrom(gpu.texture);
    }
    return gpu.srv != nullptr;
}

ComRef<ID3D11ShaderResourceView> D3D11Backend::AcquireSurfaceTextureSrv(
    Dx7Surface* surface,
    bool wantRenderTarget
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    ComRef<ID3D11ShaderResourceView> srv;
    (void)SyncSurfaceTextureLocked(surface, wantRenderTarget, &srv, nullptr, nullptr);
    return srv;
}

ID3D11ShaderResourceView* D3D11Backend::SyncSurfaceTexture(Dx7Surface* surface, bool wantRenderTarget) {
    return AcquireSurfaceTextureSrv(surface, wantRenderTarget).Get();
}

ComRef<ID3D11RenderTargetView> D3D11Backend::AcquireSurfaceRtv(Dx7Surface* surface) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    ComRef<ID3D11RenderTargetView> rtv;
    (void)SyncSurfaceTextureLocked(surface, /*wantRenderTarget=*/true, nullptr, &rtv, nullptr);
    return rtv;
}

ID3D11RenderTargetView* D3D11Backend::EnsureSurfaceRtv(Dx7Surface* surface) {
    return AcquireSurfaceRtv(surface).Get();
}

bool D3D11Backend::EnsureSurfaceDepthLocked(
    Dx7Surface* surface,
    bool shaderReadable,
    ComRef<ID3D11DepthStencilView>* outDsv,
    ComRef<ID3D11ShaderResourceView>* outDepthSrv,
    ComRef<ID3D11Texture2D>* outDepthTex
) {
    if (outDsv) outDsv->Reset();
    if (outDepthSrv) outDepthSrv->Reset();
    if (outDepthTex) outDepthTex->Reset();

    if (!IsInitialized() || IsDeviceLost() || !surface) {
        return false;
    }
    const PixelFormat fmt = surface->GetPixelFormatEnum();
    if (!IsDepthFormat(fmt)) {
        return false;
    }

    const DXGI_FORMAT fallbackDxgiFmt = PixelFormatToDxgi(fmt);
    if (fallbackDxgiFmt == DXGI_FORMAT_UNKNOWN) {
        return false;
    }

    const uint32_t w = surface->GetWidth();
    const uint32_t h = surface->GetHeight();
    if (w == 0u || h == 0u) {
        return false;
    }

    Dx7Surface::GpuCache& gpu = surface->GpuCacheRef();
    std::lock_guard<std::mutex> gpuLock(surface->GpuMutex());

    auto populateOutputs = [&]() noexcept {
        if (outDsv) {
            *outDsv = ComRef<ID3D11DepthStencilView>::CopyFrom(gpu.dsv);
        }
        if (outDepthSrv) {
            *outDepthSrv = ComRef<ID3D11ShaderResourceView>::CopyFrom(gpu.srv);
        }
        if (outDepthTex) {
            *outDepthTex = ComRef<ID3D11Texture2D>::CopyFrom(gpu.depthTexture);
        }
    };

    const bool hasValidDsv =
        (gpu.deviceTag == device_) &&
        (gpu.depthTexture != nullptr) &&
        (gpu.dsv != nullptr) &&
        (gpu.width == w) &&
        (gpu.height == h) &&
        (!shaderReadable || gpu.srv != nullptr || gpu.depthSrvUnavailable);
    if (hasValidDsv) {
        populateOutputs();
        return true;
    }

    UnbindPipelineViews();
    gpu.ReleaseAll();

    bool depthSrvFailed = false;
    if (shaderReadable) {
        D3D11_TEXTURE2D_DESC depthDesc{};
        depthDesc.Width = w;
        depthDesc.Height = h;
        depthDesc.MipLevels = 1u;
        depthDesc.ArraySize = 1u;
        depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
        depthDesc.SampleDesc.Count = 1u;
        depthDesc.SampleDesc.Quality = 0u;
        depthDesc.Usage = D3D11_USAGE_DEFAULT;
        depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

        HRESULT hr = device_->CreateTexture2D(&depthDesc, nullptr, &gpu.depthTexture);
        if (SUCCEEDED(hr) && gpu.depthTexture != nullptr) {
            TrackGpuResourceCreated(1);

            D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
            dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
            dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            dsvDesc.Texture2D.MipSlice = 0u;

            hr = device_->CreateDepthStencilView(gpu.depthTexture, &dsvDesc, &gpu.dsv);
            if (SUCCEEDED(hr) && gpu.dsv != nullptr) {
                TrackGpuResourceCreated(1);

                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
                srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                srvDesc.Texture2D.MostDetailedMip = 0u;
                srvDesc.Texture2D.MipLevels = 1u;

                hr = forceDepthSrvFailureForTest_.load(std::memory_order_acquire)
                    ? E_FAIL
                    : device_->CreateShaderResourceView(gpu.depthTexture, &srvDesc, &gpu.srv);
                if (SUCCEEDED(hr) && gpu.srv != nullptr) {
                    TrackGpuResourceCreated(1);
                    gpu.deviceTag = device_;
                    gpu.width = w;
                    gpu.height = h;
                    gpu.mipCount = 1u;
                    gpu.depthSrvUnavailable = false;
                    populateOutputs();
                    return true;
                }
            }

            CheckDeviceRemoved(hr);
            BW_LOG_WARN(
                "Shader-readable R32_TYPELESS depth allocation (%ux%u) failed (hr=0x%08X); falling back to DSV-only",
                static_cast<unsigned>(w),
                static_cast<unsigned>(h),
                static_cast<unsigned>(hr)
            );
            gpu.ReleaseAll();
            depthSrvFailed = true;
        } else {
            CheckDeviceRemoved(hr);
            BW_LOG_WARN(
                "CreateTexture2D(R32_TYPELESS depth %ux%u) failed (hr=0x%08X); falling back to DSV-only",
                static_cast<unsigned>(w),
                static_cast<unsigned>(h),
                static_cast<unsigned>(hr)
            );
            depthSrvFailed = true;
        }
    }

    D3D11_TEXTURE2D_DESC depthDesc{};
    depthDesc.Width = w;
    depthDesc.Height = h;
    depthDesc.MipLevels = 1u;
    depthDesc.ArraySize = 1u;
    depthDesc.Format = fallbackDxgiFmt;
    depthDesc.SampleDesc.Count = 1u;
    depthDesc.SampleDesc.Quality = 0u;
    depthDesc.Usage = D3D11_USAGE_DEFAULT;
    depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    HRESULT hr = device_->CreateTexture2D(&depthDesc, nullptr, &gpu.depthTexture);
    if (FAILED(hr) || !gpu.depthTexture) {
        CheckDeviceRemoved(hr);
        BW_LOG_ERROR(
            "CreateTexture2D(depth %ux%u, fmt=%u) failed (hr=0x%08X)",
            static_cast<unsigned>(w),
            static_cast<unsigned>(h),
            static_cast<unsigned>(fallbackDxgiFmt),
            static_cast<unsigned>(hr)
        );
        return false;
    }
    TrackGpuResourceCreated(1);

    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = fallbackDxgiFmt;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    dsvDesc.Texture2D.MipSlice = 0u;

    hr = device_->CreateDepthStencilView(gpu.depthTexture, &dsvDesc, &gpu.dsv);
    if (FAILED(hr) || !gpu.dsv) {
        CheckDeviceRemoved(hr);
        gpu.ReleaseAll();
        BW_LOG_ERROR("CreateDepthStencilView failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    TrackGpuResourceCreated(1);

    gpu.deviceTag = device_;
    gpu.width = w;
    gpu.height = h;
    gpu.mipCount = 1u;
    gpu.depthSrvUnavailable = depthSrvFailed;
    populateOutputs();
    return true;
}

ComRef<ID3D11DepthStencilView> D3D11Backend::AcquireSurfaceDsv(Dx7Surface* surface, bool shaderReadable) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    ComRef<ID3D11DepthStencilView> dsv;
    (void)EnsureSurfaceDepthLocked(surface, shaderReadable, &dsv, nullptr, nullptr);
    return dsv;
}

ID3D11DepthStencilView* D3D11Backend::EnsureSurfaceDsv(Dx7Surface* surface, bool shaderReadable) {
    return AcquireSurfaceDsv(surface, shaderReadable).Get();
}

ComRef<ID3D11ShaderResourceView> D3D11Backend::AcquireSurfaceDepthSrv(Dx7Surface* surface) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    ComRef<ID3D11ShaderResourceView> depthSrv;
    (void)EnsureSurfaceDepthLocked(surface, /*shaderReadable=*/true, nullptr, &depthSrv, nullptr);
    return depthSrv;
}

ID3D11ShaderResourceView* D3D11Backend::EnsureSurfaceDepthSrv(Dx7Surface* surface) {
    return AcquireSurfaceDepthSrv(surface).Get();
}

bool D3D11Backend::ExecuteSsaoPass(
    Dx7Surface* targetSurface,
    Dx7Surface* depthSurface,
    const D3DMATRIX& proj,
    const D3DVIEWPORT7& viewport,
    float ssaoStrength
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !ArePostProcessShadersReady() ||
        !presentRs_ || !presentDss_ || !presentBs_ || !pointSampler_ || !linearSampler_) {
        return false;
    }
    if (!targetSurface || !depthSurface || !std::isfinite(ssaoStrength) || ssaoStrength <= 0.0f) {
        return false;
    }

    const uint32_t rtW = targetSurface->GetWidth();
    const uint32_t rtH = targetSurface->GetHeight();
    const uint32_t depthW = depthSurface->GetWidth();
    const uint32_t depthH = depthSurface->GetHeight();
    if (rtW == 0u || rtH == 0u || depthW != rtW || depthH != rtH) {
        return false;
    }

    // Clamp 3D viewport to render-target bounds (fallback to full target if unset).
    uint32_t vpX = 0u;
    uint32_t vpY = 0u;
    uint32_t vpW = rtW;
    uint32_t vpH = rtH;
    if (viewport.dwWidth > 0u && viewport.dwHeight > 0u) {
        const uint32_t l = std::min<uint32_t>(viewport.dwX, rtW);
        const uint32_t t = std::min<uint32_t>(viewport.dwY, rtH);
        const uint32_t r = std::min<uint32_t>(l + viewport.dwWidth, rtW);
        const uint32_t b = std::min<uint32_t>(t + viewport.dwHeight, rtH);
        if (l < r && t < b) {
            vpX = l;
            vpY = t;
            vpW = r - l;
            vpH = b - t;
        }
    }

    D3DMATRIX invProj{};
    if (!InvertD3DMatrix(proj, invProj)) {
        return false;
    }

    auto reconstructCenterZ = [&](float ndcZ) noexcept -> float {
        const float z = ndcZ * invProj.m[2][2] + invProj.m[3][2];
        const float w = ndcZ * invProj.m[2][3] + invProj.m[3][3];
        return (std::fabs(w) > 1.0e-7f) ? (z / w) : z;
    };
    const float zNear = reconstructCenterZ(0.0f);
    const float zFar = reconstructCenterZ(0.99f);
    if (!std::isfinite(zNear) || !std::isfinite(zFar) || std::fabs(zFar - zNear) < 1.0e-5f) {
        return false;
    }
    const float forwardZSign = (zFar >= zNear) ? 1.0f : -1.0f;
    const bool isOrtho =
        (std::fabs(proj.m[2][3]) < 1.0e-5f) &&
        (std::fabs(proj.m[3][3] - 1.0f) < 1.0e-4f);

    ComRef<ID3D11RenderTargetView> targetRtv = AcquireSurfaceRtv(targetSurface);
    ComRef<ID3D11ShaderResourceView> depthSrv = AcquireSurfaceDepthSrv(depthSurface);
    if (!targetRtv || !depthSrv) {
        return false;
    }
    if (!EnsureSsaoTargets(vpW, vpH)) {
        return false;
    }

    auto uploadSsaoCb = [&](const SsaoConstants& cb) -> bool {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context_->Map(ssaoCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            CheckDeviceRemoved(hr);
            return false;
        }
        std::memcpy(mapped.pData, &cb, sizeof(SsaoConstants));
        context_->Unmap(ssaoCb_, 0u);
        return true;
    };

    SsaoConstants cb{};
    cb.proj = proj;
    cb.invProj = invProj;
    cb.vpUvRect[0] = static_cast<float>(vpX) / static_cast<float>(rtW);
    cb.vpUvRect[1] = static_cast<float>(vpY) / static_cast<float>(rtH);
    cb.vpUvRect[2] = static_cast<float>(vpW) / static_cast<float>(rtW);
    cb.vpUvRect[3] = static_cast<float>(vpH) / static_cast<float>(rtH);
    cb.texelSize[0] = 1.0f / static_cast<float>(depthW);
    cb.texelSize[1] = 1.0f / static_cast<float>(depthH);
    cb.texelSize[2] = 1.0f / static_cast<float>(ssaoWidth_);
    cb.texelSize[3] = 1.0f / static_cast<float>(ssaoHeight_);
    cb.params[0] = 1.2f;                                        // world-scaled contact shadow radius
    cb.params[1] = 0.035f;                                      // base self-occlusion depth bias
    cb.params[2] = std::clamp(ssaoStrength, 0.0f, 1.5f);        // SsaoStrength
    cb.params[3] = forwardZSign;                                // +1 LH, -1 RH/neg-Z ortho
    cb.blurParams[0] = 1.0f;
    cb.blurParams[1] = 0.0f;
    cb.blurParams[2] = isOrtho ? 1.0f : 0.0f;
    cb.blurParams[3] = 0.35f;                                   // minAo floor (never crushes to black)

    D3D11_VIEWPORT halfVp{};
    halfVp.TopLeftX = 0.0f;
    halfVp.TopLeftY = 0.0f;
    halfVp.Width = static_cast<float>(ssaoWidth_);
    halfVp.Height = static_cast<float>(ssaoHeight_);
    halfVp.MinDepth = 0.0f;
    halfVp.MaxDepth = 1.0f;

    D3D11_VIEWPORT fullVp{};
    fullVp.TopLeftX = static_cast<float>(vpX);
    fullVp.TopLeftY = static_cast<float>(vpY);
    fullVp.Width = static_cast<float>(vpW);
    fullVp.Height = static_cast<float>(vpH);
    fullVp.MinDepth = 0.0f;
    fullVp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ID3D11SamplerState* samplers[2] = {pointSampler_, linearSampler_};

    // Unbind DSV before reading depth SRV to prevent D3D11 SRV/DSV hazards.
    UnbindPipelineViews();

    // Pass 1: Half-res rotated Poisson hemisphere SSAO into ssaoRawRtv_.
    if (!uploadSsaoCb(cb)) {
        UnbindPipelineViews();
        return false;
    }
    context_->OMSetRenderTargets(1u, &ssaoRawRtv_, nullptr);
    context_->RSSetViewports(1u, &halfVp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(presentBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(postVs_, nullptr, 0u);
    context_->PSSetShader(ssaoPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(0u, 1u, &ssaoCb_);
    context_->PSSetSamplers(0u, 2u, samplers);
    {
        ID3D11ShaderResourceView* srvs[2] = {depthSrv.Get(), nullptr};
        context_->PSSetShaderResources(0u, 2u, srvs);
    }
    context_->Draw(3u, 0u);
    UnbindPipelineViews();

    // Pass 2: Horizontal depth-aware bilateral blur (ssaoRawSrv_ -> ssaoBlurRtv_).
    cb.blurParams[0] = 1.0f;
    cb.blurParams[1] = 0.0f;
    if (!uploadSsaoCb(cb)) {
        UnbindPipelineViews();
        return false;
    }
    context_->OMSetRenderTargets(1u, &ssaoBlurRtv_, nullptr);
    context_->RSSetViewports(1u, &halfVp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(presentBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(postVs_, nullptr, 0u);
    context_->PSSetShader(ssaoBlurPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(0u, 1u, &ssaoCb_);
    context_->PSSetSamplers(0u, 2u, samplers);
    {
        ID3D11ShaderResourceView* srvs[2] = {depthSrv.Get(), ssaoRawSrv_};
        context_->PSSetShaderResources(0u, 2u, srvs);
    }
    context_->Draw(3u, 0u);
    UnbindPipelineViews();

    // Pass 3: Vertical depth-aware bilateral blur (ssaoBlurSrv_ -> ssaoRawRtv_).
    cb.blurParams[0] = 0.0f;
    cb.blurParams[1] = 1.0f;
    if (!uploadSsaoCb(cb)) {
        UnbindPipelineViews();
        return false;
    }
    context_->OMSetRenderTargets(1u, &ssaoRawRtv_, nullptr);
    context_->RSSetViewports(1u, &halfVp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(presentBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(postVs_, nullptr, 0u);
    context_->PSSetShader(ssaoBlurPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(0u, 1u, &ssaoCb_);
    context_->PSSetSamplers(0u, 2u, samplers);
    {
        ID3D11ShaderResourceView* srvs[2] = {depthSrv.Get(), ssaoBlurSrv_};
        context_->PSSetShaderResources(0u, 2u, srvs);
    }
    context_->Draw(3u, 0u);
    UnbindPipelineViews();

    // Pass 4: Multiplicative composite directly onto 3D world color buffer (no extra color copy).
    ID3D11RenderTargetView* targetRtvPtr = targetRtv.Get();
    context_->OMSetRenderTargets(1u, &targetRtvPtr, nullptr);
    context_->RSSetViewports(1u, &fullVp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(ssaoMultiplyBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(postVs_, nullptr, 0u);
    context_->PSSetShader(ssaoCompositePs_, nullptr, 0u);
    context_->PSSetConstantBuffers(0u, 1u, &ssaoCb_);
    context_->PSSetSamplers(0u, 2u, samplers);
    {
        ID3D11ShaderResourceView* srvs[2] = {depthSrv.Get(), ssaoRawSrv_};
        context_->PSSetShaderResources(0u, 2u, srvs);
    }
    context_->Draw(3u, 0u);

    // Immediately unbind depth SRV and RTV so subsequent weather/particles/GUI can rebind DSV cleanly.
    UnbindPipelineViews();
    targetSurface->MarkGpuAuthoritative();
    ++stats_.ssaoPassesRendered;
    return true;
}

bool D3D11Backend::ExecuteGrassPass(const GrassFrameInput& input) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !grassPass_.IsReady()) {
        return false;
    }
    if (!input.targetRtv || !input.targetDsv || !input.terrainDraws || input.terrainDrawCount == 0u) {
        return false;
    }

    const bool csmReadyForGrass =
        input.csmActive &&
        input.csmFrame != nullptr &&
        input.csmFrame->valid &&
        csmSrv_ != nullptr &&
        csmCmpSampler_ != nullptr &&
        csmTerrainCb_ != nullptr;

    CsmTerrainConstants grassCsmCb{};
    PopulateCsmTerrainConstants(
        csmReadyForGrass ? input.csmFrame : nullptr,
        csmReadyForGrass,
        /*isTerrainDraw=*/false,
        /*isTransformed2D=*/false,
        /*hasNormal=*/true,
        grassCsmCb,
        &input.terrainCfg,
        input.cameraWorldPos,
        input.sunDir,
        input.dynamicLightsActive
    );
    if (csmTerrainCb_ != nullptr && !UpdateCsmTerrainConstants(grassCsmCb)) {
        return false;
    }

    GrassFrameInput localInput = input;
    localInput.csmActive = csmReadyForGrass;
    localInput.csmSrv = csmReadyForGrass ? csmSrv_ : nullptr;
    localInput.csmCmpSampler = csmReadyForGrass ? csmCmpSampler_ : nullptr;
    localInput.csmTerrainCb = csmTerrainCb_;
    localInput.dynamicLightsCb = dynamicLightsCb_;
    localInput.rotorShadowCb = rotorShadowCb_;
    if (localInput.blastMaskCb == nullptr) {
        localInput.blastMaskCb = blastMask_.GetConstantBuffer();
    }
    if (localInput.blastMaskSrv == nullptr) {
        localInput.blastMaskSrv = blastMask_.GetSrv();
    }
    if (localInput.blastMaskSamp == nullptr) {
        localInput.blastMaskSamp = blastMask_.GetSampler();
    }
    if (localInput.assetManager == nullptr) {
        localInput.assetManager = &assetManager_;
    }
    if (overrideAssetBaseDir_) {
        localInput.assetBaseDir = assetBaseDirOverride_;
        localInput.useAssetBaseDirOverride = true;
    } else if (!localInput.useAssetBaseDirOverride && localInput.assetBaseDir.empty()) {
        localInput.assetBaseDir = GetDx7BaseDirectory();
    }

    UnbindPipelineViews();
    GrassPassStats passStats{};
    const bool drew = grassPass_.Execute(device_, context_, localInput, &passStats);
    UnbindPipelineViews();

    if (drew) {
        stats_.grassPassesRendered += passStats.passesRendered;
        stats_.grassDrawCalls += passStats.drawCallsIssued;
        stats_.grassTuftsSubmitted += passStats.tuftsSubmitted;
    }
    return drew;
}

bool D3D11Backend::HasInstancedMeshOverrides() {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    return instancedMeshPass_.HasOverrides(GetEffectiveAssetBaseDir());
}

void D3D11Backend::BeginInstancedMeshFrameBatches(size_t drawCount) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return;
    }
    instancedMeshPass_.BeginFrameBatches(drawCount);
}

void D3D11Backend::ClearInstancedMeshFrameBatches() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    instancedMeshPass_.ClearFrameBatches();
}

bool D3D11Backend::HasQueuedInstancedMeshes() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    return instancedMeshPass_.HasQueuedInstances();
}

bool D3D11Backend::HasQueuedInstancedSubmeshesForFilter(
    InstancedMeshSubmeshFilter filter
) const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    return instancedMeshPass_.HasQueuedSubmeshesForFilter(filter);
}

bool D3D11Backend::IsInstancedMeshDrawSkipped(size_t drawIndex) const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    return instancedMeshPass_.IsDrawSkipped(drawIndex);
}

bool D3D11Backend::TryInterceptInstancedMeshDraw(
    size_t drawIndex,
    uint32_t modelTagHash,
    std::string_view textureKey,
    std::string_view biome,
    const D3DMATRIX& stateWorld,
    const float fowRgb[3],
    float fadeAlpha,
    const NormalizedFfpVertex* recordedVerts,
    uint32_t recordedVertCount,
    bool& outShouldSkip
) {
    outShouldSkip = false;
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    const std::wstring baseDir = GetEffectiveAssetBaseDir();
    InstancedMeshStats passStats{};
    const bool intercepted = instancedMeshPass_.TryInterceptDraw(
        device_,
        assetManager_,
        baseDir,
        drawIndex,
        modelTagHash,
        textureKey,
        biome,
        stateWorld,
        fowRgb,
        fadeAlpha,
        recordedVerts,
        recordedVertCount,
        outShouldSkip,
        &passStats
    );
    if (passStats.drawsHidden > 0u) {
        stats_.instancedMeshHidden += passStats.drawsHidden;
    }
    return intercepted;
}

bool D3D11Backend::ExecuteInstancedMeshCsmPass(
    const D3DMATRIX& cascadeLightViewProj,
    const float csmCameraPos[3],
    float simTimeSec,
    float windScale,
    const std::vector<BwDx7GrassBender>* submittedBenders,
    bool interactiveBenders
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    const std::wstring baseDir = GetEffectiveAssetBaseDir();
    InstancedMeshStats passStats{};
    const bool ok = instancedMeshPass_.RenderCsmPass(
        device_,
        context_,
        assetManager_,
        baseDir,
        cascadeLightViewProj,
        csmCameraPos,
        simTimeSec,
        windScale,
        submittedBenders,
        interactiveBenders,
        &passStats
    );
    if (ok) {
        stats_.instancedMeshCsmBatches += passStats.csmBatchesRendered;
    }
    return ok;
}

bool D3D11Backend::ExecuteInstancedMeshMainPass(
    const InstancedMeshMainFrameParams& params,
    const CsmFrameData* csmFrame,
    const TerrainConfig* terrainCfg
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady()) {
        return false;
    }
    if (!params.targetRtv || !instancedMeshPass_.HasQueuedInstances()) {
        return false;
    }

    const bool csmReady =
        params.csmActive &&
        csmFrame != nullptr &&
        csmFrame->valid &&
        csmSrv_ != nullptr &&
        csmCmpSampler_ != nullptr &&
        csmTerrainCb_ != nullptr;

    CsmTerrainConstants csmCbData{};
    PopulateCsmTerrainConstants(
        csmReady ? csmFrame : nullptr,
        csmReady,
        /*isTerrainDraw=*/false,
        /*isTransformed2D=*/false,
        /*hasNormal=*/true,
        csmCbData,
        terrainCfg,
        params.cameraWorldPos,
        params.sunDir,
        params.dynamicLightsActive
    );
    if (csmTerrainCb_ != nullptr && !UpdateCsmTerrainConstants(csmCbData)) {
        return false;
    }

    InstancedMeshMainFrameParams localParams = params;
    localParams.csmActive = csmReady;
    localParams.assetManager = &assetManager_;
    localParams.baseDir = GetEffectiveAssetBaseDir();

    UnbindPipelineViews();
    InstancedMeshStats passStats{};
    const bool drew = instancedMeshPass_.RenderMainPass(
        device_,
        context_,
        localParams,
        csmTerrainCb_,
        csmReady ? csmSrv_ : nullptr,
        csmReady ? csmCmpSampler_ : nullptr,
        dynamicLightsCb_,
        &passStats,
        rotorShadowCb_
    );
    UnbindPipelineViews();

    if (drew) {
        stats_.instancedMeshMainBatches += passStats.mainBatchesRendered;
        stats_.instancedMeshInstances += passStats.instancesRendered;
    }
    return drew;
}

bool D3D11Backend::TryExecuteInstancedMeshImmediate(
    const InstancedMeshMainFrameParams& params,
    uint32_t modelTagHash,
    std::string_view textureKey,
    std::string_view biome,
    const D3DMATRIX& stateWorld,
    const float fowRgb[3],
    float fadeAlpha,
    const NormalizedFfpVertex* recordedVerts,
    uint32_t recordedVertCount,
    bool& outShouldSkip
) {
    outShouldSkip = false;
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !instancedMeshPass_.IsReady() || modelTagHash == 0u) {
        return false;
    }

    InstancedMeshMainFrameParams localParams = params;
    localParams.csmActive = false;
    localParams.dynamicLightsActive = false;
    localParams.assetManager = &assetManager_;
    localParams.baseDir = GetEffectiveAssetBaseDir();

    if (!instancedMeshPass_.HasOverrides(localParams.baseDir)) {
        return false;
    }

    InstancedMeshStats passStats{};
    const bool handled = instancedMeshPass_.RenderSingleImmediate(
        device_,
        context_,
        localParams,
        modelTagHash,
        textureKey,
        biome,
        stateWorld,
        fowRgb,
        fadeAlpha,
        recordedVerts,
        recordedVertCount,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        outShouldSkip,
        &passStats,
        rotorShadowCb_
    );
    if (handled) {
        stats_.instancedMeshHidden += passStats.drawsHidden;
        stats_.instancedMeshMainBatches += passStats.mainBatchesRendered;
        stats_.instancedMeshInstances += passStats.instancesRendered;
    }
    return handled;
}

bool D3D11Backend::OnBridgeSubmitSkinnedChar(void* ctx, const BwSkinnedCharDrawDesc* desc) {
    auto* self = static_cast<D3D11Backend*>(ctx);
    return self ? self->SubmitSkinnedChar(desc) : false;
}

bool D3D11Backend::OnBridgeEvalCharSocket(
    void* ctx,
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) {
    auto* self = static_cast<D3D11Backend*>(ctx);
    return self
        ? self->EvalCharSocket(entityKey, rigId, animStemHash, floatFrame, socketId, outMatrix16)
        : false;
}

void D3D11Backend::RefreshSkinnedCharFastFlagsLocked() noexcept {
    bool hdContent = true;
    bool vfxReady = false;
    try {
        const GraphicsConfig effGraphics = overrideGraphicsConfig_
            ? graphicsConfigOverride_
            : GetDx7Config().graphics;
        hdContent = effGraphics.hdContent;
        vfxReady =
            (device_ != nullptr && context_ != nullptr && vfxPass_.IsReady()) &&
            !deviceLost_.load(std::memory_order_acquire) &&
            effGraphics.hdContent &&
            effGraphics.vfxOverhaul;
#ifdef BW_ENABLE_CAPTURE_AB
        const Dx7CaptureConfig effCap = overrideCaptureConfig_
            ? captureConfigOverride_
            : GetDx7Config().capture;
        captureEnabledFast_.store(effCap.enabled, std::memory_order_release);
        if (captureController_.IsLiveVanillaPreview(effCap)) {
            vfxReady = false;
        }
#endif
        if (vfxReady) {
            (void)vfxPass_.EnsureAssetsLoaded(GetEffectiveAssetBaseDir());
            vfxReady = vfxPass_.HasLoadedAssets() ||
                       (effGraphics.vfxWeather && vfxPass_.HasWeatherPresets());
        }
    } catch (...) {
        vfxReady = false;
    }
    hdContentEnabledFast_.store(hdContent, std::memory_order_release);
    SetBridgeVfxReady(vfxReady);
    const bool ready = (device_ != nullptr && context_ != nullptr && skinnedCharPass_.IsReady());
    skinnedCharReadyFast_.store(ready, std::memory_order_release);
}

VfxResolveDecision D3D11Backend::OnBridgeResolveVfxClass(
    void* ctx,
    uint32_t classIdHash,
    float scale,
    uint64_t key,
    bool isSustained,
    const uint64_t* pendingEventKeys,
    size_t pendingEventCount,
    const uint64_t* pendingEmitterKeys,
    size_t pendingEmitterCount
) {
    auto* self = static_cast<D3D11Backend*>(ctx);
    if (!self) {
        return VfxResolveDecision::Reject;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(self->contextMutex_);
    if (!self->IsInitialized() || self->IsDeviceLost() || !self->vfxPass_.IsReady()) {
        return VfxResolveDecision::Reject;
    }
    const GraphicsConfig effGraphics = self->GetEffectiveGraphicsConfig();
    if (!effGraphics.hdContent || !effGraphics.vfxOverhaul) {
        return VfxResolveDecision::Reject;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    const Dx7CaptureConfig effCap = self->GetEffectiveCaptureConfig();
    if (self->captureController_.IsLiveVanillaPreview(effCap)) {
        return VfxResolveDecision::Reject;
    }
#endif
    (void)self->vfxPass_.EnsureAssetsLoaded(self->GetEffectiveAssetBaseDir());
    if (!self->vfxPass_.HasLoadedAssets()) {
        return VfxResolveDecision::Reject;
    }
    return self->vfxPass_.ResolveBridgeSubmission(
        classIdHash,
        scale,
        key,
        isSustained,
        pendingEventKeys,
        pendingEventCount,
        pendingEmitterKeys,
        pendingEmitterCount
    );
}

bool D3D11Backend::OnBridgeResolveVfxWeather(void* ctx, uint32_t weatherType) {
    auto* self = static_cast<D3D11Backend*>(ctx);
    if (!self) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(self->contextMutex_);
    if (!self->IsInitialized() || self->IsDeviceLost() || !self->vfxPass_.IsReady()) {
        return false;
    }
    const GraphicsConfig effGraphics = self->GetEffectiveGraphicsConfig();
    if (!effGraphics.hdContent || !effGraphics.vfxOverhaul || !effGraphics.vfxWeather) {
        return false;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    const Dx7CaptureConfig effCap = self->GetEffectiveCaptureConfig();
    if (self->captureController_.IsLiveVanillaPreview(effCap)) {
        return false;
    }
#endif
    const std::wstring baseDir = self->GetEffectiveAssetBaseDir();
    (void)self->vfxPass_.EnsureAssetsLoaded(baseDir);
    return self->vfxPass_.IsWeatherReady(weatherType, &self->assetManager_, baseDir);
}

bool D3D11Backend::IsSkinnedCharFastPathAllowed() const noexcept {
    if (!skinnedCharReadyFast_.load(std::memory_order_acquire) ||
        deviceLost_.load(std::memory_order_acquire)) {
        return false;
    }
    if (!hdContentEnabledFast_.load(std::memory_order_acquire)) {
        return false;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    if (captureEnabledFast_.load(std::memory_order_acquire)) {
        Dx7CaptureConfig fastCfg{};
        fastCfg.enabled = true;
        if (captureController_.IsLiveVanillaPreview(fastCfg)) {
            return false;
        }
    }
#endif
    if (GetBridgeSceneMode() == dx7_bridge::SceneMode::Start) {
        return false;
    }
    return true;
}

void D3D11Backend::BeginSkinnedCharFrame() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    RefreshSkinnedCharFastFlagsLocked();
    skinnedCharPass_.BeginFrame();
}

void D3D11Backend::ClearQueuedSkinnedChars() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    skinnedCharPass_.ClearFrameQueue();
}

bool D3D11Backend::HasQueuedSkinnedChars() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    return skinnedCharPass_.HasQueuedCharacters();
}

bool D3D11Backend::IsSkinnedCharActiveOrQueued() noexcept {
    if (!IsSkinnedCharFastPathAllowed()) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !skinnedCharPass_.IsReady()) {
        return false;
    }
    if (!GetEffectiveGraphicsConfig().hdContent) {
        return false;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    if (captureController_.IsLiveVanillaPreview(GetEffectiveCaptureConfig())) {
        return false;
    }
#endif
    return skinnedCharPass_.IsManifestEnabledOrQueued(GetEffectiveAssetBaseDir());
}

bool D3D11Backend::SubmitSkinnedChar(const BwSkinnedCharDrawDesc* desc) {
    if (!desc || desc->structSize != sizeof(BwSkinnedCharDrawDesc)) {
        return false;
    }
    if (!IsSkinnedCharFastPathAllowed()) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !skinnedCharPass_.IsReady()) {
        return false;
    }
    if (!GetEffectiveGraphicsConfig().hdContent) {
        return false;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    if (captureController_.IsLiveVanillaPreview(GetEffectiveCaptureConfig())) {
        return false;
    }
#endif
    if (GetBridgeSceneMode() == dx7_bridge::SceneMode::Start) {
        return false;
    }
    return skinnedCharPass_.SubmitCharacter(device_, GetEffectiveAssetBaseDir(), *desc);
}

bool D3D11Backend::EvalCharSocket(
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) {
    if (!outMatrix16 || !std::isfinite(floatFrame)) {
        return false;
    }
    if (!IsSkinnedCharFastPathAllowed()) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !skinnedCharPass_.IsReady()) {
        return false;
    }
    if (!GetEffectiveGraphicsConfig().hdContent) {
        return false;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    if (captureController_.IsLiveVanillaPreview(GetEffectiveCaptureConfig())) {
        return false;
    }
#endif
    if (GetBridgeSceneMode() == dx7_bridge::SceneMode::Start) {
        return false;
    }
    return skinnedCharPass_.EvalCharSocket(
        device_,
        GetEffectiveAssetBaseDir(),
        entityKey,
        rigId,
        animStemHash,
        floatFrame,
        socketId,
        outMatrix16
    );
}

bool D3D11Backend::ExecuteSkinnedCharCsmPass(const D3DMATRIX& cascadeLightViewProj) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !skinnedCharPass_.IsReady()) {
        return false;
    }
    if (!skinnedCharPass_.HasQueuedCharacters()) {
        return true;
    }
    SkinnedCharStats passStats{};
    const bool ok = skinnedCharPass_.RenderCsmPass(
        device_,
        context_,
        GetEffectiveAssetBaseDir(),
        cascadeLightViewProj,
        &passStats
    );
    if (ok) {
        stats_.skinnedCharCsmDraws += passStats.csmDraws;
    }
    return ok;
}

bool D3D11Backend::ExecuteSkinnedCharMainPass(
    const SkinnedCharMainFrameParams& params,
    const CsmFrameData* csmFrame,
    const TerrainConfig* terrainCfg
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !skinnedCharPass_.IsReady()) {
        return false;
    }
    if (!params.targetRtv || !skinnedCharPass_.HasQueuedCharacters()) {
        return false;
    }

    const bool csmReady =
        params.csmActive &&
        csmFrame != nullptr &&
        csmFrame->valid &&
        csmSrv_ != nullptr &&
        csmCmpSampler_ != nullptr &&
        csmTerrainCb_ != nullptr;

    CsmTerrainConstants csmCbData{};
    PopulateCsmTerrainConstants(
        csmReady ? csmFrame : nullptr,
        csmReady,
        /*isTerrainDraw=*/false,
        /*isTransformed2D=*/false,
        /*hasNormal=*/true,
        csmCbData,
        terrainCfg,
        params.cameraWorldPos,
        params.sunDir,
        params.dynamicLightsActive
    );
    if (csmTerrainCb_ != nullptr && !UpdateCsmTerrainConstants(csmCbData)) {
        return false;
    }

    SkinnedCharMainFrameParams localParams = params;
    localParams.csmActive = csmReady;
    localParams.assetManager = &assetManager_;
    localParams.baseDir = GetEffectiveAssetBaseDir();

    UnbindPipelineViews();
    SkinnedCharStats passStats{};
    const bool drew = skinnedCharPass_.RenderMainPass(
        device_,
        context_,
        localParams,
        csmTerrainCb_,
        csmReady ? csmSrv_ : nullptr,
        csmReady ? csmCmpSampler_ : nullptr,
        dynamicLightsCb_,
        &passStats,
        rotorShadowCb_
    );
    UnbindPipelineViews();

    if (drew) {
        stats_.skinnedCharMainDraws += passStats.mainDraws;
        stats_.skinnedCharsRendered += passStats.charactersRendered;
    }
    return drew;
}

bool D3D11Backend::HasActiveVfxVisuals() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !vfxPass_.IsReady()) {
        return false;
    }
    return vfxPass_.HasActiveVisuals();
}

uint32_t D3D11Backend::GetActiveVfxWeatherType() const noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !vfxPass_.IsReady()) {
        return dx7_bridge::kWeatherTypeNone;
    }
    return vfxPass_.GetActiveWeatherState().weatherType;
}

void D3D11Backend::PrepareVfxFrame(
    float simTimeSec,
    const std::vector<BwDx7VfxEvent>& events,
    const std::vector<BwDx7VfxEmitter>& emitters,
    std::vector<BwDx7DynamicLight>& outDynamicLights,
    float windStrength,
    const BwDx7WeatherState* weatherState
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    outDynamicLights.clear();
    if (!IsInitialized() || IsDeviceLost() || !vfxPass_.IsReady()) {
        return;
    }
    const GraphicsConfig effGraphics = GetEffectiveGraphicsConfig();
    const BwDx7WeatherState* effectiveWeather = effGraphics.vfxWeather ? weatherState : nullptr;
    const std::wstring baseDir = GetEffectiveAssetBaseDir();
    vfxPass_.PrepareFrame(
        baseDir,
        simTimeSec,
        events,
        emitters,
        outDynamicLights,
        windStrength,
        effectiveWeather
    );
}

void D3D11Backend::SetVfxWeatherState(const BwDx7WeatherState* weatherState) noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !vfxPass_.IsReady()) {
        return;
    }
    const GraphicsConfig effGraphics = GetEffectiveGraphicsConfig();
    vfxPass_.SetActiveWeatherState(effGraphics.vfxWeather ? weatherState : nullptr);
}

bool D3D11Backend::ExecuteVfxPass(
    Dx7Surface* targetSurface,
    Dx7Surface* depthSurface,
    const D3DMATRIX& view,
    const D3DMATRIX& proj,
    const D3DVIEWPORT7& viewport,
    const float cameraWorldPos[3],
    const float sunDir[3],
    const float sunDiffuse[3],
    const float sunAmbient[3],
    const DynamicLightsConstants* dynLightsCb
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !vfxPass_.IsReady() || !targetSurface) {
        return false;
    }
    if (!vfxPass_.HasActiveVisuals()) {
        return false;
    }

    const uint32_t rtW = targetSurface->GetWidth();
    const uint32_t rtH = targetSurface->GetHeight();
    if (rtW < 2u || rtH < 2u) {
        return false;
    }

    ComRef<ID3D11RenderTargetView> targetRtv;
    ComRef<ID3D11Texture2D> targetColorTex;
    if (!SyncSurfaceTextureLocked(targetSurface, /*wantRenderTarget=*/true, nullptr, &targetRtv, &targetColorTex) ||
        !targetRtv || !targetColorTex) {
        return false;
    }

    ComRef<ID3D11DepthStencilView> targetDsv;
    ComRef<ID3D11ShaderResourceView> depthSrv;
    ComRef<ID3D11Texture2D> depthTex;
    if (depthSurface != nullptr) {
        (void)EnsureSurfaceDepthLocked(depthSurface, /*shaderReadable=*/true, &targetDsv, &depthSrv, &depthTex);
    }

    const GraphicsConfig graphicsCfg = GetEffectiveGraphicsConfig();
    ID3D11Texture2D* scratchTex = nullptr;
    ID3D11ShaderResourceView* scratchSrv = nullptr;
    if (graphicsCfg.vfxHeatHaze && vfxPass_.GetActiveDistortionCount() > 0u) {
        if (EnsureFxaaScratch(rtW, rtH)) {
            scratchTex = fxaaScratchTex_;
            scratchSrv = fxaaScratchSrv_;
        }
    }

    if (dynLightsCb != nullptr) {
        (void)UpdateDynamicLightsConstants(*dynLightsCb);
    }

    VfxFrameInput vfxIn{};
    vfxIn.context = context_;
    vfxIn.targetRtv = targetRtv.Get();
    vfxIn.targetColorTex = targetColorTex.Get();
    vfxIn.depthTex = depthTex.Get();
    vfxIn.targetDsv = targetDsv.Get();
    vfxIn.depthSrv = depthSrv.Get();
    vfxIn.fxaaScratchTex = scratchTex;
    vfxIn.fxaaScratchSrv = scratchSrv;
    vfxIn.dynamicLightsCb = dynamicLightsCb_;
    vfxIn.assetManager = &assetManager_;
    vfxIn.assetBaseDir = GetEffectiveAssetBaseDir();
    vfxIn.rtWidth = rtW;
    vfxIn.rtHeight = rtH;
    vfxIn.viewport = viewport;
    vfxIn.view = view;
    vfxIn.proj = proj;
    if (cameraWorldPos) {
        std::memcpy(vfxIn.cameraWorldPos, cameraWorldPos, sizeof(vfxIn.cameraWorldPos));
    }
    if (sunDir) {
        std::memcpy(vfxIn.sunDir, sunDir, sizeof(vfxIn.sunDir));
    }
    if (sunDiffuse) {
        std::memcpy(vfxIn.sunDiffuse, sunDiffuse, sizeof(vfxIn.sunDiffuse));
    }
    if (sunAmbient) {
        std::memcpy(vfxIn.sunAmbient, sunAmbient, sizeof(vfxIn.sunAmbient));
    }
    vfxIn.enableBloom = graphicsCfg.vfxBloom;
    vfxIn.bloomStrength = graphicsCfg.vfxBloomStrength;
    vfxIn.enableHeatHaze = graphicsCfg.vfxHeatHaze;
    vfxIn.enableWeather = graphicsCfg.vfxWeather;

    UnbindPipelineViews();
    const bool ok = vfxPass_.Execute(vfxIn);
    UnbindPipelineViews();

    if (ok) {
        targetSurface->MarkGpuAuthoritative();
        const VfxPassStats vs = vfxPass_.GetStats();
        stats_.vfxPassesRendered = vs.passesRendered;
        stats_.vfxParticlesRendered = vs.particlesRendered;
        stats_.vfxBloomPassesRendered = vs.bloomPassesRendered;
        stats_.vfxDistortionPassesRendered = vs.distortionPassesRendered;
        stats_.vfxWeatherQuadsRendered = vs.weatherQuadsRendered;
    }
    return ok;
}

void D3D11Backend::ResetVfxSimulation() noexcept {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    vfxPass_.ResetSimulation();
}

bool D3D11Backend::ExecuteFxaaPass(
    Dx7Surface* targetSurface,
    const D3DVIEWPORT7& viewport
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !ArePostProcessShadersReady() ||
        !presentRs_ || !presentDss_ || !presentBs_ || !pointSampler_ || !linearSampler_) {
        return false;
    }
    if (!targetSurface) {
        return false;
    }

    const uint32_t rtW = targetSurface->GetWidth();
    const uint32_t rtH = targetSurface->GetHeight();
    if (rtW == 0u || rtH == 0u) {
        return false;
    }

    ComRef<ID3D11RenderTargetView> targetRtv;
    ComRef<ID3D11Texture2D> targetTex;
    if (!SyncSurfaceTextureLocked(targetSurface, /*wantRenderTarget=*/true, nullptr, &targetRtv, &targetTex) ||
        !targetRtv || !targetTex) {
        return false;
    }
    if (!EnsureFxaaScratch(rtW, rtH)) {
        return false;
    }

    uint32_t vpX = 0u;
    uint32_t vpY = 0u;
    uint32_t vpW = rtW;
    uint32_t vpH = rtH;
    if (viewport.dwWidth > 0u && viewport.dwHeight > 0u) {
        const uint32_t l = std::min<uint32_t>(viewport.dwX, rtW);
        const uint32_t t = std::min<uint32_t>(viewport.dwY, rtH);
        const uint32_t r = std::min<uint32_t>(l + viewport.dwWidth, rtW);
        const uint32_t b = std::min<uint32_t>(t + viewport.dwHeight, rtH);
        if (l < r && t < b) {
            vpX = l;
            vpY = t;
            vpW = r - l;
            vpH = b - t;
        }
    }

    UnbindPipelineViews();

    // GPU-local copy of mip 0 into scratch SRV texture before filtering back into targetRtv.
    context_->CopySubresourceRegion(fxaaScratchTex_, 0u, 0u, 0u, 0u, targetTex.Get(), 0u, nullptr);

    const float invW = 1.0f / static_cast<float>(rtW);
    const float invH = 1.0f / static_cast<float>(rtH);
    const float minU = (static_cast<float>(vpX) + 0.5f) * invW;
    const float minV = (static_cast<float>(vpY) + 0.5f) * invH;
    const float maxU = std::max(minU, (static_cast<float>(vpX + vpW) - 0.5f) * invW);
    const float maxV = std::max(minV, (static_cast<float>(vpY + vpH) - 0.5f) * invH);

    FxaaConstants cb{};
    cb.texelSize[0] = invW;
    cb.texelSize[1] = invH;
    cb.texelSize[2] = static_cast<float>(rtW);
    cb.texelSize[3] = static_cast<float>(rtH);
    cb.vpUvRect[0] = static_cast<float>(vpX) * invW;
    cb.vpUvRect[1] = static_cast<float>(vpY) * invH;
    cb.vpUvRect[2] = static_cast<float>(vpW) * invW;
    cb.vpUvRect[3] = static_cast<float>(vpH) * invH;
    cb.vpUvBounds[0] = minU;
    cb.vpUvBounds[1] = minV;
    cb.vpUvBounds[2] = maxU;
    cb.vpUvBounds[3] = maxV;
    cb.params[0] = 0.0625f; // luma contrast threshold
    cb.params[1] = 0.125f;  // relative luma threshold
    cb.params[2] = 0.75f;   // subpixel blending quality
    cb.params[3] = 0.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context_->Map(fxaaCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        UnbindPipelineViews();
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(FxaaConstants));
    context_->Unmap(fxaaCb_, 0u);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(vpX);
    vp.TopLeftY = static_cast<float>(vpY);
    vp.Width = static_cast<float>(vpW);
    vp.Height = static_cast<float>(vpH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ID3D11SamplerState* samplers[2] = {pointSampler_, linearSampler_};

    ID3D11RenderTargetView* targetRtvPtr = targetRtv.Get();
    context_->OMSetRenderTargets(1u, &targetRtvPtr, nullptr);
    context_->RSSetViewports(1u, &vp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(presentBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(postVs_, nullptr, 0u);
    context_->PSSetShader(fxaaPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(1u, 1u, &fxaaCb_);
    context_->PSSetSamplers(0u, 2u, samplers);
    context_->PSSetShaderResources(0u, 1u, &fxaaScratchSrv_);
    context_->Draw(3u, 0u);

    UnbindPipelineViews();
    targetSurface->MarkGpuAuthoritative();
    ++stats_.fxaaPassesRendered;
    return true;
}

bool D3D11Backend::ExecuteLootOverlayPass(
    Dx7Surface* targetSurface,
    const D3DVIEWPORT7& viewport,
    const ProjectedLootMarker* markers,
    uint32_t markerCount
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreLootOverlayShadersReady() ||
        !presentRs_ || !presentDss_) {
        return false;
    }
    if (!targetSurface || !markers || markerCount == 0u) {
        return false;
    }

    const uint32_t rtW = targetSurface->GetWidth();
    const uint32_t rtH = targetSurface->GetHeight();
    if (rtW == 0u || rtH == 0u) {
        return false;
    }

    ComRef<ID3D11RenderTargetView> targetRtv = AcquireSurfaceRtv(targetSurface);
    if (!targetRtv) {
        return false;
    }

    const uint32_t vpH = (viewport.dwHeight > 0u) ? viewport.dwHeight : rtH;
    const float scale = std::clamp(static_cast<float>(vpH) / 1080.0f, 0.75f, 2.25f);

    const float invRtW = 1.0f / static_cast<float>(rtW);
    const float invRtH = 1.0f / static_cast<float>(rtH);

    // High-contrast palette:
    // - Dark outline: #101216 (~80-85% alpha) for instant readability on snow, desert, grass, night.
    // - Crate fill:   #FFD24A (warm gold/amber) diamond + corner brackets.
    // - Item fill:    #52F2D6 (crisp cyan/mint) smaller diamond.
    constexpr float kOutlineBracketColor[4] = {16.0f / 255.0f, 18.0f / 255.0f, 22.0f / 255.0f, 0.80f};
    constexpr float kOutlineDiamondColor[4] = {16.0f / 255.0f, 18.0f / 255.0f, 22.0f / 255.0f, 0.84f};
    constexpr float kCrateFillColor[4]      = {255.0f / 255.0f, 210.0f / 255.0f, 74.0f / 255.0f, 0.96f};
    constexpr float kCrateBracketColor[4]   = {255.0f / 255.0f, 210.0f / 255.0f, 74.0f / 255.0f, 0.92f};
    constexpr float kItemFillColor[4]       = {82.0f / 255.0f, 242.0f / 255.0f, 214.0f / 255.0f, 0.96f};

    lootOverlayVerts_.clear();
    const uint32_t cappedCount = std::min(markerCount, dx7_bridge::kMaxSubmittedLootMarkers);
    lootOverlayVerts_.reserve(static_cast<size_t>(cappedCount) * 108u);

    auto makeVert = [&](float px, float py, const float rgba[4]) noexcept -> LootOverlayVertex {
        LootOverlayVertex v{};
        v.pos[0] = (px * invRtW) * 2.0f - 1.0f;
        v.pos[1] = 1.0f - (py * invRtH) * 2.0f;
        v.color[0] = rgba[0];
        v.color[1] = rgba[1];
        v.color[2] = rgba[2];
        v.color[3] = rgba[3];
        return v;
    };

    auto emitTri = [&](float x0, float y0, float x1, float y1, float x2, float y2, const float rgba[4]) {
        lootOverlayVerts_.push_back(makeVert(x0, y0, rgba));
        lootOverlayVerts_.push_back(makeVert(x1, y1, rgba));
        lootOverlayVerts_.push_back(makeVert(x2, y2, rgba));
    };

    auto emitRect = [&](float x0, float y0, float x1, float y1, const float rgba[4]) {
        emitTri(x0, y0, x1, y0, x1, y1, rgba);
        emitTri(x0, y0, x1, y1, x0, y1, rgba);
    };

    auto emitDiamond = [&](float cx, float cy, float radius, const float rgba[4]) {
        const float topX = cx;
        const float topY = cy - radius;
        const float rightX = cx + radius;
        const float rightY = cy;
        const float bottomX = cx;
        const float bottomY = cy + radius;
        const float leftX = cx - radius;
        const float leftY = cy;
        emitTri(topX, topY, rightX, rightY, bottomX, bottomY, rgba);
        emitTri(topX, topY, bottomX, bottomY, leftX, leftY, rgba);
    };

    const float boxHalf = std::round(13.0f * scale);
    const float armLen = std::max(3.0f, std::round(5.0f * scale));
    const float stroke = std::max(1.0f, std::round(2.0f * scale));
    const float pad = std::max(1.0f, std::round(1.0f * scale));
    const float crateDiamondOut = 7.5f * scale;
    const float crateDiamondIn = 5.5f * scale;
    const float itemDiamondOut = 6.0f * scale;
    const float itemDiamondIn = 4.2f * scale;

    auto emitCornerBrackets = [&](float px, float py) {
        const float left = px - boxHalf;
        const float right = (px + 1.0f) + boxHalf;
        const float top = py - boxHalf;
        const float bottom = (py + 1.0f) + boxHalf;

        // Pass 1: Non-overlapping dark outlines for all 4 L-shaped corner brackets.
        // Top-left
        emitRect(left - pad, top - pad, left + armLen + pad, top + stroke + pad, kOutlineBracketColor);
        emitRect(left - pad, top + stroke + pad, left + stroke + pad, top + armLen + pad, kOutlineBracketColor);
        // Top-right
        emitRect(right - armLen - pad, top - pad, right + pad, top + stroke + pad, kOutlineBracketColor);
        emitRect(right - stroke - pad, top + stroke + pad, right + pad, top + armLen + pad, kOutlineBracketColor);
        // Bottom-left
        emitRect(left - pad, bottom - stroke - pad, left + armLen + pad, bottom + pad, kOutlineBracketColor);
        emitRect(left - pad, bottom - armLen - pad, left + stroke + pad, bottom - stroke - pad, kOutlineBracketColor);
        // Bottom-right
        emitRect(right - armLen - pad, bottom - stroke - pad, right + pad, bottom + pad, kOutlineBracketColor);
        emitRect(right - stroke - pad, bottom - armLen - pad, right + pad, bottom - stroke - pad, kOutlineBracketColor);

        // Pass 2: Non-overlapping warm gold/amber fills for all 4 corner brackets.
        // Top-left
        emitRect(left, top, left + armLen, top + stroke, kCrateBracketColor);
        emitRect(left, top + stroke, left + stroke, top + armLen, kCrateBracketColor);
        // Top-right
        emitRect(right - armLen, top, right, top + stroke, kCrateBracketColor);
        emitRect(right - stroke, top + stroke, right, top + armLen, kCrateBracketColor);
        // Bottom-left
        emitRect(left, bottom - stroke, left + armLen, bottom, kCrateBracketColor);
        emitRect(left, bottom - armLen, left + stroke, bottom - stroke, kCrateBracketColor);
        // Bottom-right
        emitRect(right - armLen, bottom - stroke, right, bottom, kCrateBracketColor);
        emitRect(right - stroke, bottom - armLen, right, bottom - stroke, kCrateBracketColor);
    };

    uint32_t drawnMarkers = 0u;

    // Emit ground items first, then crates second so supply crates stay prominently visible.
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        const uint32_t wantedKind = (pass == 0u)
            ? dx7_bridge::kLootMarkerKindItem
            : dx7_bridge::kLootMarkerKindCrate;

        for (uint32_t i = 0u; i < cappedCount; ++i) {
            const ProjectedLootMarker& m = markers[i];
            if (m.kind != wantedKind) {
                continue;
            }
            if (!std::isfinite(m.screenX) || !std::isfinite(m.screenY)) {
                continue;
            }

            const float px = std::floor(m.screenX);
            const float py = std::floor(m.screenY);
            const float cx = px + 0.5f;
            const float cy = py + 0.5f;

            if (wantedKind == dx7_bridge::kLootMarkerKindCrate) {
                emitCornerBrackets(px, py);
                emitDiamond(cx, cy, crateDiamondOut, kOutlineDiamondColor);
                emitDiamond(cx, cy, crateDiamondIn, kCrateFillColor);
            } else {
                emitDiamond(cx, cy, itemDiamondOut, kOutlineDiamondColor);
                emitDiamond(cx, cy, itemDiamondIn, kItemFillColor);
            }
            ++drawnMarkers;
        }
    }

    if (lootOverlayVerts_.empty() || drawnMarkers == 0u) {
        return false;
    }

    ID3D11Buffer* vb = nullptr;
    uint32_t vbOffset = 0u;
    const uint32_t vbBytes = static_cast<uint32_t>(lootOverlayVerts_.size() * sizeof(LootOverlayVertex));
    if (!UploadDynamicVertices(
            lootOverlayVerts_.data(),
            vbBytes,
            static_cast<uint32_t>(sizeof(LootOverlayVertex)),
            vb,
            vbOffset)) {
        return false;
    }

    UnbindPipelineViews();

    D3D11_VIEWPORT fullVp{};
    fullVp.TopLeftX = 0.0f;
    fullVp.TopLeftY = 0.0f;
    fullVp.Width = static_cast<float>(rtW);
    fullVp.Height = static_cast<float>(rtH);
    fullVp.MinDepth = 0.0f;
    fullVp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const UINT stride = static_cast<UINT>(sizeof(LootOverlayVertex));
    const UINT offset = static_cast<UINT>(vbOffset);

    ID3D11RenderTargetView* targetRtvPtr = targetRtv.Get();
    context_->OMSetRenderTargets(1u, &targetRtvPtr, nullptr);
    context_->RSSetViewports(1u, &fullVp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(lootOverlayBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(lootOverlayInputLayout_);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->IASetVertexBuffers(0u, 1u, &vb, &stride, &offset);
    context_->VSSetShader(lootOverlayVs_, nullptr, 0u);
    context_->PSSetShader(lootOverlayPs_, nullptr, 0u);
    context_->Draw(static_cast<UINT>(lootOverlayVerts_.size()), 0u);

    ID3D11Buffer* nullVb = nullptr;
    const UINT zero = 0u;
    context_->IASetVertexBuffers(0u, 1u, &nullVb, &zero, &zero);
    UnbindPipelineViews();
    targetSurface->MarkGpuAuthoritative();
    ++stats_.lootOverlayPassesRendered;
    stats_.lootMarkersRendered += drawnMarkers;
    return true;
}

bool D3D11Backend::ExecutePauseOverlayPass(
    Dx7Surface* targetSurface,
    const D3DVIEWPORT7& viewport,
    const ProjectedPauseSegment* segments,
    uint32_t segmentCount,
    const ProjectedPauseMarker* markers,
    uint32_t markerCount
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !AreLootOverlayShadersReady() ||
        !presentRs_ || !presentDss_) {
        return false;
    }
    if (!targetSurface) {
        return false;
    }
    const uint32_t cappedSegs = segments ? std::min(segmentCount, dx7_bridge::kMaxSubmittedPauseSegments) : 0u;
    const uint32_t cappedMarkers = markers ? std::min(markerCount, dx7_bridge::kMaxSubmittedPauseMarkers) : 0u;
    if (cappedSegs == 0u && cappedMarkers == 0u) {
        return false;
    }

    const uint32_t rtW = targetSurface->GetWidth();
    const uint32_t rtH = targetSurface->GetHeight();
    if (rtW == 0u || rtH == 0u) {
        return false;
    }

    ComRef<ID3D11RenderTargetView> targetRtv = AcquireSurfaceRtv(targetSurface);
    if (!targetRtv) {
        return false;
    }

    const uint32_t vpH = (viewport.dwHeight > 0u) ? viewport.dwHeight : rtH;
    const float scale = std::clamp(static_cast<float>(vpH) / 1080.0f, 0.75f, 2.25f);
    const float invRtW = 1.0f / static_cast<float>(rtW);
    const float invRtH = 1.0f / static_cast<float>(rtH);

    // Tactical palette:
    // - Unselected allies: soft muted sage-mint line + compact small diamond at destination.
    // - Selected units:    bright vibrant green line + distinctive tactical corner-bracket reticle + bright core.
    // - Failed clicks:     bold red X cross with dark outline.
    constexpr float kAllyLineOutline[4]     = {14.0f / 255.0f, 18.0f / 255.0f, 22.0f / 255.0f, 0.34f};
    constexpr float kAllyLineFill[4]        = {124.0f / 255.0f, 224.0f / 255.0f, 184.0f / 255.0f, 0.46f};
    constexpr float kAllyDestOutline[4]     = {14.0f / 255.0f, 18.0f / 255.0f, 22.0f / 255.0f, 0.56f};
    constexpr float kAllyDestFill[4]        = {124.0f / 255.0f, 224.0f / 255.0f, 184.0f / 255.0f, 0.72f};

    constexpr float kSelectedLineOutline[4] = {12.0f / 255.0f, 16.0f / 255.0f, 18.0f / 255.0f, 0.78f};
    constexpr float kSelectedLineFill[4]    = {72.0f / 255.0f, 255.0f / 255.0f, 122.0f / 255.0f, 0.92f};
    constexpr float kSelectedRetOutline[4]  = {12.0f / 255.0f, 16.0f / 255.0f, 18.0f / 255.0f, 0.84f};
    constexpr float kSelectedRetBracket[4]  = {72.0f / 255.0f, 255.0f / 255.0f, 122.0f / 255.0f, 0.95f};
    constexpr float kSelectedRetCore[4]     = {206.0f / 255.0f, 255.0f / 255.0f, 214.0f / 255.0f, 0.98f};

    constexpr float kFailedOutline[4]       = {16.0f / 255.0f, 12.0f / 255.0f, 14.0f / 255.0f, 0.86f};
    constexpr float kFailedFill[4]          = {255.0f / 255.0f, 72.0f / 255.0f, 72.0f / 255.0f, 0.96f};

    lootOverlayVerts_.clear();
    lootOverlayVerts_.reserve(static_cast<size_t>(cappedSegs) * 12u + static_cast<size_t>(cappedMarkers) * 108u);

    auto makeVert = [&](float px, float py, const float rgba[4]) noexcept -> LootOverlayVertex {
        LootOverlayVertex v{};
        v.pos[0] = (px * invRtW) * 2.0f - 1.0f;
        v.pos[1] = 1.0f - (py * invRtH) * 2.0f;
        v.color[0] = rgba[0];
        v.color[1] = rgba[1];
        v.color[2] = rgba[2];
        v.color[3] = rgba[3];
        return v;
    };

    auto emitTri = [&](float x0, float y0, float x1, float y1, float x2, float y2, const float rgba[4]) {
        lootOverlayVerts_.push_back(makeVert(x0, y0, rgba));
        lootOverlayVerts_.push_back(makeVert(x1, y1, rgba));
        lootOverlayVerts_.push_back(makeVert(x2, y2, rgba));
    };

    auto emitRect = [&](float x0, float y0, float x1, float y1, const float rgba[4]) {
        emitTri(x0, y0, x1, y0, x1, y1, rgba);
        emitTri(x0, y0, x1, y1, x0, y1, rgba);
    };

    auto emitDiamond = [&](float cx, float cy, float radius, const float rgba[4]) {
        emitTri(cx, cy - radius, cx + radius, cy, cx, cy + radius, rgba);
        emitTri(cx, cy - radius, cx, cy + radius, cx - radius, cy, rgba);
    };

    auto emitLineQuad = [&](float x0, float y0, float x1, float y1, float halfW, const float rgba[4]) {
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float lenSq = dx * dx + dy * dy;
        if (!std::isfinite(lenSq) || lenSq < 0.0625f) {
            return;
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        const float nx = -dy * invLen * halfW;
        const float ny = dx * invLen * halfW;
        emitTri(x0 - nx, y0 - ny, x0 + nx, y0 + ny, x1 + nx, y1 + ny, rgba);
        emitTri(x0 - nx, y0 - ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, rgba);
    };

    const float allyHalfOut = std::max(1.2f, 1.7f * scale);
    const float allyHalfIn  = std::max(0.75f, 0.95f * scale);
    const float selHalfOut  = std::max(1.8f, 2.6f * scale);
    const float selHalfIn   = std::max(1.1f, 1.45f * scale);

    const float allyDotOut  = 5.4f * scale;
    const float allyDotIn   = 3.7f * scale;

    const float selBoxHalf  = std::round(11.0f * scale);
    const float selArmLen   = std::max(3.0f, std::round(4.5f * scale));
    const float selStroke   = std::max(1.0f, std::round(2.0f * scale));
    const float selPad      = std::max(1.0f, std::round(1.0f * scale));
    const float selCoreOut  = 5.8f * scale;
    const float selCoreIn   = 4.0f * scale;

    const float failArm     = 7.5f * scale;
    const float failHalfOut = std::max(1.8f, 2.5f * scale);
    const float failHalfIn  = std::max(1.0f, 1.4f * scale);

    auto emitSelectedReticle = [&](float px, float py, float alphaMul) {
        const float outCol[4] = {kSelectedRetOutline[0], kSelectedRetOutline[1], kSelectedRetOutline[2], kSelectedRetOutline[3] * alphaMul};
        const float brkCol[4] = {kSelectedRetBracket[0], kSelectedRetBracket[1], kSelectedRetBracket[2], kSelectedRetBracket[3] * alphaMul};
        const float coreCol[4] = {kSelectedRetCore[0], kSelectedRetCore[1], kSelectedRetCore[2], kSelectedRetCore[3] * alphaMul};

        const float left = px - selBoxHalf;
        const float right = (px + 1.0f) + selBoxHalf;
        const float top = py - selBoxHalf;
        const float bottom = (py + 1.0f) + selBoxHalf;

        // Dark outlines for corner brackets
        emitRect(left - selPad, top - selPad, left + selArmLen + selPad, top + selStroke + selPad, outCol);
        emitRect(left - selPad, top + selStroke + selPad, left + selStroke + selPad, top + selArmLen + selPad, outCol);
        emitRect(right - selArmLen - selPad, top - selPad, right + selPad, top + selStroke + selPad, outCol);
        emitRect(right - selStroke - selPad, top + selStroke + selPad, right + selPad, top + selArmLen + selPad, outCol);
        emitRect(left - selPad, bottom - selStroke - selPad, left + selArmLen + selPad, bottom + selPad, outCol);
        emitRect(left - selPad, bottom - selArmLen - selPad, left + selStroke + selPad, bottom - selStroke - selPad, outCol);
        emitRect(right - selArmLen - selPad, bottom - selStroke - selPad, right + selPad, bottom + selPad, outCol);
        emitRect(right - selStroke - selPad, bottom - selArmLen - selPad, right + selPad, bottom - selStroke - selPad, outCol);

        // Bright tactical green corner brackets
        emitRect(left, top, left + selArmLen, top + selStroke, brkCol);
        emitRect(left, top + selStroke, left + selStroke, top + selArmLen, brkCol);
        emitRect(right - selArmLen, top, right, top + selStroke, brkCol);
        emitRect(right - selStroke, top + selStroke, right, top + selArmLen, brkCol);
        emitRect(left, bottom - selStroke, left + selArmLen, bottom, brkCol);
        emitRect(left, bottom - selArmLen, left + selStroke, bottom - selStroke, brkCol);
        emitRect(right - selArmLen, bottom - selStroke, right, bottom, brkCol);
        emitRect(right - selStroke, bottom - selArmLen, right, bottom - selStroke, brkCol);

        // Bright core diamond
        const float cx = px + 0.5f;
        const float cy = py + 0.5f;
        emitDiamond(cx, cy, selCoreOut, outCol);
        emitDiamond(cx, cy, selCoreIn, coreCol);
    };

    uint32_t drawnSegs = 0u;
    uint32_t drawnMarkers = 0u;

    // 1. Unselected ally route lines (outline then fill)
    for (uint32_t i = 0u; i < cappedSegs; ++i) {
        const ProjectedPauseSegment& s = segments[i];
        if ((s.flags & dx7_bridge::kPauseSegmentFlagSelected) != 0u) {
            continue;
        }
        emitLineQuad(s.x0, s.y0, s.x1, s.y1, allyHalfOut, kAllyLineOutline);
        ++drawnSegs;
    }
    for (uint32_t i = 0u; i < cappedSegs; ++i) {
        const ProjectedPauseSegment& s = segments[i];
        if ((s.flags & dx7_bridge::kPauseSegmentFlagSelected) != 0u) {
            continue;
        }
        emitLineQuad(s.x0, s.y0, s.x1, s.y1, allyHalfIn, kAllyLineFill);
    }

    // 2. Unselected ally compact destination markers
    for (uint32_t i = 0u; i < cappedMarkers; ++i) {
        const ProjectedPauseMarker& m = markers[i];
        if (m.kind != dx7_bridge::kPauseMarkerKindAllyDest) {
            continue;
        }
        if (!std::isfinite(m.screenX) || !std::isfinite(m.screenY)) {
            continue;
        }
        const float a = std::clamp(m.alpha, 0.0f, 1.0f);
        const float outCol[4] = {kAllyDestOutline[0], kAllyDestOutline[1], kAllyDestOutline[2], kAllyDestOutline[3] * a};
        const float fillCol[4] = {kAllyDestFill[0], kAllyDestFill[1], kAllyDestFill[2], kAllyDestFill[3] * a};
        const float cx = std::floor(m.screenX) + 0.5f;
        const float cy = std::floor(m.screenY) + 0.5f;
        emitDiamond(cx, cy, allyDotOut, outCol);
        emitDiamond(cx, cy, allyDotIn, fillCol);
        ++drawnMarkers;
    }

    // 3. Selected unit route lines (drawn on top of unselected allies)
    for (uint32_t i = 0u; i < cappedSegs; ++i) {
        const ProjectedPauseSegment& s = segments[i];
        if ((s.flags & dx7_bridge::kPauseSegmentFlagSelected) == 0u) {
            continue;
        }
        emitLineQuad(s.x0, s.y0, s.x1, s.y1, selHalfOut, kSelectedLineOutline);
        ++drawnSegs;
    }
    for (uint32_t i = 0u; i < cappedSegs; ++i) {
        const ProjectedPauseSegment& s = segments[i];
        if ((s.flags & dx7_bridge::kPauseSegmentFlagSelected) == 0u) {
            continue;
        }
        emitLineQuad(s.x0, s.y0, s.x1, s.y1, selHalfIn, kSelectedLineFill);
    }

    // 4. Selected unit distinctive destination reticles
    for (uint32_t i = 0u; i < cappedMarkers; ++i) {
        const ProjectedPauseMarker& m = markers[i];
        if (m.kind != dx7_bridge::kPauseMarkerKindSelectedDest) {
            continue;
        }
        if (!std::isfinite(m.screenX) || !std::isfinite(m.screenY)) {
            continue;
        }
        const float a = std::clamp(m.alpha, 0.0f, 1.0f);
        emitSelectedReticle(std::floor(m.screenX), std::floor(m.screenY), a);
        ++drawnMarkers;
    }

    // 5. Failed / unreachable click red X markers (always on top)
    for (uint32_t i = 0u; i < cappedMarkers; ++i) {
        const ProjectedPauseMarker& m = markers[i];
        if (m.kind != dx7_bridge::kPauseMarkerKindFailed) {
            continue;
        }
        if (!std::isfinite(m.screenX) || !std::isfinite(m.screenY)) {
            continue;
        }
        const float a = std::clamp(m.alpha, 0.0f, 1.0f);
        if (a <= 0.01f) {
            continue;
        }
        const float outCol[4] = {kFailedOutline[0], kFailedOutline[1], kFailedOutline[2], kFailedOutline[3] * a};
        const float fillCol[4] = {kFailedFill[0], kFailedFill[1], kFailedFill[2], kFailedFill[3] * a};
        const float cx = std::floor(m.screenX) + 0.5f;
        const float cy = std::floor(m.screenY) + 0.5f;
        emitLineQuad(cx - failArm, cy - failArm, cx + failArm, cy + failArm, failHalfOut, outCol);
        emitLineQuad(cx - failArm, cy + failArm, cx + failArm, cy - failArm, failHalfOut, outCol);
        emitLineQuad(cx - failArm, cy - failArm, cx + failArm, cy + failArm, failHalfIn, fillCol);
        emitLineQuad(cx - failArm, cy + failArm, cx + failArm, cy - failArm, failHalfIn, fillCol);
        ++drawnMarkers;
    }

    if (lootOverlayVerts_.empty() || (drawnSegs == 0u && drawnMarkers == 0u)) {
        return false;
    }

    ID3D11Buffer* vb = nullptr;
    uint32_t vbOffset = 0u;
    const uint32_t vbBytes = static_cast<uint32_t>(lootOverlayVerts_.size() * sizeof(LootOverlayVertex));
    if (!UploadDynamicVertices(
            lootOverlayVerts_.data(),
            vbBytes,
            static_cast<uint32_t>(sizeof(LootOverlayVertex)),
            vb,
            vbOffset)) {
        return false;
    }

    UnbindPipelineViews();

    D3D11_VIEWPORT fullVp{};
    fullVp.TopLeftX = 0.0f;
    fullVp.TopLeftY = 0.0f;
    fullVp.Width = static_cast<float>(rtW);
    fullVp.Height = static_cast<float>(rtH);
    fullVp.MinDepth = 0.0f;
    fullVp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const UINT stride = static_cast<UINT>(sizeof(LootOverlayVertex));
    const UINT offset = static_cast<UINT>(vbOffset);

    ID3D11RenderTargetView* targetRtvPtr = targetRtv.Get();
    context_->OMSetRenderTargets(1u, &targetRtvPtr, nullptr);
    context_->RSSetViewports(1u, &fullVp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(lootOverlayBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(lootOverlayInputLayout_);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->IASetVertexBuffers(0u, 1u, &vb, &stride, &offset);
    context_->VSSetShader(lootOverlayVs_, nullptr, 0u);
    context_->PSSetShader(lootOverlayPs_, nullptr, 0u);
    context_->Draw(static_cast<UINT>(lootOverlayVerts_.size()), 0u);

    ID3D11Buffer* nullVb = nullptr;
    const UINT zero = 0u;
    context_->IASetVertexBuffers(0u, 1u, &nullVb, &zero, &zero);
    UnbindPipelineViews();
    targetSurface->MarkGpuAuthoritative();
    ++stats_.pauseOverlayPassesRendered;
    stats_.pauseSegmentsRendered += drawnSegs;
    stats_.pauseMarkersRendered += drawnMarkers;
    return true;
}

bool D3D11Backend::EnsurePauseBannerTexture(uint32_t language, uint32_t targetHeight) {
    const uint32_t normalizedLang = (language == dx7_bridge::kPauseBannerLangRu)
        ? dx7_bridge::kPauseBannerLangRu
        : dx7_bridge::kPauseBannerLangEn;
    const uint32_t quantizedHeight = std::clamp(targetHeight, 480u, 4320u);

    if (pauseBannerTex_ && pauseBannerSrv_ &&
        pauseBannerLang_ == normalizedLang &&
        pauseBannerTargetHeight_ == quantizedHeight) {
        return true;
    }

    ReleasePauseBannerTexture();
    if (!device_) {
        return false;
    }

    const float scale = std::clamp(static_cast<float>(quantizedHeight) / 1080.0f, 0.70f, 2.25f);
    const int fontPx = std::clamp(static_cast<int>(std::lround(32.0f * scale)), 22, 80);
    const wchar_t* const text =
        (normalizedLang == dx7_bridge::kPauseBannerLangRu) ? L"\u041F \u0410 \u0423 \u0417 \u0410" : L"P A U S E";
    const int textLen = static_cast<int>(std::wcslen(text));

    HDC memDc = CreateCompatibleDC(nullptr);
    if (!memDc) {
        return false;
    }

    HFONT font = CreateFontW(
        -fontPx,
        0,
        0,
        0,
        FW_BOLD,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_TT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_SWISS,
        L"Segoe UI"
    );
    if (!font) {
        font = CreateFontW(
            -fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial"
        );
    }
    if (!font) {
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ prevFont = SelectObject(memDc, font);
    SIZE textSize{};
    GetTextExtentPoint32W(memDc, text, textLen, &textSize);

    const int padX = std::max(22, static_cast<int>(std::lround(26.0f * scale)));
    const int padY = std::max(8, static_cast<int>(std::lround(10.0f * scale)));
    const int texW = std::max(64, static_cast<int>(textSize.cx) + padX * 2);
    const int texH = std::max(28, static_cast<int>(textSize.cy) + padY * 2);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = texW;
    bmi.bmiHeader.biHeight = -texH; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0u);
    if (!dib || !dibBits) {
        SelectObject(memDc, prevFont);
        DeleteObject(font);
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ prevBmp = SelectObject(memDc, dib);
    std::memset(dibBits, 0, static_cast<size_t>(texW) * static_cast<size_t>(texH) * 4u);

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(255, 255, 255));
    RECT drawRc{0, 0, texW, texH};
    DrawTextW(memDc, text, textLen, &drawRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    GdiFlush();

    // Extract clean anti-aliased glyph coverage [0..1] from white-on-black DIB.
    const auto* bgra = static_cast<const uint8_t*>(dibBits);
    std::vector<float> cov(static_cast<size_t>(texW) * static_cast<size_t>(texH), 0.0f);
    for (int y = 0; y < texH; ++y) {
        for (int x = 0; x < texW; ++x) {
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(texW) + static_cast<size_t>(x);
            const uint8_t b = bgra[idx * 4u + 0u];
            const uint8_t g = bgra[idx * 4u + 1u];
            const uint8_t r = bgra[idx * 4u + 2u];
            const uint8_t m = std::max({r, g, b});
            cov[idx] = static_cast<float>(m) / 255.0f;
        }
    }

    SelectObject(memDc, prevBmp);
    SelectObject(memDc, prevFont);
    DeleteObject(dib);
    DeleteObject(font);
    DeleteDC(memDc);

    // Compose subtle military-HUD plaque + soft dark drop shadow + crisp warm-amber lettering.
    std::vector<uint8_t> rgba(static_cast<size_t>(texW) * static_cast<size_t>(texH) * 4u, 0u);
    const float radius = std::max(4.0f, 6.0f * scale);
    const float borderPx = std::max(1.0f, std::round(1.25f * scale));
    const int shadowOff = std::max(1, static_cast<int>(std::lround(1.6f * scale)));
    const float halfW = 0.5f * static_cast<float>(texW);
    const float halfH = 0.5f * static_cast<float>(texH);

    auto blendOver = [](float dst[4], const float src[4]) noexcept {
        const float sa = std::clamp(src[3], 0.0f, 1.0f);
        const float da = std::clamp(dst[3], 0.0f, 1.0f);
        const float outA = sa + da * (1.0f - sa);
        if (outA <= 1.0e-5f) {
            dst[0] = dst[1] = dst[2] = dst[3] = 0.0f;
            return;
        }
        const float invOutA = 1.0f / outA;
        dst[0] = (src[0] * sa + dst[0] * da * (1.0f - sa)) * invOutA;
        dst[1] = (src[1] * sa + dst[1] * da * (1.0f - sa)) * invOutA;
        dst[2] = (src[2] * sa + dst[2] * da * (1.0f - sa)) * invOutA;
        dst[3] = outA;
    };

    for (int y = 0; y < texH; ++y) {
        for (int x = 0; x < texW; ++x) {
            const float px = static_cast<float>(x) + 0.5f - halfW;
            const float py = static_cast<float>(y) + 0.5f - halfH;
            const float qx = std::fabs(px) - (halfW - radius - 1.0f);
            const float qy = std::fabs(py) - (halfH - radius - 1.0f);
            const float ox = std::max(qx, 0.0f);
            const float oy = std::max(qy, 0.0f);
            const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;

            float out[4] = {0.0f, 0.0f, 0.0f, 0.0f};

            // 1. Subtle dark rounded plaque with thin warm military hairline border.
            const float plaqueCov = std::clamp(0.5f - dist, 0.0f, 1.0f);
            if (plaqueCov > 0.0f) {
                const float bg[4] = {10.0f / 255.0f, 13.0f / 255.0f, 17.0f / 255.0f, 0.58f * plaqueCov};
                blendOver(out, bg);
                if (dist > -borderPx - 0.5f) {
                    const float innerEdge = std::clamp(dist + borderPx + 0.5f, 0.0f, 1.0f);
                    const float borderAlpha = plaqueCov * innerEdge * 0.42f;
                    const float brd[4] = {228.0f / 255.0f, 198.0f / 255.0f, 128.0f / 255.0f, borderAlpha};
                    blendOver(out, brd);
                }
            }

            // 2. Soft dark drop-shadow behind glyphs for high contrast on bright snow/sky.
            float shadowCov = 0.0f;
            for (int sy = -1; sy <= 1; ++sy) {
                const int yy = y - shadowOff + sy;
                if (yy < 0 || yy >= texH) continue;
                for (int sx = -1; sx <= 1; ++sx) {
                    const int xx = x - shadowOff + sx;
                    if (xx < 0 || xx >= texW) continue;
                    shadowCov = std::max(shadowCov, cov[static_cast<size_t>(yy) * static_cast<size_t>(texW) + static_cast<size_t>(xx)]);
                }
            }
            if (shadowCov > 0.0f) {
                const float sh[4] = {4.0f / 255.0f, 6.0f / 255.0f, 8.0f / 255.0f, 0.85f * shadowCov};
                blendOver(out, sh);
            }

            // 3. Crisp warm off-white/amber lettering.
            const float glyphCov = cov[static_cast<size_t>(y) * static_cast<size_t>(texW) + static_cast<size_t>(x)];
            if (glyphCov > 0.0f) {
                const float fg[4] = {246.0f / 255.0f, 234.0f / 255.0f, 200.0f / 255.0f, glyphCov};
                blendOver(out, fg);
            }

            const size_t dstIdx = (static_cast<size_t>(y) * static_cast<size_t>(texW) + static_cast<size_t>(x)) * 4u;
            rgba[dstIdx + 0u] = static_cast<uint8_t>(std::lround(std::clamp(out[0], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 1u] = static_cast<uint8_t>(std::lround(std::clamp(out[1], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 2u] = static_cast<uint8_t>(std::lround(std::clamp(out[2], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 3u] = static_cast<uint8_t>(std::lround(std::clamp(out[3], 0.0f, 1.0f) * 255.0f));
        }
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = static_cast<UINT>(texW);
    texDesc.Height = static_cast<UINT>(texH);
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = 1u;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1u;
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = rgba.data();
    initData.SysMemPitch = static_cast<UINT>(texW) * 4u;

    HRESULT hr = device_->CreateTexture2D(&texDesc, &initData, &pauseBannerTex_);
    if (FAILED(hr) || !pauseBannerTex_) {
        CheckDeviceRemoved(hr);
        return false;
    }

    hr = device_->CreateShaderResourceView(pauseBannerTex_, nullptr, &pauseBannerSrv_);
    if (FAILED(hr) || !pauseBannerSrv_) {
        CheckDeviceRemoved(hr);
        ReleasePauseBannerTexture();
        return false;
    }

    pauseBannerLang_ = normalizedLang;
    pauseBannerTargetHeight_ = quantizedHeight;
    pauseBannerTexW_ = static_cast<uint32_t>(texW);
    pauseBannerTexH_ = static_cast<uint32_t>(texH);
    return true;
}

bool D3D11Backend::RenderPauseBannerToTarget(
    ID3D11RenderTargetView* targetRtv,
    uint32_t targetWidth,
    uint32_t targetHeight,
    const BwDx7PauseBannerState& bannerState,
    float alphaOverride
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (bannerState.active == 0u) {
        pauseBannerWasActive_ = false;
        pauseBannerStartTick_ = 0;
        return false;
    }

    if (!IsInitialized() || IsDeviceLost() || !targetRtv ||
        !presentVs_ || !pauseBannerPs_ || !presentCb_ || !pauseBannerCb_ ||
        !presentRs_ || !presentDss_ || !pauseBannerBs_ || !linearSampler_ ||
        targetWidth == 0u || targetHeight == 0u) {
        return false;
    }

    if (!EnsurePauseBannerTexture(bannerState.language, targetHeight) || !pauseBannerSrv_) {
        return false;
    }

    float pulseAlpha = 1.0f;
    if (alphaOverride >= 0.0f && std::isfinite(alphaOverride)) {
        pulseAlpha = std::clamp(alphaOverride, 0.0f, 1.0f);
    } else {
        LARGE_INTEGER now{};
        LARGE_INTEGER freq{};
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        if (!pauseBannerWasActive_) {
            pauseBannerWasActive_ = true;
            pauseBannerStartTick_ = now.QuadPart;
        }
        double elapsedSec = 0.0;
        if (freq.QuadPart > 0 && now.QuadPart >= pauseBannerStartTick_) {
            elapsedSec = static_cast<double>(now.QuadPart - pauseBannerStartTick_) /
                         static_cast<double>(freq.QuadPart);
        }
        pulseAlpha = ComputePauseBannerPulseAlpha(elapsedSec);
    }

    const uint32_t drawW = std::min(pauseBannerTexW_, targetWidth);
    const uint32_t drawH = std::min(pauseBannerTexH_, targetHeight);
    const float vpX = std::floor(0.5f * static_cast<float>(targetWidth - drawW));
    const float vpY = std::floor(std::max(10.0f, static_cast<float>(targetHeight) * 0.024f));

    const PresentConstantData uvCb{0.0f, 0.0f, 1.0f, 1.0f};
    const PauseBannerConstantData bannerCb{pulseAlpha, 0.0f, 0.0f, 0.0f};
    context_->UpdateSubresource(presentCb_, 0u, nullptr, &uvCb, 0u, 0u);
    context_->UpdateSubresource(pauseBannerCb_, 0u, nullptr, &bannerCb, 0u, 0u);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = vpX;
    vp.TopLeftY = vpY;
    vp.Width = static_cast<float>(drawW);
    vp.Height = static_cast<float>(drawH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->OMSetRenderTargets(1u, &targetRtv, nullptr);
    context_->RSSetViewports(1u, &vp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(pauseBannerBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(presentVs_, nullptr, 0u);
    context_->VSSetConstantBuffers(0u, 1u, &presentCb_);
    context_->PSSetShader(pauseBannerPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(1u, 1u, &pauseBannerCb_);
    context_->PSSetSamplers(0u, 1u, &linearSampler_);
    context_->PSSetShaderResources(0u, 1u, &pauseBannerSrv_);

    context_->Draw(3u, 0u);

    ID3D11Buffer* nullCb = nullptr;
    context_->PSSetConstantBuffers(1u, 1u, &nullCb);
    UnbindPipelineViews();
    ++stats_.pauseBannersRendered;
    return true;
}

// ---------------------------------------------------------------------------
// Achievement Unlock Toast Overlay (Bottom-Right FIFO Queue, ABI v11)
// ---------------------------------------------------------------------------

bool D3D11Backend::ComputeAchievementToastAnim(
    double elapsedSec,
    float& outAlpha,
    float& outSlideFrac
) noexcept {
    constexpr double kSlideInSec = 0.35;
    constexpr double kHoldEndSec = 3.85;
    constexpr double kTotalSec   = 4.30;

    if (!std::isfinite(elapsedSec) || elapsedSec < 0.0) {
        outAlpha = 0.0f;
        outSlideFrac = 1.0f;
        return true;
    }
    if (elapsedSec >= kTotalSec) {
        outAlpha = 0.0f;
        outSlideFrac = 0.0f;
        return false;
    }
    if (elapsedSec < kSlideInSec) {
        const float t = static_cast<float>(elapsedSec / kSlideInSec);
        const float inv = 1.0f - t;
        const float easeOut = 1.0f - inv * inv * inv;
        outAlpha = std::clamp(easeOut, 0.0f, 1.0f);
        outSlideFrac = 1.0f - easeOut;
        return true;
    }
    if (elapsedSec < kHoldEndSec) {
        outAlpha = 1.0f;
        outSlideFrac = 0.0f;
        return true;
    }
    const float t = static_cast<float>((elapsedSec - kHoldEndSec) / (kTotalSec - kHoldEndSec));
    outAlpha = std::clamp(1.0f - t, 0.0f, 1.0f);
    outSlideFrac = 0.0f;
    return true;
}

void D3D11Backend::ReleaseAchievementToastTexture() noexcept {
    SafeRelease(achToastSrv_);
    SafeRelease(achToastTex_);
    achToastTargetHeight_ = 0u;
    achToastTexW_ = 0u;
    achToastTexH_ = 0u;
}

void D3D11Backend::EnsureAchievementAtlasLoaded() {
    if (achAtlasAttempted_) {
        return;
    }
    achAtlasAttempted_ = true;

    const std::wstring baseDir = TrimTrailingPathSeparators(GetEffectiveAssetBaseDir());
    if (baseDir.empty()) {
        return;
    }

    const std::wstring candidates[2] = {
        baseDir + L"\\bw_launcher\\achievements_atlas.png",
        baseDir + L"\\bw_assets\\achievements\\achievements_atlas.png",
    };

    for (const auto& candidate : candidates) {
        const std::wstring openPath = ToWin32LongPath(candidate);
        HANDLE hFile = CreateFileW(
            openPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr
        );
        if (hFile == INVALID_HANDLE_VALUE) {
            continue;
        }
        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 ||
            fileSize.QuadPart > 16 * 1024 * 1024) {
            CloseHandle(hFile);
            continue;
        }
        const size_t totalBytes = static_cast<size_t>(fileSize.QuadPart);
        std::vector<uint8_t> raw(totalBytes);
        size_t totalRead = 0u;
        bool readOk = true;
        while (totalRead < totalBytes) {
            DWORD bytesRead = 0u;
            const DWORD chunk = static_cast<DWORD>(totalBytes - totalRead);
            if (!ReadFile(hFile, raw.data() + totalRead, chunk, &bytesRead, nullptr) || bytesRead == 0u) {
                readOk = false;
                break;
            }
            totalRead += bytesRead;
        }
        CloseHandle(hFile);
        if (!readOk || totalRead != totalBytes) {
            continue;
        }

        int w = 0, h = 0, ch = 0;
        stbi_uc* pixels = stbi_load_from_memory(raw.data(), static_cast<int>(raw.size()), &w, &h, &ch, 4);
        if (pixels && w >= 64 && h >= 64) {
            achAtlasW_ = w;
            achAtlasH_ = h;
            achAtlasRgba_.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
            stbi_image_free(pixels);
            return;
        }
        if (pixels) {
            stbi_image_free(pixels);
        }
    }
}

void D3D11Backend::PlayAchievementChimeAsync() const noexcept {
    try {
        const std::wstring baseDir = TrimTrailingPathSeparators(GetEffectiveAssetBaseDir());
        if (baseDir.empty()) {
            return;
        }
        const std::wstring wavPath = baseDir + L"\\bw_assets\\achievements\\unlock.wav";
        const std::wstring openPath = ToWin32LongPath(wavPath);
        const DWORD attrs = GetFileAttributesW(openPath.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
            return;
        }
        std::wstring playTarget = wavPath;
        if (playTarget.size() >= MAX_PATH) {
            const DWORD shortLen = GetShortPathNameW(openPath.c_str(), nullptr, 0u);
            if (shortLen > 1u) {
                std::wstring shortBuf(shortLen, L'\0');
                const DWORD written = GetShortPathNameW(openPath.c_str(), shortBuf.data(), shortLen);
                if (written > 0u && written < shortLen) {
                    shortBuf.resize(written);
                    playTarget = std::move(shortBuf);
                }
            }
        }
        PlaySoundW(playTarget.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
    } catch (...) {
    }
}

bool D3D11Backend::BuildAchievementToastTexture(
    const BwDx7AchievementToast& toast,
    uint32_t targetHeight
) {
    ReleaseAchievementToastTexture();
    if (!device_ || targetHeight == 0u) {
        return false;
    }

    EnsureAchievementAtlasLoaded();

    const uint32_t quantizedHeight = std::clamp(targetHeight, 480u, 2160u);
    const float scale = std::clamp(static_cast<float>(quantizedHeight) / 720.0f, 0.85f, 1.65f);

    const int texW = std::max(280, static_cast<int>(std::lround(356.0f * scale)));
    const int texH = std::max(64,  static_cast<int>(std::lround(76.0f * scale)));
    const int iconSize = std::max(44, static_cast<int>(std::lround(52.0f * scale)));
    const int accentW  = std::max(3,  static_cast<int>(std::lround(4.0f * scale)));
    const int padX     = std::max(10, static_cast<int>(std::lround(12.0f * scale)));
    const int iconX    = accentW + padX;
    const int iconY    = (texH - iconSize) / 2;
    const int textX    = iconX + iconSize + padX;
    const int textW    = std::max(80, texW - textX - padX);

    // Convert UTF-8 title -> UTF-16 for crisp GDI rendering (supports EN, umlauts, & RU Cyrillic).
    std::wstring titleW;
    const int reqW = MultiByteToWideChar(CP_UTF8, 0, toast.titleUtf8, -1, nullptr, 0);
    if (reqW > 1) {
        titleW.resize(static_cast<size_t>(reqW));
        const int written = MultiByteToWideChar(CP_UTF8, 0, toast.titleUtf8, -1, titleW.data(), reqW);
        if (written > 1) {
            titleW.resize(static_cast<size_t>(written - 1));
        } else {
            titleW.clear();
        }
    }
    if (titleW.empty()) {
        titleW = L"Achievement";
    }

    const wchar_t* headerText =
        (toast.language == dx7_bridge::kPauseBannerLangRu)
            ? L"\x0414\x041E\x0421\x0422\x0418\x0416\x0415\x041D\x0418\x0415 \x041F\x041E\x041B\x0423\x0427\x0415\x041D\x041E"
            : L"ACHIEVEMENT UNLOCKED";

    const int headerFontPx = std::max(10, static_cast<int>(std::lround(11.5f * scale)));
    const int titleFontPx  = std::max(13, static_cast<int>(std::lround(15.0f * scale)));

    auto rasterizeTextCoverage = [&](const wchar_t* str, int fontPx, int weight, RECT rc, UINT fmt, std::vector<float>& outCov) {
        outCov.assign(static_cast<size_t>(texW) * static_cast<size_t>(texH), 0.0f);
        HDC memDc = CreateCompatibleDC(nullptr);
        if (!memDc) return;
        HFONT font = CreateFontW(
            -fontPx, 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
        );
        if (!font) {
            font = CreateFontW(
                -fontPx, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial"
            );
        }
        if (!font) {
            DeleteDC(memDc);
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = texW;
        bmi.bmiHeader.biHeight = -texH;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0u);
        if (dib && bits) {
            HGDIOBJ prevBmp = SelectObject(memDc, dib);
            HGDIOBJ prevFont = SelectObject(memDc, font);
            std::memset(bits, 0, static_cast<size_t>(texW) * static_cast<size_t>(texH) * 4u);
            SetBkMode(memDc, TRANSPARENT);
            SetTextColor(memDc, RGB(255, 255, 255));
            DrawTextW(memDc, str, -1, &rc, fmt | DT_NOPREFIX);
            GdiFlush();
            const auto* bgra = static_cast<const uint8_t*>(bits);
            for (size_t i = 0u; i < outCov.size(); ++i) {
                const uint8_t m = std::max({bgra[i * 4u + 0u], bgra[i * 4u + 1u], bgra[i * 4u + 2u]});
                outCov[i] = static_cast<float>(m) / 255.0f;
            }
            SelectObject(memDc, prevFont);
            SelectObject(memDc, prevBmp);
            DeleteObject(dib);
        }
        DeleteObject(font);
        DeleteDC(memDc);
    };

    const int headerTop = std::max(8, static_cast<int>(std::lround(11.0f * scale)));
    const int titleTop  = headerTop + headerFontPx + std::max(4, static_cast<int>(std::lround(5.0f * scale)));

    std::vector<float> headerCov;
    std::vector<float> titleCov;
    rasterizeTextCoverage(
        headerText, headerFontPx, FW_BOLD,
        RECT{textX, headerTop, textX + textW, headerTop + headerFontPx + 6},
        DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS,
        headerCov
    );
    rasterizeTextCoverage(
        titleW.c_str(), titleFontPx, FW_SEMIBOLD,
        RECT{textX, titleTop, textX + textW, texH - 6},
        DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS,
        titleCov
    );

    // Prepare icon crop parameters from 16x16 grid of 64x64 tiles (rows 0..2 unlocked).
    constexpr uint32_t kAtlasCols = 16u;
    constexpr uint32_t kAtlasMaxIcons = 256u;
    constexpr int kAtlasCell = 64;
    const bool validIconIndex = (toast.iconIndex < kAtlasMaxIcons);
    const int tileCol = validIconIndex ? static_cast<int>(toast.iconIndex % kAtlasCols) : 0;
    const int tileRow = validIconIndex ? static_cast<int>(toast.iconIndex / kAtlasCols) : 0;
    const int tileSrcX = tileCol * kAtlasCell;
    const int tileSrcY = tileRow * kAtlasCell;
    const bool hasAtlasTile =
        validIconIndex &&
        !achAtlasRgba_.empty() &&
        achAtlasW_ >= kAtlasCell &&
        achAtlasH_ >= kAtlasCell &&
        (tileSrcX + kAtlasCell) <= achAtlasW_ &&
        (tileSrcY + kAtlasCell) <= achAtlasH_;

    auto sampleAtlasIcon = [&](float u, float v, float outC[4]) noexcept {
        if (!hasAtlasTile) {
            // Crisp fallback amber-bordered military badge emblem when atlas file is absent.
            const float cx = u - 0.5f;
            const float cy = v - 0.5f;
            const float r = std::sqrt(cx * cx + cy * cy);
            if (r < 0.34f) {
                outC[0] = 240.0f / 255.0f;
                outC[1] = 149.0f / 255.0f;
                outC[2] = 54.0f / 255.0f;
                outC[3] = 0.92f;
            } else {
                outC[0] = 24.0f / 255.0f;
                outC[1] = 30.0f / 255.0f;
                outC[2] = 38.0f / 255.0f;
                outC[3] = 0.95f;
            }
            return;
        }
        const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(kAtlasCell - 1);
        const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(kAtlasCell - 1);
        const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, kAtlasCell - 1);
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, kAtlasCell - 1);
        const int x1 = std::min(x0 + 1, kAtlasCell - 1);
        const int y1 = std::min(y0 + 1, kAtlasCell - 1);
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);

        auto fetch = [&](int lx, int ly, float c[4]) noexcept {
            const size_t idx = (static_cast<size_t>(tileSrcY + ly) * static_cast<size_t>(achAtlasW_) +
                                static_cast<size_t>(tileSrcX + lx)) * 4u;
            c[0] = static_cast<float>(achAtlasRgba_[idx + 0u]) / 255.0f;
            c[1] = static_cast<float>(achAtlasRgba_[idx + 1u]) / 255.0f;
            c[2] = static_cast<float>(achAtlasRgba_[idx + 2u]) / 255.0f;
            c[3] = static_cast<float>(achAtlasRgba_[idx + 3u]) / 255.0f;
        };
        float c00[4], c10[4], c01[4], c11[4];
        fetch(x0, y0, c00); fetch(x1, y0, c10);
        fetch(x0, y1, c01); fetch(x1, y1, c11);
        for (int k = 0; k < 4; ++k) {
            const float top = c00[k] * (1.0f - tx) + c10[k] * tx;
            const float bot = c01[k] * (1.0f - tx) + c11[k] * tx;
            outC[k] = top * (1.0f - ty) + bot * ty;
        }
    };

    auto blendOver = [](float dst[4], const float src[4]) noexcept {
        const float sa = std::clamp(src[3], 0.0f, 1.0f);
        const float da = std::clamp(dst[3], 0.0f, 1.0f);
        const float outA = sa + da * (1.0f - sa);
        if (outA <= 1.0e-5f) {
            dst[0] = dst[1] = dst[2] = dst[3] = 0.0f;
            return;
        }
        const float invOutA = 1.0f / outA;
        dst[0] = (src[0] * sa + dst[0] * da * (1.0f - sa)) * invOutA;
        dst[1] = (src[1] * sa + dst[1] * da * (1.0f - sa)) * invOutA;
        dst[2] = (src[2] * sa + dst[2] * da * (1.0f - sa)) * invOutA;
        dst[3] = outA;
    };

    std::vector<uint8_t> rgba(static_cast<size_t>(texW) * static_cast<size_t>(texH) * 4u, 0u);
    const float radius = std::max(5.0f, 7.0f * scale);
    const float borderPx = std::max(1.0f, std::round(1.25f * scale));
    const float halfW = 0.5f * static_cast<float>(texW);
    const float halfH = 0.5f * static_cast<float>(texH);

    for (int y = 0; y < texH; ++y) {
        for (int x = 0; x < texW; ++x) {
            const float px = static_cast<float>(x) + 0.5f - halfW;
            const float py = static_cast<float>(y) + 0.5f - halfH;
            const float qx = std::fabs(px) - (halfW - radius - 1.0f);
            const float qy = std::fabs(py) - (halfH - radius - 1.0f);
            const float ox = std::max(qx, 0.0f);
            const float oy = std::max(qy, 0.0f);
            const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;

            float out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            const float cardCov = std::clamp(0.5f - dist, 0.0f, 1.0f);
            if (cardCov > 0.0f) {
                // Dark forged-iron dossier card with subtle vertical gradient.
                const float vGrad = static_cast<float>(y) / static_cast<float>(texH);
                const float bg[4] = {
                    (20.0f - 5.0f * vGrad) / 255.0f,
                    (24.0f - 5.0f * vGrad) / 255.0f,
                    (31.0f - 5.0f * vGrad) / 255.0f,
                    0.94f * cardCov
                };
                blendOver(out, bg);

                // Forged hazard-amber left accent stripe.
                if (x < accentW + 1) {
                    const float accent[4] = {240.0f / 255.0f, 149.0f / 255.0f, 54.0f / 255.0f, cardCov};
                    blendOver(out, accent);
                }

                // Hairline warm-steel border.
                if (dist > -borderPx - 0.5f) {
                    const float innerEdge = std::clamp(dist + borderPx + 0.5f, 0.0f, 1.0f);
                    const float brd[4] = {196.0f / 255.0f, 162.0f / 255.0f, 102.0f / 255.0f, cardCov * innerEdge * 0.55f};
                    blendOver(out, brd);
                }

                // Icon frame + unlocked 64x64 tile.
                if (x >= iconX - 1 && x <= iconX + iconSize &&
                    y >= iconY - 1 && y <= iconY + iconSize) {
                    if (x == iconX - 1 || x == iconX + iconSize ||
                        y == iconY - 1 || y == iconY + iconSize) {
                        const float frame[4] = {92.0f / 255.0f, 106.0f / 255.0f, 124.0f / 255.0f, 0.75f * cardCov};
                        blendOver(out, frame);
                    } else {
                        const float u = (static_cast<float>(x - iconX) + 0.5f) / static_cast<float>(iconSize);
                        const float v = (static_cast<float>(y - iconY) + 0.5f) / static_cast<float>(iconSize);
                        float ic[4]{};
                        sampleAtlasIcon(u, v, ic);
                        ic[3] *= cardCov;
                        blendOver(out, ic);
                    }
                }

                // Crisp header ("ACHIEVEMENT UNLOCKED" / "ДОСТИЖЕНИЕ ПОЛУЧЕНО") in forged amber.
                const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(texW) + static_cast<size_t>(x);
                if (headerCov[idx] > 0.0f) {
                    const float fg[4] = {240.0f / 255.0f, 164.0f / 255.0f, 70.0f / 255.0f, headerCov[idx] * cardCov};
                    blendOver(out, fg);
                }

                // Crisp off-white achievement title with subtle 1px drop shadow.
                if (x > 0 && y > 0) {
                    const size_t shIdx = static_cast<size_t>(y - 1) * static_cast<size_t>(texW) + static_cast<size_t>(x - 1);
                    if (titleCov[shIdx] > 0.0f) {
                        const float sh[4] = {4.0f / 255.0f, 6.0f / 255.0f, 9.0f / 255.0f, titleCov[shIdx] * 0.75f * cardCov};
                        blendOver(out, sh);
                    }
                }
                if (titleCov[idx] > 0.0f) {
                    const float fg[4] = {242.0f / 255.0f, 245.0f / 255.0f, 250.0f / 255.0f, titleCov[idx] * cardCov};
                    blendOver(out, fg);
                }
            }

            const size_t dstIdx = (static_cast<size_t>(y) * static_cast<size_t>(texW) + static_cast<size_t>(x)) * 4u;
            rgba[dstIdx + 0u] = static_cast<uint8_t>(std::lround(std::clamp(out[0], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 1u] = static_cast<uint8_t>(std::lround(std::clamp(out[1], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 2u] = static_cast<uint8_t>(std::lround(std::clamp(out[2], 0.0f, 1.0f) * 255.0f));
            rgba[dstIdx + 3u] = static_cast<uint8_t>(std::lround(std::clamp(out[3], 0.0f, 1.0f) * 255.0f));
        }
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = static_cast<UINT>(texW);
    texDesc.Height = static_cast<UINT>(texH);
    texDesc.MipLevels = 1u;
    texDesc.ArraySize = 1u;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1u;
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = rgba.data();
    initData.SysMemPitch = static_cast<UINT>(texW) * 4u;

    HRESULT hr = device_->CreateTexture2D(&texDesc, &initData, &achToastTex_);
    if (FAILED(hr) || !achToastTex_) {
        CheckDeviceRemoved(hr);
        return false;
    }

    hr = device_->CreateShaderResourceView(achToastTex_, nullptr, &achToastSrv_);
    if (FAILED(hr) || !achToastSrv_) {
        CheckDeviceRemoved(hr);
        ReleaseAchievementToastTexture();
        return false;
    }

    achToastTargetHeight_ = quantizedHeight;
    achToastTexW_ = static_cast<uint32_t>(texW);
    achToastTexH_ = static_cast<uint32_t>(texH);
    return true;
}

bool D3D11Backend::RenderAchievementToastToTarget(
    ID3D11RenderTargetView* targetRtv,
    uint32_t targetWidth,
    uint32_t targetHeight,
    double elapsedOverrideSec
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !targetRtv ||
        !presentVs_ || !pauseBannerPs_ || !presentCb_ || !pauseBannerCb_ ||
        !presentRs_ || !presentDss_ || !pauseBannerBs_ || !linearSampler_ ||
        targetWidth == 0u || targetHeight == 0u) {
        return false;
    }

    LARGE_INTEGER now{};
    LARGE_INTEGER freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);

    // Pop next queued toast if idle.
    if (!achToastActive_) {
        BwDx7AchievementToast next{};
        if (!PopBridgeAchievementToast(next)) {
            return false;
        }
        achToastCurrent_ = next;
        achToastActive_ = true;
        achToastStartTick_ = now.QuadPart;
        if (elapsedOverrideSec < 0.0) {
            PlayAchievementChimeAsync();
        }
        if (!BuildAchievementToastTexture(achToastCurrent_, targetHeight)) {
            achToastActive_ = false;
            return false;
        }
    }

    double elapsedSec = elapsedOverrideSec;
    if (elapsedSec < 0.0) {
        elapsedSec = (freq.QuadPart > 0 && now.QuadPart >= achToastStartTick_)
            ? static_cast<double>(now.QuadPart - achToastStartTick_) / static_cast<double>(freq.QuadPart)
            : 0.0;
    }

    float alpha = 0.0f;
    float slideFrac = 0.0f;
    if (!ComputeAchievementToastAnim(elapsedSec, alpha, slideFrac)) {
        achToastActive_ = false;
        ReleaseAchievementToastTexture();
        return false;
    }

    const uint32_t quantizedHeight = std::clamp(targetHeight, 480u, 2160u);
    if (!achToastSrv_ || achToastTargetHeight_ != quantizedHeight) {
        if (!BuildAchievementToastTexture(achToastCurrent_, targetHeight)) {
            achToastActive_ = false;
            return false;
        }
    }

    const uint32_t drawW = std::min(achToastTexW_, targetWidth);
    const uint32_t drawH = std::min(achToastTexH_, targetHeight);
    const float margin = std::max(14.0f, static_cast<float>(targetHeight) * 0.024f);
    const float slideOffset = slideFrac * (static_cast<float>(drawH) + margin);
    const float vpX = std::floor(std::max(0.0f, static_cast<float>(targetWidth) - static_cast<float>(drawW) - margin));
    const float vpY = std::floor(std::max(0.0f, static_cast<float>(targetHeight) - static_cast<float>(drawH) - margin + slideOffset));

    const PresentConstantData uvCb{0.0f, 0.0f, 1.0f, 1.0f};
    const PauseBannerConstantData toastCb{alpha, 0.0f, 0.0f, 0.0f};
    context_->UpdateSubresource(presentCb_, 0u, nullptr, &uvCb, 0u, 0u);
    context_->UpdateSubresource(pauseBannerCb_, 0u, nullptr, &toastCb, 0u, 0u);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = vpX;
    vp.TopLeftY = vpY;
    vp.Width = static_cast<float>(drawW);
    vp.Height = static_cast<float>(drawH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->OMSetRenderTargets(1u, &targetRtv, nullptr);
    context_->RSSetViewports(1u, &vp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(pauseBannerBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(presentVs_, nullptr, 0u);
    context_->VSSetConstantBuffers(0u, 1u, &presentCb_);
    context_->PSSetShader(pauseBannerPs_, nullptr, 0u);
    context_->PSSetConstantBuffers(1u, 1u, &pauseBannerCb_);
    context_->PSSetSamplers(0u, 1u, &linearSampler_);
    context_->PSSetShaderResources(0u, 1u, &achToastSrv_);

    context_->Draw(3u, 0u);

    ID3D11Buffer* nullCb = nullptr;
    context_->PSSetConstantBuffers(1u, 1u, &nullCb);
    UnbindPipelineViews();
    ++stats_.achievementToastsRendered;
    return true;
}

// ---------------------------------------------------------------------------
// Fullscreen-Quad Presentation
// ---------------------------------------------------------------------------

bool D3D11Backend::RenderSurfaceToTarget(
    Dx7Surface* srcSurface,
    ID3D11RenderTargetView* targetRtv,
    uint32_t targetWidth,
    uint32_t targetHeight,
    const RECT* srcRect,
    const RECT* dstRect
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !ArePresentShadersReady()) return false;
    if (!srcSurface || !targetRtv || targetWidth == 0u || targetHeight == 0u) return false;

    ComRef<ID3D11ShaderResourceView> srv = AcquireSurfaceTextureSrv(srcSurface, false);
    if (!srv) return false;

    const uint32_t srcW = srcSurface->GetWidth();
    const uint32_t srcH = srcSurface->GetHeight();
    if (srcW == 0u || srcH == 0u) return false;

    RECT effectiveSrc = srcRect
        ? *srcRect
        : RECT{0, 0, static_cast<LONG>(srcW), static_cast<LONG>(srcH)};
    RECT effectiveDst = dstRect
        ? *dstRect
        : RECT{0, 0, static_cast<LONG>(targetWidth), static_cast<LONG>(targetHeight)};

    if (effectiveSrc.left >= effectiveSrc.right || effectiveSrc.top >= effectiveSrc.bottom ||
        effectiveDst.left >= effectiveDst.right || effectiveDst.top >= effectiveDst.bottom) {
        return false;
    }

    // Clip destination rectangle to [0..targetWidth, 0..targetHeight] while adjusting source UVs
    // proportionally so windows partially off-screen or scrolled still map accurately.
    const float rawDstW = static_cast<float>(effectiveDst.right - effectiveDst.left);
    const float rawDstH = static_cast<float>(effectiveDst.bottom - effectiveDst.top);

    const LONG clipL = std::max<LONG>(effectiveDst.left, 0);
    const LONG clipT = std::max<LONG>(effectiveDst.top, 0);
    const LONG clipR = std::min<LONG>(effectiveDst.right, static_cast<LONG>(targetWidth));
    const LONG clipB = std::min<LONG>(effectiveDst.bottom, static_cast<LONG>(targetHeight));
    if (clipL >= clipR || clipT >= clipB) {
        return true; // Completely clipped off-target; nothing to draw.
    }

    const float tL = static_cast<float>(clipL - effectiveDst.left) / rawDstW;
    const float tT = static_cast<float>(clipT - effectiveDst.top) / rawDstH;
    const float tR = static_cast<float>(clipR - effectiveDst.left) / rawDstW;
    const float tB = static_cast<float>(clipB - effectiveDst.top) / rawDstH;

    const float srcSpanW = static_cast<float>(effectiveSrc.right - effectiveSrc.left);
    const float srcSpanH = static_cast<float>(effectiveSrc.bottom - effectiveSrc.top);

    const float u0 = (static_cast<float>(effectiveSrc.left) + tL * srcSpanW) / static_cast<float>(srcW);
    const float v0 = (static_cast<float>(effectiveSrc.top) + tT * srcSpanH) / static_cast<float>(srcH);
    const float u1 = (static_cast<float>(effectiveSrc.left) + tR * srcSpanW) / static_cast<float>(srcW);
    const float v1 = (static_cast<float>(effectiveSrc.top) + tB * srcSpanH) / static_cast<float>(srcH);

    const PresentConstantData cbData{u0, v0, u1 - u0, v1 - v0};
    context_->UpdateSubresource(presentCb_, 0u, nullptr, &cbData, 0u, 0u);

    const bool exactPixelMatch =
        ((effectiveSrc.right - effectiveSrc.left) == (effectiveDst.right - effectiveDst.left)) &&
        ((effectiveSrc.bottom - effectiveSrc.top) == (effectiveDst.bottom - effectiveDst.top));
    ID3D11SamplerState* sampler = exactPixelMatch ? pointSampler_ : linearSampler_;

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(clipL);
    vp.TopLeftY = static_cast<float>(clipT);
    vp.Width = static_cast<float>(clipR - clipL);
    vp.Height = static_cast<float>(clipB - clipT);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context_->OMSetRenderTargets(1u, &targetRtv, nullptr);
    context_->RSSetViewports(1u, &vp);
    context_->RSSetState(presentRs_);
    context_->OMSetDepthStencilState(presentDss_, 0u);
    context_->OMSetBlendState(presentBs_, blendFactor, 0xFFFFFFFFu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(presentVs_, nullptr, 0u);
    context_->VSSetConstantBuffers(0u, 1u, &presentCb_);
    context_->PSSetShader(presentPs_, nullptr, 0u);
    context_->PSSetSamplers(0u, 1u, &sampler);
    ID3D11ShaderResourceView* srvPtr = srv.Get();
    context_->PSSetShaderResources(0u, 1u, &srvPtr);

    context_->Draw(3u, 0u);

    // Immediately unbind SRVs, shaders, and RTV so context never holds stale references
    // or bindings for subsequent 3D FFP draws.
    UnbindPipelineViews();
    return true;
}

bool D3D11Backend::RenderSurfaceToSurface(
    Dx7Surface* srcSurface,
    Dx7Surface* dstSurface,
    const RECT* srcRect,
    const RECT* dstRect
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!srcSurface || !dstSurface) return false;
    ComRef<ID3D11RenderTargetView> rtv = AcquireSurfaceRtv(dstSurface);
    if (!rtv) return false;

    if (!RenderSurfaceToTarget(srcSurface, rtv.Get(), dstSurface->GetWidth(), dstSurface->GetHeight(), srcRect, dstRect)) {
        return false;
    }
    dstSurface->MarkGpuAuthoritative();
    return true;
}

bool D3D11Backend::ReadbackSurfaceMip0ToCpu(Dx7Surface* surface) {
    // Strict lock ordering: contextMutex_ -> surface->GpuMutex() -> surface->mutex_.
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !surface) {
        if (surface && IsDeviceLost()) {
            surface->SetLost(true);
        }
        return false;
    }
    if (IsDepthFormat(surface->GetPixelFormatEnum())) {
        return false;
    }

    std::lock_guard<std::mutex> gpuLock(surface->GpuMutex());
    Dx7Surface::GpuCache& gpu = surface->GpuCacheRef();
    if (!gpu.gpuAuthoritative || gpu.texture == nullptr || gpu.deviceTag != device_) {
        gpu.gpuAuthoritative = false;
        return true;
    }

    uint32_t rbW = 0u;
    uint32_t rbH = 0u;
    if (!ReadbackTexture2D(gpu.texture, 0u, readbackScratch_, rbW, rbH)) {
        if (IsDeviceLost()) {
            surface->SetLost(true);
        }
        BW_LOG_WARN("ReadbackSurfaceMip0ToCpu: ReadbackTexture2D failed");
        return false;
    }

    if (!surface->ApplyGpuReadbackToCpuLocked(readbackScratch_, rbW, rbH)) {
        return false;
    }

    ++stats_.gpuReadbacks;
    const DWORD rtid = renderThreadId_.load(std::memory_order_acquire);
    if (rtid != 0u && GetCurrentThreadId() != rtid) {
        ++stats_.backgroundThreadReadbacks;
    }
    return true;
}

HRESULT D3D11Backend::PresentSurface(
    Dx7Surface* srcSurface,
    const RECT* srcRect,
    const RECT* dstRect
) {
    int maxFps = 0;
    {
        std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
        if (!IsInitialized() || !swapChain_ || !backBufferRtv_) {
            return kDDERR_GENERIC;
        }
        if (IsDeviceLost()) {
            return kDDERR_SURFACELOST;
        }

        if (!RenderSurfaceToTarget(srcSurface, backBufferRtv_, swapChainWidth_, swapChainHeight_, srcRect, dstRect)) {
            return IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
        }

        // Render smooth slow-breathing PAUSE / ПАУЗА TopCenter banner strictly over the
        // final presented backbuffer when single-player tactical active pause is engaged.
        const BwDx7PauseBannerState pauseBanner = GetBridgePauseBanner();
        RenderPauseBannerToTarget(backBufferRtv_, swapChainWidth_, swapChainHeight_, pauseBanner);
        RenderAchievementToastToTarget(backBufferRtv_, swapChainWidth_, swapChainHeight_);

#ifdef BW_ENABLE_CAPTURE_AB
        // Render post-HUD corner status dot (red = recording, amber = F9 vanilla preview)
        // and optional F1-hold hotkey help plaque strictly on the final presented backbuffer
        // so they never enter captured PNGs or MP4 frames.
        DrawCaptureStatusDotIfNeeded();
        DrawCaptureHelpOverlayIfNeeded();
#endif

        const UINT syncInterval = GetEffectiveVSync() ? 1u : 0u;
        lastPresentSyncInterval_ = syncInterval;
#ifdef BW_ENABLE_CAPTURE_AB
        const Dx7CaptureConfig capCfg = GetEffectiveCaptureConfig();
        if (captureController_.IsVideoRecording(capCfg)) {
            maxFps = std::clamp(capCfg.videoFps, 15, 120);
        } else {
            maxFps = GetEffectiveGraphicsConfig().maxFps;
        }
#else
        maxFps = GetEffectiveGraphicsConfig().maxFps;
#endif
        lastPresentMaxFps_ = maxFps;

        const HRESULT hr = swapChain_->Present(syncInterval, 0u);
        ++stats_.presentCalls;

        if (hr == DXGI_STATUS_OCCLUDED) {
            return kDD_OK;
        }
        if (FAILED(hr)) {
            CheckDeviceRemoved(hr);
            return IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
        }
    }

    // Pace outside contextMutex_ so background LoadThread operations are never stalled.
    PacePresentFrame(maxFps);
    return kDD_OK;
}

// ---------------------------------------------------------------------------
// Diagnostic / Unit-Test Staging Readback Helpers
// ---------------------------------------------------------------------------

bool D3D11Backend::ReadbackTexture2D(
    ID3D11Texture2D* srcTex,
    uint32_t mipLevel,
    std::vector<uint8_t>& outRgba8,
    uint32_t& outWidth,
    uint32_t& outHeight
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || IsDeviceLost() || !srcTex) return false;

    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);
    if (mipLevel >= srcDesc.MipLevels) return false;
    if (srcDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
        srcDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        return false;
    }

    const uint32_t mw = std::max<uint32_t>(1u, srcDesc.Width >> mipLevel);
    const uint32_t mh = std::max<uint32_t>(1u, srcDesc.Height >> mipLevel);

    D3D11_TEXTURE2D_DESC stagingDesc{};
    stagingDesc.Width = mw;
    stagingDesc.Height = mh;
    stagingDesc.MipLevels = 1u;
    stagingDesc.ArraySize = 1u;
    stagingDesc.Format = srcDesc.Format;
    stagingDesc.SampleDesc.Count = 1u;
    stagingDesc.SampleDesc.Quality = 0u;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0u;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    ID3D11Texture2D* staging = nullptr;
    HRESULT hr = device_->CreateTexture2D(&stagingDesc, nullptr, &staging);
    if (FAILED(hr) || !staging) {
        CheckDeviceRemoved(hr);
        return false;
    }
    ScopedTexture2DRelease stagingGuard(staging);

    context_->CopySubresourceRegion(staging, 0u, 0u, 0u, 0u, srcTex, mipLevel, nullptr);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context_->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        CheckDeviceRemoved(hr);
        return false;
    }
    ScopedContextUnmap unmapGuard(context_, staging, 0u);

    outWidth = mw;
    outHeight = mh;
    const size_t rowBytes = static_cast<size_t>(mw) * 4u;
    outRgba8.resize(rowBytes * mh);
    const auto* srcBytes = static_cast<const uint8_t*>(mapped.pData);
    const bool swapRb = (srcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
    for (uint32_t y = 0; y < mh; ++y) {
        uint8_t* dstRow = outRgba8.data() + static_cast<size_t>(y) * rowBytes;
        const uint8_t* srcRow = srcBytes + static_cast<size_t>(y) * mapped.RowPitch;
        if (!swapRb) {
            std::memcpy(dstRow, srcRow, rowBytes);
        } else {
            for (uint32_t x = 0; x < mw; ++x) {
                const size_t o = static_cast<size_t>(x) * 4u;
                dstRow[o + 0] = srcRow[o + 2];
                dstRow[o + 1] = srcRow[o + 1];
                dstRow[o + 2] = srcRow[o + 0];
                dstRow[o + 3] = srcRow[o + 3];
            }
        }
    }

    return true;
}

bool D3D11Backend::ReadbackSwapChainBackBuffer(
    std::vector<uint8_t>& outRgba8,
    uint32_t& outWidth,
    uint32_t& outHeight
) {
    std::lock_guard<std::recursive_mutex> ctxLock(contextMutex_);
    if (!IsInitialized() || !swapChain_) return false;

    ID3D11Texture2D* backBuf = nullptr;
    const HRESULT hr = swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf));
    if (FAILED(hr) || !backBuf) {
        return false;
    }
    ScopedTexture2DRelease backBufGuard(backBuf);

    return ReadbackTexture2D(backBuf, 0u, outRgba8, outWidth, outHeight);
}

} // namespace bw::dx7
