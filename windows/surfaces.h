#pragma once
#include "common.h"
#include <d3d11.h>

// The upstream driver requires BGRA. Enable NV12 only in a test process
// using the matching x64 driver build. Memory buffers are independent.
static bool nv12TextureEnabled() {
#ifdef _WIN64
    wchar_t value[2]{};
    return GetEnvironmentVariableW(L"D3D10UMD_YTTRIUM_NV12", value, 2) == 1 &&
           value[0] == L'1';
#else
    return false;
#endif
}
class Surfaces {
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11Device> device;
    HANDLE handle = nullptr;

  public:
    ~Surfaces() { clear(); }
    bool enabled() const { return device.Get() != nullptr; }
    void clear() {
        if (handle && manager)
            manager->CloseDeviceHandle(handle);
        handle = nullptr;
        device.Reset();
        manager.Reset();
    }
    HRESULT attach(IUnknown *obj) {
        clear();
        if (!obj)
            return S_OK;
        HR(obj->QueryInterface(IID_PPV_ARGS(&manager)));
        HR(manager->OpenDeviceHandle(&handle));
        HRESULT hr = manager->GetVideoService(handle, IID_PPV_ARGS(&device));
        if (FAILED(hr)) {
            hr = manager->LockDevice(handle, IID_PPV_ARGS(&device), TRUE);
            if (SUCCEEDED(hr))
                manager->UnlockDevice(handle, FALSE);
        }
        if (FAILED(hr)) {
            clear();
            return MF_E_UNSUPPORTED_D3D_TYPE;
        }
        return S_OK;
    }
    HRESULT read(IMFMediaBuffer *b, const Format &f, Bytes &bytes) {
        if (!enabled())
            return E_UNEXPECTED;
        HR(manager->TestDevice(handle));
        ComPtr<IMFDXGIBuffer> dx;
        HR(b->QueryInterface(IID_PPV_ARGS(&dx)));
        ComPtr<ID3D11Texture2D> tex;
        HR(dx->GetResource(IID_PPV_ARGS(&tex)));
        UINT sub;
        HR(dx->GetSubresourceIndex(&sub));
        D3D11_TEXTURE2D_DESC desc;
        tex->GetDesc(&desc);
        ComPtr<ID3D11Device> owner;
        tex->GetDevice(&owner);
        const bool rgb = (f.profile & BGRA_FLAG) != 0;
        if (!rgb && (desc.ArraySize != 1 || !nv12TextureEnabled()))
            return MF_E_UNSUPPORTED_D3D_TYPE;
        if (owner.Get() != device.Get() || desc.Width != f.w || desc.Height != f.h ||
            desc.Format != (rgb ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_NV12) || desc.SampleDesc.Count != 1 ||
            desc.MipLevels != 1 || sub >= desc.ArraySize)
            return MF_E_UNSUPPORTED_D3D_TYPE;
        ComPtr<IMF2DBuffer> two;
        HR(b->QueryInterface(IID_PPV_ARGS(&two)));
        bytes.resize(rgb ? f.w * f.h * 4 : f.w * f.h * 3 / 2);
        return two->ContiguousCopyTo(bytes.data(), (DWORD)bytes.size());
    }
    HRESULT make(const Format &f, Frame &frame, IMFMediaBuffer **out) {
        if (!enabled())
            return E_UNEXPECTED;
        HR(manager->TestDevice(handle));
        const bool rgb = (f.profile & BGRA_FLAG) != 0;
        if (!rgb && !nv12TextureEnabled())
            return MF_E_UNSUPPORTED_D3D_TYPE;
        D3D11_TEXTURE2D_DESC desc = {f.w,
                                     f.h,
                                     1,
                                     1,
                                     rgb ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_NV12,
                                     {1, 0},
                                     D3D11_USAGE_DEFAULT,
                                     D3D11_BIND_SHADER_RESOURCE,
                                     0,
                                     0};
        D3D11_SUBRESOURCE_DATA init = {frame.data.data(), rgb ? 4 * f.w : f.w, (UINT)frame.data.size()};
        ComPtr<ID3D11Texture2D> t;
        HR(device->CreateTexture2D(&desc, &init, &t));
        return MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), t.Get(), 0, FALSE, out);
    }
};
