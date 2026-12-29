#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <mfapi.h>
#include <mftransform.h>
#include <stdio.h>

int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    if (SUCCEEDED(CreateDXGIFactory(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumAdapters(0, &adapter))) {
        DXGI_ADAPTER_DESC desc = {};
        adapter->GetDesc(&desc);
        printf("DXGI %ls PCI %04x:%04x LUID %08lx:%08lx\n", desc.Description, desc.VendorId,
               desc.DeviceId, desc.AdapterLuid.HighPart, desc.AdapterLuid.LowPart);
        ID3D11Device *d = nullptr;
        HRESULT r = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &d, nullptr, nullptr);
        printf("D3D11CreateDevice %08lx\n", r);
        if (d) {
            ID3D11VideoDevice *v = nullptr;
            r = d->QueryInterface(IID_PPV_ARGS(&v));
            printf("ID3D11VideoDevice %08lx profiles %u\n", r,
                   v ? v->GetVideoDecoderProfileCount() : 0);
            if (v)
                v->Release();
            UINT support = 0;
            r = d->CheckFormatSupport(DXGI_FORMAT_NV12, &support);
            printf("NV12 %08lx mask %08x\n", r, support);
            d->Release();
        }
        ID3D12Device *q = nullptr;
        r = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&q));
        printf("D3D12CreateDevice %08lx\n", r);
        if (q) {
            const GUID vid = {
                0x1f052807, 0x0b46, 0x4acc, {0x8a, 0x89, 0x36, 0x4f, 0x79, 0x37, 0x18, 0xa4}};
            IUnknown *v = nullptr;
            printf("ID3D12VideoDevice %08lx\n", q->QueryInterface(vid, (void **)&v));
            if (v)
                v->Release();
            q->Release();
        }
        adapter->Release();
        factory->Release();
    }
    for (int enc = 0; enc < 2; enc++)
        for (int hevc = 0; hevc < 2; hevc++)
            for (int sort = 0; sort < 2; sort++) {
                MFT_REGISTER_TYPE_INFO fmt = {MFMediaType_Video,
                                              hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
                IMFActivate **list = nullptr;
                UINT32 count = 0;
                HRESULT hr =
                    MFTEnumEx(enc ? MFT_CATEGORY_VIDEO_ENCODER : MFT_CATEGORY_VIDEO_DECODER,
                              MFT_ENUM_FLAG_HARDWARE | (sort ? MFT_ENUM_FLAG_SORTANDFILTER : 0),
                              enc ? nullptr : &fmt, enc ? &fmt : nullptr, &list, &count);
                printf("%s %s HW sorted=%d %08lx count=%u\n", hevc ? "HEVC" : "AVC",
                       enc ? "enc" : "dec", sort, hr, count);
                for (UINT32 i = 0; i < count; i++) {
                    WCHAR name[512] = {};
                    list[i]->GetString(MFT_FRIENDLY_NAME_Attribute, name, 512, nullptr);
                    printf("  %ls\n", name);
                    list[i]->Release();
                }
                CoTaskMemFree(list);
            }
    MFShutdown();
    CoUninitialize();
}
