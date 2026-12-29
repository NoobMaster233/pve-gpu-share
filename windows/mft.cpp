#include "surfaces.h"
#include <algorithm>
#define GUARD                                                                                      \
    std::unique_lock<std::mutex> hold(mu);                                                         \
    if (dead)                                                                                      \
    return MF_E_SHUTDOWN
#define STREAM                                                                                     \
    if (id != 0)                                                                                   \
    return MF_E_INVALIDSTREAMNUMBER
static HRESULT cloneType(IMFMediaType *src, IMFMediaType **dst) {
    if (!dst)
        return E_POINTER;
    *dst = nullptr;
    if (!src)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    ComPtr<IMFMediaType> t;
    HR(MFCreateMediaType(&t));
    HR(src->CopyAllItems(t.Get()));
    *dst = t.Detach();
    return S_OK;
}

class Transform final : public IMFTransform, public IMFMediaEventGenerator, public IMFShutdown {
    std::atomic<ULONG> refs{1};
    Mode mode;
    ComPtr<IMFMediaType> in, out;
    ComPtr<IMFAttributes> global, ia, oa;
    ComPtr<IMFMediaEventQueue> events;
    std::mutex mu;
    std::condition_variable wake;
    bool dead = false, started = false, draining = false, requested = false, busy = false;
    bool firstOutput = true;
    unsigned long long epoch = 0;
    std::thread worker;
    std::deque<Frame> pending, ready;
    Channel link;
    Surfaces surfaces;
    HRESULT failure = S_OK;
    UINT32 rawSize() const {
        return (fmt.profile & BGRA_FLAG) ? fmt.w * fmt.h * 4 : fmt.w * fmt.h * 3 / 2;
    }
    Format fmt{};
    Bytes extra, sequence;
    int64_t next = 0;
    HRESULT signal(MediaEventType what, HRESULT status = S_OK, UINT64 marker = 0) {
        ComPtr<IMFMediaEvent> ev;
        HR(MFCreateMediaEvent(what, GUID_NULL, status, nullptr, &ev));
        if (what == METransformNeedInput)
            HR(ev->SetUINT32(MF_EVENT_MFT_INPUT_STREAM_ID, 0));
        if (what == METransformMarker)
            HR(ev->SetUINT64(MF_EVENT_MFT_CONTEXT, marker));
        return events->QueueEvent(ev.Get());
    }
    HRESULT ask() {
        if (started && !requested && !draining && !busy && pending.empty() && ready.size() < 3) {
            HR(signal(METransformNeedInput));
            requested = true;
        }
        return S_OK;
    }
    void run() {
        // Only the worker owns the channel while busy. Flush invalidates the current epoch.
        std::unique_lock<std::mutex> lock(mu);
        for (;;) {
            wake.wait(lock, [&] { return dead || !pending.empty(); });
            if (dead)
                break;
            auto job = std::move(pending.front());
            pending.pop_front();
            if (job.header.op == 0) {
                signal(METransformMarker, S_OK, job.header.pts);
                ask();
                continue;
            }
            busy = true;
            auto generation = epoch;
            lock.unlock();
            std::deque<Frame> results;
            HRESULT status = E_FAIL;
            try {
                status = link.process(job, results);
            } catch (...) {
                status = E_OUTOFMEMORY;
            }
            lock.lock();
            busy = false;
            wake.notify_all();
            if (dead || generation != epoch)
                continue;
            if (FAILED(status)) {
                started = false;
                requested = false;
                link.close();
                failure = status;
                if (job.header.op == FINISH) {
                    draining = false;
                    signal(METransformDrainComplete, status);
                } else
                    signal(METransformHaveOutput);
                continue;
            }
            for (auto &f : results) {
                if (!mode.encoder() && f.data.size() != rawSize()) {
                    started = false;
                    signal(MEError, E_FAIL);
                    break;
                }
                try {
                    ready.push_back(std::move(f));
                } catch (...) {
                    started = false;
                    signal(MEError, E_OUTOFMEMORY);
                    break;
                }
                signal(METransformHaveOutput);
            }
            if (job.header.op == FINISH) {
                started = false;
                draining = false;
                link.close();
                signal(METransformDrainComplete);
            } else
                ask();
        }
    }
    HRESULT startLink() {
        if (link.open())
            return S_OK;
        firstOutput = true;
        HRESULT hr = link.setup(fmt, extra, sequence);
        if (FAILED(hr)) {
            link.close();
            return hr;
        }
        if (mode.encoder() && !sequence.empty())
            HR(out->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, sequence.data(), (UINT32)sequence.size()));
        return S_OK;
    }
    HRESULT describe(bool input, DWORD index, IMFMediaType **type) {
        if (!type)
            return E_POINTER;
        *type = nullptr;
        bool raw = input == mode.encoder();
        const bool packedOnly = surfaces.enabled() && !nv12TextureEnabled();
        if (index && (!raw || packedOnly || index > 1))
            return MF_E_NO_MORE_TYPES;
        ComPtr<IMFMediaType> t;
        HR(MFCreateMediaType(&t));
        GUID sub = (raw && (index || packedOnly)) ? MFVideoFormat_ARGB32 : mode.sub(input);
        HR(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
        HR(t->SetGUID(MF_MT_SUBTYPE, sub));
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        auto other = input ? out.Get() : in.Get();
        if (other) {
            UINT64 size, rate;
            if (SUCCEEDED(other->GetUINT64(MF_MT_FRAME_SIZE, &size))) {
                t->SetUINT64(MF_MT_FRAME_SIZE, size);
                if (raw) {
                    unsigned w = size >> 32, h = (UINT32)size;
                    bool argb = sub == MFVideoFormat_ARGB32;
                    t->SetUINT32(MF_MT_DEFAULT_STRIDE, argb ? 4 * w : w);
                    t->SetUINT32(MF_MT_SAMPLE_SIZE, argb ? w * h * 4 : w * h * 3 / 2);
                    t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, 1);
                    t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
                }
            }
            if (SUCCEEDED(other->GetUINT64(MF_MT_FRAME_RATE, &rate)))
                t->SetUINT64(MF_MT_FRAME_RATE, rate);
        }
        *type = t.Detach();
        return S_OK;
    }
    HRESULT setType(bool input, IMFMediaType *t, DWORD flags) {
        if (flags & ~MFT_SET_TYPE_TEST_ONLY)
            return E_INVALIDARG;
        if (busy || !ready.empty() || !pending.empty() || draining)
            return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING;
        auto &cur = input ? in : out;
        auto &other = input ? out : in;
        UINT32 w = 0, h = 0;
        GUID major, sub;
        if (t) {
            if (FAILED(t->GetGUID(MF_MT_MAJOR_TYPE, &major)) || major != MFMediaType_Video ||
                FAILED(t->GetGUID(MF_MT_SUBTYPE, &sub)))
                return MF_E_INVALIDMEDIATYPE;
            if (input == mode.encoder()) {
                if (surfaces.enabled() && !nv12TextureEnabled() && sub != MFVideoFormat_ARGB32)
                    return MF_E_UNSUPPORTED_D3D_TYPE;
                if (sub != MFVideoFormat_NV12 && sub != MFVideoFormat_ARGB32)
                    return MF_E_INVALIDMEDIATYPE;
            } else if (sub != mode.sub(input))
                return MF_E_INVALIDMEDIATYPE;
            if (FAILED(MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h))) {
                if (!other)
                    return MF_E_TRANSFORM_TYPE_NOT_SET;
                HR(MFGetAttributeSize(other.Get(), MF_MT_FRAME_SIZE, &w, &h));
            }
            UINT32 num = 0, den = 0;
            if (SUCCEEDED(MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &num, &den)) &&
                (num > 1000000 || den > 100000 || num > 240 * den))
                return MF_E_INVALIDMEDIATYPE;
            UINT32 sz = 0;
            if (SUCCEEDED(t->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &sz)) && sz > 1048576)
                return MF_E_INVALIDMEDIATYPE;
            if (w < 32 || h < 32 || w > 4096 || h > 2304 || ((w | h) & 1))
                return MF_E_INVALIDMEDIATYPE;
            if (sub == MFVideoFormat_NV12 && MFGetAttributeUINT32(t, MF_MT_DEFAULT_STRIDE, w) != w)
                return MF_E_INVALIDMEDIATYPE;
            if (sub == MFVideoFormat_ARGB32 &&
                (w * h * 4 > LIMIT ||
                 MFGetAttributeUINT32(t, MF_MT_DEFAULT_STRIDE, 4 * w) != 4 * w))
                return MF_E_INVALIDMEDIATYPE;
            UINT32 ow, oh;
            if (other && SUCCEEDED(MFGetAttributeSize(other.Get(), MF_MT_FRAME_SIZE, &ow, &oh)) &&
                (w != ow || h != oh))
                return MF_E_INVALIDMEDIATYPE;
        }
        if (flags & MFT_SET_TYPE_TEST_ONLY)
            return S_OK;
        link.close();
        sequence.clear();
        extra.clear();
        cur.Reset();
        if (!t) {
            started = false;
            requested = false;
            return S_OK;
        }
        HR(cloneType(t, &cur));
        MFSetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, w, h);
        if (!other)
            return S_OK;
        UINT32 rate = 0, scale = 0;
        if (FAILED(MFGetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, &rate, &scale)))
            MFGetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, &rate, &scale);
        if (!rate || !scale) {
            rate = 30;
            scale = 1;
        }
        if (rate > 1000000 || scale > 100000 || rate > 240 * scale)
            return MF_E_INVALIDMEDIATYPE;
        fmt = {mode.encoder(),
               mode.hevc(),
               w,
               h,
               rate,
               scale,
               MFGetAttributeUINT32(out.Get(), MF_MT_AVG_BITRATE, 4000000),
               60,
               MFGetAttributeUINT32(out.Get(), MF_MT_MPEG2_PROFILE, 0)};
        GUID raw = {};
        HR((mode.encoder() ? in : out)->GetGUID(MF_MT_SUBTYPE, &raw));
        fmt.profile &= 65535;
        if (raw == MFVideoFormat_ARGB32)
            fmt.profile |= BGRA_FLAG;
        if (!mode.encoder()) {
            for (auto attr : {MF_MT_MINIMUM_DISPLAY_APERTURE, MF_MT_GEOMETRIC_APERTURE,
                              MF_MT_PAN_SCAN_APERTURE}) {
                MFVideoArea area = {};
                UINT32 length = 0;
                if (SUCCEEDED(in->GetBlob(attr, (BYTE *)&area, sizeof area, &length)) &&
                    length == sizeof area)
                    out->SetBlob(attr, (BYTE *)&area, length);
            }
            UINT32 sz = 0;
            if (SUCCEEDED(in->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &sz)) && sz) {
                if (sz > 1048576)
                    return MF_E_INVALIDMEDIATYPE;
                extra.resize(sz);
                HR(in->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, extra.data(), sz, nullptr));
            }
        }
        auto result = startLink();
        if (FAILED(result))
            cur.Reset();
        return result;
    }

  public:
    Transform(Mode m) : mode(m) { ++live; }
    ~Transform() {
        Shutdown();
        if (worker.joinable())
            worker.join();
        --live;
    }
    HRESULT init() {
        HR(MFCreateAttributes(&global, 10));
        HR(attributes(mode, global.Get()));
        HR(MFCreateAttributes(&ia, 4));
        HR(MFCreateAttributes(&oa, 4));
        return MFCreateEventQueue(&events);
    }
    METHOD QueryInterface(REFIID iid, void **pp) override {
        if (!pp)
            return E_POINTER;
        *pp = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(IMFTransform))
            *pp = static_cast<IMFTransform *>(this);
        else if (iid == __uuidof(IMFMediaEventGenerator))
            *pp = static_cast<IMFMediaEventGenerator *>(this);
        else if (iid == __uuidof(IMFShutdown))
            *pp = static_cast<IMFShutdown *>(this);
        else
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs;
        if (!n)
            delete this;
        return n;
    }
    METHOD Shutdown() override {
        {
            std::lock_guard<std::mutex> g(mu);
            if (dead)
                return S_OK;
            dead = true;
            pending.clear();
            ready.clear();
            wake.notify_all();
        }
        if (events)
            events->Shutdown();
        return S_OK;
    }
    METHOD GetShutdownStatus(MFSHUTDOWN_STATUS *s) override {
        if (!s)
            return E_POINTER;
        std::lock_guard<std::mutex> g(mu);
        if (!dead)
            return MF_E_INVALIDREQUEST;
        *s = busy ? MFSHUTDOWN_INITIATED : MFSHUTDOWN_COMPLETED;
        return S_OK;
    }
    METHOD GetEvent(DWORD f, IMFMediaEvent **e) override { return events->GetEvent(f, e); }
    METHOD BeginGetEvent(IMFAsyncCallback *cb, IUnknown *s) override {
        return events->BeginGetEvent(cb, s);
    }
    METHOD EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override {
        return events->EndGetEvent(r, e);
    }
    METHOD QueueEvent(MediaEventType t, REFGUID g, HRESULT h, const PROPVARIANT *v) override {
        return events->QueueEventParamVar(t, g, h, v);
    }
    METHOD GetStreamLimits(DWORD *a, DWORD *b, DWORD *c, DWORD *d) override {
        if (!a || !b || !c || !d)
            return E_POINTER;
        *a = *b = *c = *d = 1;
        return S_OK;
    }
    METHOD GetStreamCount(DWORD *i, DWORD *o) override {
        if (!i || !o)
            return E_POINTER;
        *i = *o = 1;
        return S_OK;
    }
    METHOD GetStreamIDs(DWORD, DWORD *, DWORD, DWORD *) override { return E_NOTIMPL; }
    METHOD GetInputStreamInfo(DWORD id, MFT_INPUT_STREAM_INFO *s) override {
        STREAM;
        GUARD;
        if (!s)
            return E_POINTER;
        *s = {};
        s->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES | MFT_INPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                     MFT_INPUT_STREAM_DOES_NOT_ADDREF;
        if (mode.encoder()) {
            s->cbSize = rawSize();
            s->dwFlags |= MFT_INPUT_STREAM_FIXED_SAMPLE_SIZE;
        }
        return S_OK;
    }
    METHOD GetOutputStreamInfo(DWORD id, MFT_OUTPUT_STREAM_INFO *s) override {
        STREAM;
        GUARD;
        if (!s)
            return E_POINTER;
        *s = {};
        s->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                     MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
        if (!mode.encoder()) {
            s->cbSize = rawSize();
            s->dwFlags |= MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE;
        }
        return S_OK;
    }
    METHOD GetAttributes(IMFAttributes **a) override { return a ? global.CopyTo(a) : E_POINTER; }
    METHOD GetInputStreamAttributes(DWORD id, IMFAttributes **a) override {
        STREAM;
        return a ? ia.CopyTo(a) : E_POINTER;
    }
    METHOD GetOutputStreamAttributes(DWORD id, IMFAttributes **a) override {
        STREAM;
        return a ? oa.CopyTo(a) : E_POINTER;
    }
    METHOD DeleteInputStream(DWORD) override { return E_NOTIMPL; }
    METHOD AddInputStreams(DWORD, DWORD *) override { return E_NOTIMPL; }
    METHOD GetInputAvailableType(DWORD id, DWORD i, IMFMediaType **t) override {
        STREAM;
        GUARD;
        return describe(true, i, t);
    }
    METHOD GetOutputAvailableType(DWORD id, DWORD i, IMFMediaType **t) override {
        STREAM;
        GUARD;
        return describe(false, i, t);
    }
    METHOD SetInputType(DWORD id, IMFMediaType *t, DWORD f) override try {
        STREAM;
        GUARD;
        return setType(true, t, f);
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    METHOD SetOutputType(DWORD id, IMFMediaType *t, DWORD f) override try {
        STREAM;
        GUARD;
        return setType(false, t, f);
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    METHOD GetInputCurrentType(DWORD id, IMFMediaType **t) override {
        STREAM;
        GUARD;
        return cloneType(in.Get(), t);
    }
    METHOD GetOutputCurrentType(DWORD id, IMFMediaType **t) override {
        STREAM;
        GUARD;
        return cloneType(out.Get(), t);
    }
    METHOD GetInputStatus(DWORD id, DWORD *f) override {
        STREAM;
        GUARD;
        if (!f)
            return E_POINTER;
        *f = requested ? MFT_INPUT_STATUS_ACCEPT_DATA : 0;
        return S_OK;
    }
    METHOD GetOutputStatus(DWORD *f) override {
        GUARD;
        if (!f)
            return E_POINTER;
        *f = ready.empty() ? 0 : MFT_OUTPUT_STATUS_SAMPLE_READY;
        return S_OK;
    }
    METHOD SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
    METHOD ProcessEvent(DWORD, IMFMediaEvent *) override { return E_NOTIMPL; }
    METHOD ProcessMessage(MFT_MESSAGE_TYPE message, ULONG_PTR value) override try {
        GUARD;
        switch (message) {
        case MFT_MESSAGE_COMMAND_FLUSH:
        case MFT_MESSAGE_NOTIFY_END_STREAMING: {
            ++epoch;
            draining = false;
            requested = false;
            started = false;
            pending.clear();
            ready.clear();
            wake.wait(hold, [&] { return !busy; });
            link.close();
            next = 0;
            failure = S_OK;
            ComPtr<IMFMediaEvent> stale;
            while (events->GetEvent(MF_EVENT_FLAG_NO_WAIT, stale.ReleaseAndGetAddressOf()) ==
                   S_OK) {
            }
            return S_OK;
        }
        case MFT_MESSAGE_NOTIFY_BEGIN_STREAMING:
            return S_OK;
        case MFT_MESSAGE_NOTIFY_START_OF_STREAM:
            if (!in || !out)
                return MF_E_TRANSFORM_TYPE_NOT_SET;
            if (!MFGetAttributeUINT32(global.Get(), MF_TRANSFORM_ASYNC_UNLOCK, 0))
                return MF_E_TRANSFORM_ASYNC_LOCKED;
            if (draining || busy)
                return MF_E_NOTACCEPTING;
            if (!worker.joinable())
                worker = std::thread([this] { run(); });
            HR(startLink());
            failure = S_OK;
            started = true;
            return ask();
        case MFT_MESSAGE_NOTIFY_END_OF_STREAM:
            requested = false;
            started = false;
            return S_OK;
        case MFT_MESSAGE_COMMAND_DRAIN: {
            if (draining)
                return S_OK;
            if (!link.open() || !worker.joinable())
                return signal(METransformDrainComplete);
            Frame f;
            f.header = {TAG, FINISH, 0, 0, 0, 0};
            pending.push_back(std::move(f));
            requested = false;
            draining = true;
            wake.notify_one();
            return S_OK;
        }
        case MFT_MESSAGE_COMMAND_MARKER: {
            Frame f;
            f.header.pts = value;
            pending.push_back(std::move(f));
            wake.notify_one();
            return S_OK;
        }
        case MFT_MESSAGE_SET_D3D_MANAGER:
            if (started || busy || !ready.empty() || !pending.empty())
                return MF_E_INVALIDREQUEST;
            if (value && (mode.encoder() ? in : out) && !(fmt.profile & BGRA_FLAG) && !nv12TextureEnabled())
                return MF_E_UNSUPPORTED_D3D_TYPE;
            return surfaces.attach(reinterpret_cast<IUnknown *>(value));
        default:
            return S_OK;
        }
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    METHOD ProcessInput(DWORD id, IMFSample *s, DWORD flags) override try {
        STREAM;
        if (!s)
            return E_POINTER;
        if (flags)
            return E_INVALIDARG;
        GUARD;
        if (!in || !out || !requested || draining || !started)
            return MF_E_NOTACCEPTING;
        ComPtr<IMFMediaBuffer> b;
        HR(s->ConvertToContiguousBuffer(&b));
        Frame f;
        DWORD size = 0;
        ComPtr<IMFDXGIBuffer> dx;
        if (mode.encoder() && surfaces.enabled() && SUCCEEDED(b.As(&dx))) {
            HR(surfaces.read(b.Get(), fmt, f.data));
            size = (DWORD)f.data.size();
        } else {
            HR(b->GetCurrentLength(&size));
            if (!size || size > LIMIT || (mode.encoder() && size != rawSize()))
                return MF_E_INVALIDMEDIATYPE;
            f.data.resize(size);
            BYTE *p = nullptr;
            DWORD cur = 0;
            HR(b->Lock(&p, nullptr, &cur));
            if (cur != size) {
                b->Unlock();
                return E_INVALIDARG;
            }
            memcpy(f.data.data(), p, size);
            b->Unlock();
        }
        LONGLONG time = 0, dur = 0;
        if (FAILED(s->GetSampleTime(&time)))
            time = next;
        if (FAILED(s->GetSampleDuration(&dur)) || dur <= 0)
            dur = 10000000LL * fmt.scale / fmt.rate;
        if (time > INT64_MAX - dur)
            return E_INVALIDARG;
        next = time + dur;
        f.header = {TAG,
                    SUBMIT,
                    size,
                    mode.encoder() ? MFGetAttributeUINT32(s, MFSampleExtension_Discontinuity, 0)
                                   : MFGetAttributeUINT32(s, MFSampleExtension_CleanPoint, 0),
                    time,
                    dur};
        pending.push_back(std::move(f));
        requested = false;
        wake.notify_one();
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    METHOD ProcessOutput(DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *output,
                         DWORD *status) override try {
        if (!output || !status)
            return E_POINTER;
        if (flags || count != 1)
            return E_INVALIDARG;
        GUARD;
        *status = 0;
        output->dwStatus = 0;
        output->pEvents = nullptr;
        if (ready.empty() && FAILED(failure))
            return failure;
        if (ready.empty())
            return MF_E_TRANSFORM_NEED_MORE_INPUT;
        auto &f = ready.front();
        if (output->pSample)
            return E_INVALIDARG;
        ComPtr<IMFSample> s;
        ComPtr<IMFMediaBuffer> b;
        HR(MFCreateSample(&s));
        if (!mode.encoder() && surfaces.enabled()) {
            HR(surfaces.make(fmt, f, &b));
        } else {
            HR(MFCreateMemoryBuffer((DWORD)f.data.size(), &b));
            BYTE *p = nullptr;
            HR(b->Lock(&p, nullptr, nullptr));
            memcpy(p, f.data.data(), f.data.size());
            b->Unlock();
            HR(b->SetCurrentLength((DWORD)f.data.size()));
        }
        HR(s->AddBuffer(b.Get()));
        HR(s->SetSampleTime(f.header.pts));
        HR(s->SetSampleDuration(f.header.duration > 0 ? f.header.duration
                                                      : 10000000LL * fmt.scale / fmt.rate));
        if (f.header.flags & 1)
            s->SetUINT32(MFSampleExtension_CleanPoint, 1);
        if (firstOutput) {
            s->SetUINT32(MFSampleExtension_Discontinuity, 1);
            firstOutput = false;
        }
        output->pSample = s.Detach();
        ready.pop_front();
        ask();
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
};
HRESULT makeTransform(Mode mode, REFIID iid, void **p) {
    if (!p)
        return E_POINTER;
    *p = nullptr;
    ComPtr<Transform> t;
    t.Attach(new Transform(mode));
    HR(t->init());
    return t->QueryInterface(iid, p);
}
