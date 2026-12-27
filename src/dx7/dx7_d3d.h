#pragma once

#include "dx7/dx7_abi.h"

namespace bw::dx7 {

class Dx7DirectDraw;
class Dx7Surface;

// Populates the canonical D3DDEVICEDESC7 descriptor for IID_IDirect3DTnLHalDevice
// (shared by IDirect3D7::EnumDevices and IDirect3DDevice7::GetCaps).
void FillTnLHalDeviceDesc(D3DDEVICEDESC7& desc) noexcept;

// Clean-room IDirect3D7 implementation owned by Dx7DirectDraw with shared COM identity
// and reference counting.
class Dx7Direct3D final : public IDirect3D7 {
public:
    using DeviceFactoryFn = HRESULT (*)(
        Dx7DirectDraw* ddraw,
        Dx7Direct3D* d3d,
        REFCLSID rclsid,
        Dx7Surface* renderTarget,
        IDirect3DDevice7** outDevice
    );

    explicit Dx7Direct3D(Dx7DirectDraw* owner) noexcept;
    ~Dx7Direct3D() = default;

    Dx7Direct3D(const Dx7Direct3D&) = delete;
    Dx7Direct3D& operator=(const Dx7Direct3D&) = delete;

    Dx7DirectDraw* GetOwner() const noexcept { return owner_; }

    // Extension seam for Slice 2 Task s2-6 (Dx7Direct3DDevice) without circular link coupling.
    static void SetDeviceFactory(DeviceFactoryFn factory) noexcept;

    // IUnknown (delegates to owning Dx7DirectDraw for shared COM identity)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirect3D7
    HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK7 lpEnumDevicesCallback, LPVOID lpUserArg) override;
    HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID rclsid, IDirectDrawSurface7* lpDDS, IDirect3DDevice7** lplpD3DDevice) override;
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(D3DVERTEXBUFFERDESC* lpVBDesc, IDirect3DVertexBuffer7** lplpD3DVertexBuffer, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID riidDevice, LPD3DENUMPIXELFORMATSCALLBACK lpEnumCallback, LPVOID lpContext) override;
    HRESULT STDMETHODCALLTYPE EvictManagedTextures() override;

private:
    Dx7DirectDraw* owner_;
};

} // namespace bw::dx7
