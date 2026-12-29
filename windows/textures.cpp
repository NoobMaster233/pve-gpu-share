// Use only published Media Foundation and D3D11 interfaces. No vendor CLSID or codec DLL link.
#include <initializer_list>
#include <windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
using Microsoft::WRL::ComPtr;
#define OK(expr)                                                                                   \
    do {                                                                                           \
        HRESULT h_ = (expr);                                                                       \
        if (FAILED(h_)) {                                                                          \
            printf("line %d %s %08lx\n", __LINE__, #expr, h_);                                     \
            throw int(__LINE__);                                                                   \
        }                                                                                          \
    } while (0)
struct Stage {
    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> events;
    bool need = false, done = false;
    void open(bool encode, IMFMediaType *in, IMFMediaType *out, IMFDXGIDeviceManager *manager) {
        MFT_REGISTER_TYPE_INFO a = {MFMediaType_Video}, b = a;
        OK(in->GetGUID(MF_MT_SUBTYPE, &a.guidSubtype));
        OK(out->GetGUID(MF_MT_SUBTYPE, &b.guidSubtype));
        IMFActivate **act = nullptr;
        UINT32 count = 0;
        OK(MFTEnumEx(encode ? MFT_CATEGORY_VIDEO_ENCODER : MFT_CATEGORY_VIDEO_DECODER,
                     MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &a, &b, &act, &count));
        for (UINT32 k = 0; k < count; k++) {
            if (!mft && SUCCEEDED(act[k]->ActivateObject(IID_PPV_ARGS(&mft)))) {
                wchar_t title[256] = {};
                act[k]->GetString(MFT_FRIENDLY_NAME_Attribute, title, 256, nullptr);
                printf("selected %ls\n", title);
            }
            act[k]->Release();
        }
        CoTaskMemFree(act);
        if (!mft)
            throw 5;
        ComPtr<IMFAttributes> attrs;
        OK(mft->GetAttributes(&attrs));
        if (!MFGetAttributeUINT32(attrs.Get(), MF_SA_D3D11_AWARE, 0))
            throw 6;
        OK(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE));
        OK(mft.As(&events));
        OK(mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)manager));
        if (encode) {
            OK(mft->SetOutputType(0, out, 0));
            OK(mft->SetInputType(0, in, 0));
        } else {
            OK(mft->SetInputType(0, in, 0));
            OK(mft->SetOutputType(0, out, 0));
        }
        OK(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
        OK(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    }
    void submit(IMFSample *sample) {
        if (!need)
            throw 7;
        need = false;
        if (sample) {
            OK(mft->ProcessInput(0, sample, 0));
        } else {
            OK(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0));
            OK(mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0));
        }
    }
    ComPtr<IMFSample> next() {
        ULONGLONG deadline = GetTickCount64() + 9000;
        while (!done && !need) {
            ComPtr<IMFMediaEvent> event;
            HRESULT hr = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
            if (hr == MF_E_NO_EVENTS_AVAILABLE) {
                if (GetTickCount64() > deadline)
                    throw 8;
                Sleep(1);
                continue;
            }
            OK(hr);
            OK(event->GetStatus(&hr));
            OK(hr);
            MediaEventType t;
            OK(event->GetType(&t));
            if (t == METransformNeedInput)
                need = true;
            if (t == METransformDrainComplete)
                done = true;
            if (t == METransformHaveOutput) {
                MFT_OUTPUT_DATA_BUFFER buf = {};
                DWORD flags;
                OK(mft->ProcessOutput(0, 1, &buf, &flags));
                ComPtr<IMFSample> s;
                s.Attach(buf.pSample);
                if (buf.pEvents)
                    buf.pEvents->Release();
                return s;
            }
        }
        return {};
    }
    ~Stage() {
        if (mft) {
            ComPtr<IMFShutdown> s;
            if (SUCCEEDED(mft.As(&s)))
                s->Shutdown();
        }
    }
};
static void test(wchar_t *src, wchar_t *dest, bool nv12) {
    ComPtr<ID3D11Device> device;
    ComPtr<IMFDXGIDeviceManager> manager;
    OK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                         D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device,
                         nullptr, nullptr));
    UINT token;
    OK(MFCreateDXGIDeviceManager(&token, &manager));
    OK(manager->ResetDevice(device.Get(), token));
    ComPtr<IMFSourceReader> reader;
    OK(MFCreateSourceReaderFromURL(src, nullptr, &reader));
    const DWORD idx = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    ComPtr<IMFMediaType> source, argb, target;
    OK(reader->GetNativeMediaType(idx, 0, &source));
    OK(reader->SetCurrentMediaType(idx, nullptr, source.Get()));
    GUID codec;
    OK(source->GetGUID(MF_MT_SUBTYPE, &codec));
    UINT32 w, h;
    OK(MFGetAttributeSize(source.Get(), MF_MT_FRAME_SIZE, &w, &h));
    UINT64 rate = MFGetAttributeUINT64(source.Get(), MF_MT_FRAME_RATE, UINT64(24) << 32 | 1);
    OK(MFCreateMediaType(&argb));
    OK(MFCreateMediaType(&target));
    for (auto t : {argb.Get(), target.Get()}) {
        OK(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
        OK(MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h));
        OK(t->SetUINT64(MF_MT_FRAME_RATE, rate));
        OK(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    }
    OK(argb->SetGUID(MF_MT_SUBTYPE, nv12 ? MFVideoFormat_NV12 : MFVideoFormat_ARGB32));
    OK(target->SetGUID(MF_MT_SUBTYPE,
                       codec == MFVideoFormat_HEVC ? MFVideoFormat_H264 : MFVideoFormat_HEVC));
    OK(target->SetUINT32(MF_MT_AVG_BITRATE, 4000000));
    Stage decoder, encoder;
    decoder.open(false, source.Get(), argb.Get(), manager.Get());
    encoder.open(true, argb.Get(), target.Get(), manager.Get());
    FILE *file = _wfopen(dest, L"wb");
    if (!file)
        throw 9;
    int inputs = 0, textures = 0, outputs = 0;
    auto pull = [&] {
        while (!encoder.need && !encoder.done) {
            auto s = encoder.next();
            if (!s)
                continue;
            ComPtr<IMFMediaBuffer> b;
            OK(s->ConvertToContiguousBuffer(&b));
            BYTE *p;
            DWORD len;
            OK(b->Lock(&p, nullptr, &len));
            size_t written = fwrite(p, 1, len, file);
            b->Unlock();
            if (written != len)
                throw 10;
            ++outputs;
        }
    };
    bool end = false;
    while (!decoder.done) {
        auto s = decoder.next();
        if (decoder.need) {
            DWORD flags = 0;
            ComPtr<IMFSample> packet;
            if (!end) {
                OK(reader->ReadSample(idx, 0, nullptr, &flags, nullptr, &packet));
                if (flags & MF_SOURCE_READERF_ERROR)
                    throw 11;
                end = (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
                if (!packet && !end)
                    continue;
            }
            if (packet)
                ++inputs;
            decoder.submit(packet.Get());
            continue;
        }
        if (!s)
            continue;
        ComPtr<IMFMediaBuffer> b;
        OK(s->GetBufferByIndex(0, &b));
        ComPtr<IMFDXGIBuffer> dx;
        OK(b.As(&dx));
        ComPtr<ID3D11Texture2D> tex;
        OK(dx->GetResource(IID_PPV_ARGS(&tex)));
        ComPtr<ID3D11Device> owner;
        tex->GetDevice(&owner);
        D3D11_TEXTURE2D_DESC desc;
        tex->GetDesc(&desc);
        if (owner.Get() != device.Get() || desc.Format != (nv12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_B8G8R8A8_UNORM) ||
            desc.Width != w || desc.Height != h)
            throw 12;
        ++textures;
        pull();
        encoder.submit(s.Get());
    }
    pull();
    encoder.submit(nullptr);
    pull();
    fclose(file);
    printf("%ux%u compressed=%d verified D3D11 textures=%d packets=%d\n", w, h, inputs, textures,
           outputs);
    if (!inputs || inputs != textures || textures != outputs)
        throw 13;
}
int wmain(int n, wchar_t **args) {
    if (n != 3 && (n != 4 || wcscmp(args[3], L"nv12")))
        return 1;
    setvbuf(stdout, nullptr, _IONBF, 0);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    int rc = 0;
    try {
        printf("DXGI format requested=%s\n", n == 4 ? "NV12" : "BGRA");
        test(args[1], args[2], n == 4);
    } catch (int code) {
        printf("failure %d\n", code);
        rc = code;
    }
    MFShutdown();
    CoUninitialize();
    return rc;
}
