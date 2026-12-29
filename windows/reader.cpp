// No plugin names, CLSIDs or private protocol. Exercise the Windows Source Reader.
#include <windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <cstdio>
using Microsoft::WRL::ComPtr;
#define CHECK(call)                                                                                \
    do {                                                                                           \
        HRESULT hr = (call);                                                                       \
        if (FAILED(hr)) {                                                                          \
            printf("%s: %08lx line %d\n", #call, hr, __LINE__);                                    \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
static int readFile(const wchar_t *src, const wchar_t *path, int policy) {
    ComPtr<IMFAttributes> attr;
    CHECK(MFCreateAttributes(&attr, 1));
    CHECK(attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
    ComPtr<IMFSourceReader> r;
    CHECK(MFCreateSourceReaderFromURL(src, attr.Get(), &r));
    constexpr DWORD index = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    CHECK(r->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE));
    CHECK(r->SetStreamSelection(index, TRUE));
    ComPtr<IMFMediaType> mt;
    CHECK(MFCreateMediaType(&mt));
    CHECK(mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    CHECK(mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    ComPtr<IMFMediaType> native;
    CHECK(r->GetNativeMediaType(index, 0, &native));
    GUID sub;
    CHECK(native->GetGUID(MF_MT_SUBTYPE, &sub));
    WCHAR sel[48];
    StringFromGUID2(sub, sel, 48);
    ComPtr<IMFPluginControl> pc;
    CHECK(MFGetPluginControl(&pc));
    GUID pref = {};
    HRESULT x = pc->GetPreferredClsid(MF_Plugin_Type_MFT, sel, &pref);
    printf("policy=%d subtype %ls preferred=%08lx hr=%08lx\n", policy, sel, pref.Data1, x);
    MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, sub},
                           outputType = {MFMediaType_Video, MFVideoFormat_NV12};
    IMFActivate **list = nullptr;
    UINT32 n = 0;
    CHECK(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                    (policy == 2 ? MFT_ENUM_FLAG_HARDWARE : MFT_ENUM_FLAG_ALL) |
                        MFT_ENUM_FLAG_SORTANDFILTER,
                    &in, &outputType, &list, &n));
    for (UINT32 k = 0; k < n; k++) {
        wchar_t title[128] = {};
        GUID id = {};
        list[k]->GetString(MFT_FRIENDLY_NAME_Attribute, title, 128, nullptr);
        list[k]->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &id);
        printf("  %u %ls id=%08lx\n", k, title, id.Data1);
        if (policy == 2 && !k)
            CHECK(MFTRegisterLocalByCLSID(id, MFT_CATEGORY_VIDEO_DECODER, title,
                                          MFT_ENUM_FLAG_ASYNCMFT, 1, &in, 1, &outputType));
        list[k]->Release();
    }
    CoTaskMemFree(list);
    if (policy == 2 && !n)
        return 5;
    CHECK(r->SetCurrentMediaType(index, nullptr, mt.Get()));
    ComPtr<IMFSourceReaderEx> ex;
    CHECK(r.As(&ex));
    GUID cat;
    ComPtr<IMFTransform> transform;
    CHECK(ex->GetTransformForStream(index, 0, &cat, &transform));
    ComPtr<IMFAttributes> attrs;
    wchar_t name[256] = {};
    if (SUCCEEDED(transform->GetAttributes(&attrs)))
        attrs->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, nullptr);
    printf("SourceReader decoder: %ls\n", name);
    ComPtr<IMFMediaType> negotiated;
    CHECK(r->GetCurrentMediaType(index, &negotiated));
    UINT32 w, h;
    CHECK(MFGetAttributeSize(negotiated.Get(), MF_MT_FRAME_SIZE, &w, &h));
    FILE *out = _wfopen(path, L"wb");
    if (!out)
        return 2;
    int count = 0;
    LONGLONG last = -1;
    int outOfOrder = 0;
    for (int n = 0; n < 10000; n++) {
        DWORD flags = 0;
        LONGLONG pts = 0;
        ComPtr<IMFSample> s;
        CHECK(r->ReadSample(index, 0, nullptr, &flags, &pts, &s));
        if (flags & MF_SOURCE_READERF_ERROR)
            return 3;
        if (s) {
            ComPtr<IMFMediaBuffer> b;
            CHECK(s->ConvertToContiguousBuffer(&b));
            BYTE *p;
            DWORD len;
            CHECK(b->Lock(&p, nullptr, &len));
            size_t written = fwrite(p, 1, len, out);
            b->Unlock();
            if (len != w * h * 3 / 2 || written != len) {
                printf("unexpected frame size=%lu\n", len);
                return 4;
            }
            if (pts <= last)
                outOfOrder++;
            last = pts;
            count++;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            break;
    }
    fclose(out);
    printf("SourceReader %ux%u frames=%d nonmonotonic=%d last=%lld\n", w, h, count, outOfOrder,
           last);
    return !count || outOfOrder;
}
int wmain(int argc, wchar_t **argv) {
    if (argc < 3)
        return 2;
    setvbuf(stdout, nullptr, _IONBF, 0);
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    CHECK(MFStartup(MF_VERSION));
    int rc = readFile(argv[1], argv[2], argc > 3 ? _wtoi(argv[3]) : 0);
    MFShutdown();
    CoUninitialize();
    return rc;
}
