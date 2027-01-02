#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_bridge.h"
#include "dx7/dx7_d3d11.h"
#include "dx7/dx7_grass.h"
#include "dx7/dx7_shaders.h"
#include "dx7/dx7_state.h"

#include <array>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#ifdef BW_ENABLE_CAPTURE_AB
#include <thread>
#endif
#include <vector>

namespace bw::dx7 {

// Pure camera-height-adaptive EXP2 fog density helper for Mission 3D world draws.
// When enabled and rawDensity > 0, scales rawDensity by lerp(1.0f, 0.60f, smoothstep(45.0f, 145.0f, cameraZ)).
float ComputeAdaptiveFogDensity(float rawDensity, float cameraZ, bool enabled) noexcept;

// Pure 3D-to-screen projection helper matching dx7_shaders.h row-vector convention:
//   clip = float4(x, y, z, 1) * view * proj
// Rejects non-finite inputs, behind-camera (clip.w <= 1e-4f), out-of-frustum depth
// (clip.z < 0 or clip.z > clip.w), and off-viewport coordinates (beyond a small edge margin).
bool ProjectLootMarkerToScreen(
    const float worldPos[3],
    const D3DMATRIX& view,
    const D3DMATRIX& proj,
    const D3DVIEWPORT7& vp,
    float& outX,
    float& outY
) noexcept;

class D3D11Backend;
class Dx7DirectDraw;
class Dx7Surface;

struct RecordedDrawData {
    FfpState state{};
    IDirectDrawSurface7* snapTextures[kMaxTextureStages]{nullptr, nullptr}; // AddRef'd
    DWORD fvf = 0u;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    uint32_t vertexOffset = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexOffset = 0u;
    uint32_t indexCount = 0u;
    uint32_t modelTagHash = 0u;
    bool isSkinnedCharVanillaDraw = false;
    bool isVfxVanillaDraw = false;
    bool isTerrainDraw = false;
    bool isCasterCandidate = false;
    bool isTransformed2D = false;
};

// Lifetime-safe recycle slot for cleared std::vector<RecordedDrawData> buffers.
// Held via std::shared_ptr by both Dx7Direct3DDevice and any in-flight DeferredComReleaseList
// so ~DeferredComReleaseList() can safely return a cleared vector even if a re-entrant
// private-data IUnknown::Release() callback destroyed Dx7Direct3DDevice.
// Strict leaf-lock discipline: mutex_ never nests with deviceMutex_/backendMutex_/contextMutex_,
// never invokes COM Release(), and never allocates or frees heap memory while locked.
struct RecordedDrawsRecyclePool final {
    mutable std::mutex mutex_;
    std::vector<RecordedDrawData> spare_;

    void TakeSpareIfLarger(std::vector<RecordedDrawData>& target) noexcept {
        assert(target.empty());
        if (!target.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (spare_.capacity() > target.capacity()) {
            target.swap(spare_);
        }
    }

    void ReturnSpare(std::vector<RecordedDrawData>& cleared) noexcept {
        assert(cleared.empty());
        if (!cleared.empty() || cleared.capacity() == 0u) {
            return;
        }
        std::vector<RecordedDrawData> displaced;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (cleared.capacity() > spare_.capacity()) {
                spare_.swap(cleared);
                displaced.swap(cleared);
            }
        }
        // displaced (if any) is destroyed here, strictly outside mutex_.
    }

    size_t GetSpareCapacityForTest() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return spare_.capacity();
    }

    const RecordedDrawData* GetSpareDataPtrForTest() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return spare_.data();
    }
};

// Releases COM / Dx7Surface / Dx7VertexBuffer references strictly AFTER deviceMutex_ is
// unlocked and D3D11Backend::ScopedOperation has exited, so external private-data
// IUnknown::Release() callbacks can never deadlock against RestoreAllSurfaces() or deviceMutex_.
// Transfers recorded draw vectors via O(1) noexcept swap with zero heap allocations and zero
// fallback Release() calls under lock, recycling cleared capacity through a lifetime-safe
// shared pool once all COM refs have been released outside locks.
struct DeferredComReleaseList final {
    std::array<IUnknown*, 16> inlineRefs{};
    size_t inlineCount = 0u;
    std::array<std::vector<RecordedDrawData>, 2> recordedDrawBatches{};
    size_t recordedDrawBatchCount = 0u;
    std::shared_ptr<RecordedDrawsRecyclePool> recordedDrawsPool_;

    DeferredComReleaseList() noexcept = default;
    DeferredComReleaseList(const DeferredComReleaseList&) = delete;
    DeferredComReleaseList& operator=(const DeferredComReleaseList&) = delete;

    bool Push(IUnknown* unk) noexcept {
        if (!unk) {
            return true;
        }
        if (inlineCount < inlineRefs.size()) {
            inlineRefs[inlineCount++] = unk;
            return true;
        }
        assert(false && "DeferredComReleaseList inlineRefs capacity exceeded");
        return false;
    }

    void TakeRecordedDraws(
        std::vector<RecordedDrawData>& draws,
        const std::shared_ptr<RecordedDrawsRecyclePool>& pool = nullptr
    ) noexcept {
        if (draws.empty()) {
            if (pool) {
                pool->TakeSpareIfLarger(draws);
            }
            return;
        }
        if (recordedDrawBatchCount < recordedDrawBatches.size()) {
            if (pool && !recordedDrawsPool_) {
                recordedDrawsPool_ = pool;
            }
            recordedDrawBatches[recordedDrawBatchCount++].swap(draws);
            if (pool) {
                pool->TakeSpareIfLarger(draws);
            }
            return;
        }
        assert(false && "DeferredComReleaseList recordedDrawBatches capacity exceeded");
    }

    void ReleaseAll() noexcept {
        for (size_t i = 0u; i < inlineCount; ++i) {
            if (inlineRefs[i]) {
                inlineRefs[i]->Release();
                inlineRefs[i] = nullptr;
            }
        }
        inlineCount = 0u;
        size_t bestBatchIdx = recordedDrawBatchCount;
        size_t bestBatchCap = 0u;
        for (size_t b = 0u; b < recordedDrawBatchCount; ++b) {
            for (RecordedDrawData& draw : recordedDrawBatches[b]) {
                for (uint32_t s = 0u; s < kMaxTextureStages; ++s) {
                    if (draw.snapTextures[s]) {
                        draw.snapTextures[s]->Release();
                        draw.snapTextures[s] = nullptr;
                    }
                }
            }
            recordedDrawBatches[b].clear();
            if (recordedDrawBatches[b].capacity() > bestBatchCap) {
                bestBatchCap = recordedDrawBatches[b].capacity();
                bestBatchIdx = b;
            }
        }
        if (recordedDrawsPool_ && bestBatchIdx < recordedDrawBatchCount && bestBatchCap > 0u) {
            recordedDrawsPool_->ReturnSpare(recordedDrawBatches[bestBatchIdx]);
        }
        for (size_t b = 0u; b < recordedDrawBatchCount; ++b) {
            if (recordedDrawBatches[b].capacity() > 0u) {
                std::vector<RecordedDrawData>{}.swap(recordedDrawBatches[b]);
            }
        }
        recordedDrawBatchCount = 0u;
        recordedDrawsPool_.reset();
    }

    ~DeferredComReleaseList() noexcept {
        ReleaseAll();
    }
};

// Clean-room Direct3D 7 IDirect3DDevice7 implementation executing fixed-function draws,
// StateBlocks, ProcessVerticesLink world-space terrain draws, and DXATextureRender
// Strategy 0 RTT switching directly on D3D11Backend.
class Dx7Direct3DDevice final : public IDirect3DDevice7 {
public:
    static HRESULT Create(
        Dx7DirectDraw* ddraw,
        REFCLSID rclsid,
        Dx7Surface* renderTarget,
        IDirect3DDevice7** outDevice
    );

    static Dx7Direct3DDevice* FromInterface(IDirect3DDevice7* iface) noexcept;
    static int64_t GetLiveDeviceCount() noexcept;

    const FfpState& GetLiveState() const noexcept { return liveState_; }
    Dx7Surface* GetCurrentRenderTargetInternal() const noexcept { return renderTarget_; }
    Dx7Surface* GetMainBackbufferInternal() const noexcept { return mainBackbuffer_; }
    bool IsInScene() const noexcept { return inScene_; }
    uint64_t GetProcessVerticesDrawCount() const noexcept { return processVerticesDraws_; }
    uint64_t GetRecordedFrameCount() const noexcept { return recordedFrames_; }
    uint64_t GetRecordedDrawCount() const noexcept { return recordedDrawCount_; }
    uint64_t GetMidSceneFlushCount() const noexcept { return midSceneFlushes_; }
    size_t GetRecordedArenaCapacity() const noexcept { return recordedArena_.capacity(); }
    size_t GetRecordedDrawsCapacity() const noexcept {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        return recordedDraws_.capacity();
    }
    const RecordedDrawData* GetRecordedDrawsDataPtrForTest() const noexcept {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        return recordedDraws_.data();
    }
    size_t GetRecordedDrawsRecyclePoolCapacity() const noexcept {
        return recordedDrawsRecyclePool_ ? recordedDrawsRecyclePool_->GetSpareCapacityForTest() : 0u;
    }
    const RecordedDrawData* GetRecordedDrawsRecyclePoolDataPtrForTest() const noexcept {
        return recordedDrawsRecyclePool_ ? recordedDrawsRecyclePool_->GetSpareDataPtrForTest() : nullptr;
    }

    static constexpr uint32_t kInvalidRecordedCmdIndex = std::numeric_limits<uint32_t>::max();
    uint32_t GetWorldGeometryEndCmdIndex() const noexcept { return worldGeometryEndCmdIndex_; }
    uint32_t GetWorldEndCmdIndex() const noexcept { return worldEndCmdIndex_; }
    uint32_t GetLastFlushedWorldGeometryEndCmdIndex() const noexcept { return lastFlushedWorldGeometryEndCmdIndex_; }
    uint32_t GetLastFlushedWorldEndCmdIndex() const noexcept { return lastFlushedWorldEndCmdIndex_; }
    uint32_t GetLastFlushedDynamicLightCount() const noexcept { return lastFlushedDynamicLightCount_; }
    bool WasWorldGeometryEndMarkedInScene() const noexcept { return worldGeometryEndSeenInScene_; }
    bool WasWorldEndMarkedInScene() const noexcept { return worldEndSeenInScene_; }
    bool WasWorldEndFlushedInScene() const noexcept { return worldEndFlushedInScene_; }
    bool HasWorldMutatingFlushThisScene() const noexcept { return hasWorldMutatingFlushThisScene_; }
    bool HasCapturedSceneCamera() const noexcept { return sceneCameraPriority_ > 0u; }
    DWORD GetRttOwnerThreadIdForTest() const noexcept {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        return rttOwnerThreadId_;
    }
    void SetDeviceTurnTimeoutMsForTest(uint32_t timeoutMs) noexcept {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        deviceTurnTimeoutMs_ = (timeoutMs > 0u) ? timeoutMs : 1u;
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3DDevice7
    HRESULT STDMETHODCALLTYPE GetCaps(D3DDEVICEDESC7* lpD3DDevDesc) override;
    HRESULT STDMETHODCALLTYPE EnumTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK lpd3dEnumPixelProc, LPVOID lpArg) override;
    HRESULT STDMETHODCALLTYPE BeginScene() override;
    HRESULT STDMETHODCALLTYPE EndScene() override;
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D7** lplpD3D) override;
    HRESULT STDMETHODCALLTYPE SetRenderTarget(IDirectDrawSurface7* lpNewRenderTarget, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetRenderTarget(IDirectDrawSurface7** lplpRenderTarget) override;
    HRESULT STDMETHODCALLTYPE Clear(DWORD dwCount, D3DRECT* lpRects, DWORD dwFlags, DWORD dwColor, float dvZ, DWORD dwStencil) override;
    HRESULT STDMETHODCALLTYPE SetTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) override;
    HRESULT STDMETHODCALLTYPE GetTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) override;
    HRESULT STDMETHODCALLTYPE SetViewport(D3DVIEWPORT7* lpViewport) override;
    HRESULT STDMETHODCALLTYPE MultiplyTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) override;
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT7* lpViewport) override;
    HRESULT STDMETHODCALLTYPE SetMaterial(D3DMATERIAL7* lpMaterial) override;
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL7* lpMaterial) override;
    HRESULT STDMETHODCALLTYPE SetLight(DWORD dwLightIndex, D3DLIGHT7* lpLight) override;
    HRESULT STDMETHODCALLTYPE GetLight(DWORD dwLightIndex, D3DLIGHT7* lpLight) override;
    HRESULT STDMETHODCALLTYPE SetRenderState(DWORD dwRenderStateType, DWORD dwRenderState) override;
    HRESULT STDMETHODCALLTYPE GetRenderState(DWORD dwRenderStateType, LPDWORD lpdwRenderState) override;
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override;
    HRESULT STDMETHODCALLTYPE EndStateBlock(LPDWORD lpdwBlockHandle) override;
    HRESULT STDMETHODCALLTYPE PreLoad(IDirectDrawSurface7* lpddsTexture) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitive(DWORD dptPrimitiveType, DWORD dwVertexTypeDesc, LPVOID lpvVertices, DWORD dwVertexCount, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(DWORD d3dptPrimitiveType, DWORD dwVertexTypeDesc, LPVOID lpvVertices, DWORD dwVertexCount, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE SetClipStatus(D3DCLIPSTATUS* lpD3DClipStatus) override;
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS* lpD3DClipStatus) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitiveStrided(DWORD dptPrimitiveType, DWORD dwVertexTypeDesc, D3DDRAWPRIMITIVESTRIDEDDATA* lpVertexArray, DWORD dwVertexCount, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveStrided(DWORD dptPrimitiveType, DWORD dwVertexTypeDesc, D3DDRAWPRIMITIVESTRIDEDDATA* lpVertexArray, DWORD dwVertexCount, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitiveVB(DWORD d3dptPrimitiveType, IDirect3DVertexBuffer7* lpd3dVertexBuffer, DWORD dwStartVertex, DWORD dwNumVertices, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveVB(DWORD d3dptPrimitiveType, IDirect3DVertexBuffer7* lpd3dVertexBuffer, DWORD dwStartVertex, DWORD dwNumVertices, LPWORD lpwIndices, DWORD dwIndexCount, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE ComputeSphereVisibility(D3DVECTOR* lpCenters, float* lpRadii, DWORD dwNumSpheres, DWORD dwFlags, LPDWORD lpdwReturnValues) override;
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD dwStage, IDirectDrawSurface7** lplpTexture) override;
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD dwStage, IDirectDrawSurface7* lpTexture) override;
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD dwStage, DWORD dwState, LPDWORD lpdwValue) override;
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD dwStage, DWORD dwState, DWORD dwValue) override;
    HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD lpdwPasses) override;
    HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD dwBlockHandle) override;
    HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD dwBlockHandle) override;
    HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD dwBlockHandle) override;
    HRESULT STDMETHODCALLTYPE CreateStateBlock(DWORD d3dsbtype, LPDWORD lpdwBlockHandle) override;
    HRESULT STDMETHODCALLTYPE Load(IDirectDrawSurface7* lpDestTex, LPPOINT lpDestPoint, IDirectDrawSurface7* lpSrcTex, LPRECT lprcSrcRect, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD dwLightIndex, BOOL bEnable) override;
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD dwLightIndex, BOOL* pbEnable) override;
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD dwIndex, float* pPlaneEquation) override;
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD dwIndex, float* pPlaneEquation) override;
    HRESULT STDMETHODCALLTYPE GetInfo(DWORD dwDevInfoID, LPVOID pDevInfoStruct, DWORD dwSize) override;

private:
    enum class RecordedCmdKind : uint8_t {
        Clear = 0,
        Draw = 1,
        WorldGeometryEnd = 2,
    };

    struct RecordedClearData {
        uint32_t rectOffset = 0u;
        uint32_t rectCount = 0u;
        bool clearColor = false;
        bool clearDepth = false;
        bool clearStencil = false;
        uint8_t stencilValue = 0u;
        float colorRgba[4]{};
        float depthValue = 1.0f;
    };

    struct RecordedCommand {
        RecordedCmdKind kind = RecordedCmdKind::Draw;
        uint32_t payloadIndex = 0u;
    };

    struct ReplayContext {
        const CsmFrameData* csmFrame = nullptr;
        bool csmActiveForReplay = false;
        bool isMissionFlush = false;
        bool isWorldFlush = false;
        uint32_t activeDynamicLightCount = 0u;
        TerrainConfig terrainCfg{};
        GraphicsConfig graphicsCfg{};
    };

    struct ReplayMutationFlags {
        bool drewTerrain = false;
        bool drewDynamicLit = false;
        bool drewAdaptiveFog = false;
        bool drewInstancedMeshes = false;
        bool drewSkinnedChars = false;
        bool ranSsao = false;
        bool ranGrass = false;
    };

    Dx7Direct3DDevice(
        Dx7DirectDraw* ddraw,
        REFCLSID rclsid,
        Dx7Surface* renderTarget,
        bool hasZBuffer
    );
    ~Dx7Direct3DDevice();

    bool TryAddRef() noexcept;
    static bool RetainBoundaryDevice(void* userData) noexcept;
    static void ReleaseBoundaryDevice(void* userData) noexcept;
    static void OnBridgeBoundaryEvent(BridgeBoundaryEvent evt, void* userData) noexcept;

    bool CanProceedOnDeviceLocked(DWORD curTid) const noexcept;
    void WaitForDeviceTurnLocked(std::unique_lock<std::mutex>& lock, DWORD curTid);

    bool ShouldRecordCurrentPass(D3D11Backend* backend) const noexcept;
#ifdef BW_ENABLE_CAPTURE_AB
    bool IsLiveVanillaPreviewActive(D3D11Backend* backend) const noexcept;
#endif
    void RefreshCapturedSunFromLiveState(bool clearIfDisabled) noexcept;
    void CaptureMainSceneCamera(const FfpState& drawState, bool isTerrainDraw, bool isCasterCandidate) noexcept;
    uint32_t AppendToRecordedArena(const void* data, uint32_t byteSize, uint32_t alignment);
    void ClearRecordedFrame(DeferredComReleaseList* deferredReleases = nullptr) noexcept;
    void ResetScenePostProcessState() noexcept;
    void ExecuteWorldEndVfx(D3D11Backend* backend, DeferredComReleaseList* deferredReleases = nullptr) noexcept;
    void ExecuteWorldEndFxaa(D3D11Backend* backend) noexcept;
    void ExecuteWorldEndLootOverlay(D3D11Backend* backend) noexcept;
    void ExecuteWorldEndPostPasses(D3D11Backend* backend, DeferredComReleaseList* deferredReleases = nullptr) noexcept;
    void ExecuteRecordedGrassPass(
        D3D11Backend* backend,
        ID3D11RenderTargetView* targetRtv,
        ID3D11DepthStencilView* targetDsv,
        Dx7Surface* colorTargetSurface,
        const ReplayContext& bwReplayCtx,
        size_t cmdEndIndex
    ) noexcept;
    HRESULT ReplayRecordedRange(
        D3D11Backend* backend,
        ID3D11RenderTargetView* targetRtv,
        ID3D11DepthStencilView* targetDsv,
        uint32_t rtW,
        uint32_t rtH,
        Dx7Surface* colorTargetSurface,
        Dx7Surface* depthSurface,
        bool vanillaOverride,
        bool mutateSceneState,
        const ReplayContext* bwReplayCtx,
        ReplayMutationFlags* outMutations = nullptr
    );
    HRESULT FlushRecordedFrame(
        D3D11Backend* backend,
        bool isEndOfScene,
        bool vanillaOverride = false,
        bool isPreWorldRttFlush = false,
        DeferredComReleaseList* deferredReleases = nullptr
    );

    HRESULT SubmitNormalizedDrawToBackend(
        D3D11Backend* backend,
        ID3D11RenderTargetView* rtv,
        ID3D11DepthStencilView* dsv,
        const FfpState& drawState,
        IDirectDrawSurface7* const drawTextures[kMaxTextureStages],
        DWORD fvf,
        D3D11_PRIMITIVE_TOPOLOGY topology,
        const NormalizedFfpVertex* vertices,
        uint32_t vertexCount,
        const uint16_t* indices,
        uint32_t indexCount,
        const CsmTerrainConstants* csmCb,
        float fogDensityOverride = -1.0f,
        uint32_t anisotropyOverride = 0u,
        bool markGpuAuthoritative = true,
        bool allowPbr = false,
        uint32_t modelTagHash = 0u,
        bool isTerrainDraw = false
    );

    HRESULT SubmitRawDraw(
        DeferredComReleaseList& deferredReleases,
        D3D11Backend::ScopedOperation& backendOp,
        const FfpState& drawState,
        IDirectDrawSurface7* const drawTextures[kMaxTextureStages],
        DWORD dptPrimitiveType,
        DWORD fvf,
        const void* rawVertices,
        DWORD vertexCount,
        const uint16_t* indices,
        DWORD indexCount,
        bool fromProcessVerticesLink = false
    );

    HRESULT SubmitVertexBufferDraw(
        DeferredComReleaseList& deferredReleases,
        D3D11Backend::ScopedOperation& backendOp,
        DWORD dptPrimitiveType,
        IDirect3DVertexBuffer7* vertexBuffer,
        DWORD startVertex,
        DWORD numVertices,
        const uint16_t* indices,
        DWORD indexCount
    );

    std::atomic<LONG> refCount_{1};

    // Device-level serialization acquired strictly BEFORE backendMutex_ / contextMutex_.
    // Coordinates cross-thread RTT probes (e.g. LoadThread DXATextureRender self-test) with
    // main-thread RenderFrame so scene/RTT state transitions never interleave or corrupt liveState_.
    mutable std::mutex deviceMutex_;
    std::condition_variable deviceTurnCv_;
    uint32_t deviceTurnTimeoutMs_ = 5000u;
    DWORD sceneOwnerThreadId_ = 0u;
    DWORD rttOwnerThreadId_ = 0u;
    DWORD stateBlockOwnerThreadId_ = 0u;

    Dx7DirectDraw* ddraw_ = nullptr;         // AddRef'd
    Dx7Surface* renderTarget_ = nullptr;     // AddRef'd
    Dx7Surface* mainBackbuffer_ = nullptr;   // AddRef'd stable main-backbuffer identity
    GUID deviceGuid_{};

    bool inScene_ = false;
    bool csmRenderedThisScene_ = false;
    bool missionPassLatched_ = false;
    bool worldPassLatched_ = false;
    bool worldEndFlushedInScene_ = false;
    bool hasFlushedThisScene_ = false;
    bool hasWorldMutatingFlushThisScene_ = false;
#ifdef BW_ENABLE_CAPTURE_AB
    struct PendingVideoJoin {
        std::shared_ptr<D3D11Backend> backend;
        std::thread thread;
    };
    std::array<PendingVideoJoin, 4> pendingVideoJoins_{};
    size_t pendingVideoJoinCount_ = 0u;
#endif
    bool ssaoExecutedThisScene_ = false;
    bool grassExecutedThisScene_ = false;
    bool vfxPreparedThisScene_ = false;
    bool vfxExecutedThisScene_ = false;
    bool fxaaExecutedThisScene_ = false;
    bool hasLastWorldLighting_ = false;
    float lastWorldSunDir_[3]{-0.35f, -0.45f, -0.82f};
    float lastWorldSunDiffuse_[3]{1.0f, 0.96f, 0.88f};
    float lastWorldSunAmbient_[3]{0.36f, 0.40f, 0.46f};
    std::unique_ptr<DynamicLightsConstants> lastWorldDynLightsCb_;
    bool lootOverlayExecutedThisScene_ = false;
    bool pauseOverlayExecutedThisScene_ = false;
    bool worldPassHas3DDrawsInScene_ = false;
    bool hasSceneGeometryProj_ = false;
    uint32_t sceneGeometryProjPriority_ = 0u;
    D3DMATRIX sceneGeometryProj_{};
    D3DVIEWPORT7 sceneGeometryViewport_{};
    FfpState liveState_{};
    StateBlockManager stateBlocks_;

    D3DCLIPSTATUS clipStatus_{};
    float clipPlanes_[6][4]{};

    // Captured main-scene camera & directional sun light (updated only on mainBackbuffer_).
    // capturedCamera* resets per flush for CSM; sceneCamera* persists through WorldEnd
    // (surviving mid-scene flushes and disabled effects) until BeginScene / EndScene.
    uint32_t capturedCameraPriority_ = 0u;
    D3DMATRIX capturedCameraView_{};
    D3DMATRIX capturedCameraProj_{};
    D3DVIEWPORT7 capturedCameraViewport_{};
    uint32_t sceneCameraPriority_ = 0u;
    D3DMATRIX sceneCameraView_{};
    D3DMATRIX sceneCameraProj_{};
    D3DVIEWPORT7 sceneCameraViewport_{};
    bool hasCapturedSun_ = false;
    D3DVECTOR capturedSunDir_{0.0f, -1.0f, 0.0f};

    // Reusable per-frame linear byte arena and command queues (zero heap churn after warmup).
    std::vector<uint8_t> recordedArena_;
    std::vector<RecordedCommand> recordedCommands_;
    std::vector<RecordedClearData> recordedClears_;
    std::vector<RecordedDrawData> recordedDraws_;
    std::shared_ptr<RecordedDrawsRecyclePool> recordedDrawsRecyclePool_;

    // Reusable per-draw scratch buffers (render thread only).
    std::vector<NormalizedFfpVertex> normVertScratch_;
    std::vector<NormalizedFfpVertex> fanVertScratch_;
    std::vector<uint16_t> fanIndexScratch_;
    std::vector<uint8_t> vbSnapScratch_;
    std::vector<RECT> clearRectScratch_;
    std::vector<ProjectedLootMarker> projectedLootScratch_;
    std::vector<BwDx7PauseSegment> submittedPauseSegmentsScratch_;
    std::vector<BwDx7PauseMarker> submittedPauseMarkersScratch_;
    std::vector<ProjectedPauseSegment> projectedPauseSegmentsScratch_;
    std::vector<ProjectedPauseMarker> projectedPauseMarkersScratch_;
    std::vector<GrassTerrainDrawInput> grassDrawsScratch_;
    std::vector<BwDx7GrassBender> grassBendersScratch_;
    std::vector<uint8_t> rotorDiscSkipFlags_;
    std::vector<RotorShadowDisc> extractedRotors_;
    std::vector<BwDx7DynamicLight> vfxDynLightsScratch_;

    uint64_t processVerticesDraws_ = 0;
    uint64_t recordedFrames_ = 0;
    uint64_t recordedDrawCount_ = 0;
    uint64_t midSceneFlushes_ = 0;

    // Stage 4 render-pass boundary markers within recordedCommands_ (for S4-02 / S4-03).
    uint32_t worldGeometryEndCmdIndex_ = kInvalidRecordedCmdIndex;
    uint32_t worldEndCmdIndex_ = kInvalidRecordedCmdIndex;
    uint32_t lastFlushedWorldGeometryEndCmdIndex_ = kInvalidRecordedCmdIndex;
    uint32_t lastFlushedWorldEndCmdIndex_ = kInvalidRecordedCmdIndex;
    uint32_t lastFlushedDynamicLightCount_ = 0u;
    bool worldGeometryEndSeenInScene_ = false;
    bool worldEndSeenInScene_ = false;
};

} // namespace bw::dx7
