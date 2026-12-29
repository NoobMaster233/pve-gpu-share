#include "common.h"
#include <setupapi.h>
#include <cwchar>
static HMODULE instance;
std::atomic<long> live(0);
BOOL WINAPI DllMain(HMODULE module, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH)
        instance = module;
    return TRUE;
}

HRESULT attributes(Mode mode, IMFAttributes *a) {
    static const GUID adapter = {
        0x5b45201d, 0xf2f2, 0x4f3b, {0x85, 0xbb, 0x30, 0xff, 0x1f, 0x95, 0x35, 0x99}};
    HDEVINFO info =
        SetupDiGetClassDevs(&adapter, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE)
        return E_FAIL;
    HRESULT hr = MF_E_NOT_FOUND;
    SP_DEVICE_INTERFACE_DATA entry = {};
    entry.cbSize = sizeof entry;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(info, nullptr, &adapter, i, &entry); i++) {
        alignas(void *) BYTE buf[4096];
        auto d = (SP_DEVICE_INTERFACE_DETAIL_DATA *)buf;
        d->cbSize = sizeof *d;
        if (!SetupDiGetDeviceInterfaceDetail(info, &entry, d, sizeof buf, nullptr, nullptr))
            continue;
        if (!wcsstr(d->DevicePath, L"ven_1af4&dev_1050") &&
            !wcsstr(d->DevicePath, L"VEN_1AF4&DEV_1050"))
            continue;
        hr = a->SetString(MFT_ENUM_HARDWARE_URL_Attribute, d->DevicePath);
        break;
    }
    SetupDiDestroyDeviceInfoList(info);
    HR(hr);
    HR(a->SetUINT32(MF_TRANSFORM_ASYNC, TRUE));
    HR(a->SetUINT32(MF_SA_D3D11_AWARE, TRUE));
    HR(a->SetUINT32(MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, TRUE));
    HR(a->SetString(MFT_FRIENDLY_NAME_Attribute, mode.name()));
    return a->SetGUID(MFT_TRANSFORM_CLSID_Attribute, mode.clsid());
}
class Factory final : public IClassFactory {
    std::atomic<ULONG> refs{1};
    Mode mode;

  public:
    Factory(Mode m) : mode(m) { ++live; }
    ~Factory() { --live; }
    METHOD QueryInterface(REFIID iid, void **pp) override {
        if (!pp)
            return E_POINTER;
        *pp = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory)
            return E_NOINTERFACE;
        *pp = static_cast<IClassFactory *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs;
        if (!r)
            delete this;
        return r;
    }
    METHOD CreateInstance(IUnknown *outer, REFIID iid, void **p) override {
        if (outer)
            return CLASS_E_NOAGGREGATION;
        try {
            return makeTransform(mode, iid, p);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }
    METHOD LockServer(BOOL lock) override {
        if (lock)
            ++live;
        else
            --live;
        return S_OK;
    }
};
#define EXPORT extern "C" __declspec(dllexport) HRESULT WINAPI
EXPORT DllCanUnloadNow() { return live ? S_FALSE : S_OK; }
EXPORT DllGetClassObject(REFCLSID id, REFIID iid, void **p) {
    for (unsigned i = 0; i < 4; i++)
        if (Mode{i}.clsid() == id) {
            auto f = new (std::nothrow) Factory(Mode{i});
            if (!f)
                return E_OUTOFMEMORY;
            HRESULT r = f->QueryInterface(iid, p);
            f->Release();
            return r;
        }
    return CLASS_E_CLASSNOTAVAILABLE;
}
static HRESULT registration(Mode m, bool add) {
    wchar_t g[48], path[MAX_PATH] = {};
    if (!StringFromGUID2(m.clsid(), g, 48) || !GetModuleFileName(instance, path, MAX_PATH))
        return E_FAIL;
    std::wstring base = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + g;
    std::wstring sub = base + L"\\InprocServer32";
    wchar_t current[MAX_PATH] = {};
    DWORD cb = sizeof current;
    auto check =
        RegGetValue(HKEY_LOCAL_MACHINE, sub.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, current, &cb);
    if (check == ERROR_SUCCESS && _wcsicmp(current, path))
        return E_ACCESSDENIED;
    if (check != ERROR_SUCCESS && check != ERROR_FILE_NOT_FOUND && check != ERROR_PATH_NOT_FOUND)
        return HRESULT_FROM_WIN32(check);
    if (!add) {
        if (check != ERROR_SUCCESS)
            return S_OK;
        HRESULT r = MFTUnregister(m.clsid());
        if (FAILED(r) && r != MF_E_NOT_FOUND)
            return r;
        return HRESULT_FROM_WIN32(RegDeleteTree(HKEY_LOCAL_MACHINE, base.c_str()));
    }
    ComPtr<IMFAttributes> a;
    HR(MFCreateAttributes(&a, 6));
    HR(attributes(m, a.Get()));
    HKEY key;
    HR(HRESULT_FROM_WIN32(RegCreateKeyEx(HKEY_LOCAL_MACHINE, sub.c_str(), 0, nullptr, 0, KEY_WRITE,
                                         nullptr, &key, nullptr)));
    LONG r =
        RegSetValueEx(key, nullptr, 0, REG_SZ, (BYTE *)path, (wcslen(path) + 1) * sizeof(wchar_t));
    if (!r)
        r = RegSetValueEx(key, L"ThreadingModel", 0, REG_SZ, (const BYTE *)L"Both", sizeof L"Both");
    RegCloseKey(key);
    HR(HRESULT_FROM_WIN32(r));
    MFT_REGISTER_TYPE_INFO raw[] = {{MFMediaType_Video, MFVideoFormat_NV12},
                                    {MFMediaType_Video, MFVideoFormat_ARGB32}};
    MFT_REGISTER_TYPE_INFO codec = {MFMediaType_Video, m.sub(!m.encoder())};
    return MFTRegister(m.clsid(), m.category(), const_cast<wchar_t *>(m.name()),
                       MFT_ENUM_FLAG_HARDWARE, m.encoder() ? 2 : 1, m.encoder() ? raw : &codec,
                       m.encoder() ? 1 : 2, m.encoder() ? &codec : raw, a.Get());
}
static HRESULT install(bool add) {
    HR(MFStartup(MF_VERSION));
    HRESULT r = S_OK;
    for (unsigned i = 0; i < 4; i++) {
        HRESULT v = registration(Mode{i}, add);
        if (FAILED(v)) {
            r = v;
            if (add) {
                for (unsigned n = 0; n <= i; n++)
                    registration(Mode{n}, false);
                break;
            }
        }
    }
    MFShutdown();
    return r;
}
EXPORT DllRegisterServer() {
    try {
        return install(true);
    } catch (...) {
        return E_FAIL;
    }
}
EXPORT DllUnregisterServer() {
    try {
        return install(false);
    } catch (...) {
        return E_FAIL;
    }
}
