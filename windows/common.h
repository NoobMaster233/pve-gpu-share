#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <mfapi.h>
#include <mftransform.h>
#include <mfidl.h>
#include <mferror.h>
#include <wrl/client.h>
#include <vector>
#include <deque>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <string>
#include <new>
#include "protocol.h"
using Microsoft::WRL::ComPtr;
using Bytes = std::vector<BYTE>;
#define HR(expr)                                                                                   \
    do {                                                                                           \
        HRESULT result_ = (expr);                                                                  \
        if (FAILED(result_))                                                                       \
            return result_;                                                                        \
    } while (0)
#define METHOD HRESULT STDMETHODCALLTYPE
extern std::atomic<long> live;
struct Mode {
    unsigned id;
    bool encoder() const { return id >= 2; }
    bool hevc() const { return id & 1; }
    GUID sub(bool input) const {
        return input == encoder() ? MFVideoFormat_NV12
               : hevc()           ? MFVideoFormat_HEVC
                                  : MFVideoFormat_H264;
    }
    GUID category() const {
        return encoder() ? MFT_CATEGORY_VIDEO_ENCODER : MFT_CATEGORY_VIDEO_DECODER;
    }
    GUID clsid() const {
        return {0x74014fb0u + id, 0x85e3, 0x4570, {0xbb, 0xf8, 0x9d, 0x52, 0x63, 0x2e, 0xf1, 0x99}};
    }
    const wchar_t *name() const {
        static const wchar_t *names[] = {
            L"N6000 VA-API H.264 Decoder", L"N6000 VA-API HEVC Decoder",
            L"N6000 VA-API H.264 Encoder", L"N6000 VA-API HEVC Encoder"};
        return names[id];
    }
};
HRESULT attributes(Mode, IMFAttributes *);
HRESULT makeTransform(Mode, REFIID, void **);
struct Frame {
    Header header{};
    Bytes data;
};
class Channel {
    SOCKET fd = INVALID_SOCKET;
    bool initialized = false;
    HRESULT move(void *mem, size_t n, bool write) {
        char *p = (char *)mem;
        while (n) {
            int k = write ? send(fd, p, (int)n, 0) : recv(fd, p, (int)n, 0);
            if (k <= 0)
                return E_FAIL;
            p += k;
            n -= k;
        }
        return S_OK;
    }
    bool bindPrivate() {
        static const BYTE mac[] = {2, 0, 0, 0, 0x42, 0x42};
        ULONG size = 0;
        GetAdaptersAddresses(AF_INET, 0, nullptr, nullptr, &size);
        if (!size || size > 1048576)
            return false;
        Bytes mem(size);
        auto first = (IP_ADAPTER_ADDRESSES *)mem.data();
        if (GetAdaptersAddresses(AF_INET, 0, nullptr, first, &size))
            return false;
        for (auto p = first; p; p = p->Next) {
            if (p->PhysicalAddressLength != 6 || memcmp(p->PhysicalAddress, mac, 6))
                continue;
            DWORD idx = htonl(p->IfIndex);
            if (setsockopt(fd, IPPROTO_IP, IP_UNICAST_IF, (char *)&idx, 4))
                return false;
            for (auto a = p->FirstUnicastAddress; a; a = a->Next) {
                auto sa = (sockaddr_in *)a->Address.lpSockaddr;
                if (sa->sin_family == AF_INET && (ntohl(sa->sin_addr.s_addr) >> 16) == 0xa9fe)
                    return !bind(fd, (sockaddr *)sa, sizeof *sa);
            }
        }
        return false;
    }
    HRESULT receive(Frame &f) {
        HR(move(&f.header, sizeof(Header), false));
        if (f.header.tag != TAG || f.header.bytes > LIMIT || f.header.op == FAILED)
            return E_FAIL;
        f.data.resize(f.header.bytes);
        return move(f.data.data(), f.data.size(), false);
    }

  public:
    ~Channel() {
        close();
        if (initialized)
            WSACleanup();
    }
    bool open() const { return fd != INVALID_SOCKET; }
    void close() {
        if (open())
            closesocket(fd);
        fd = INVALID_SOCKET;
    }
    HRESULT setup(Format fmt, Bytes &extra, Bytes &seq) {
        if (!initialized) {
            WSADATA data;
            if (WSAStartup(MAKEWORD(2, 2), &data))
                return E_FAIL;
            initialized = true;
        }
        close();
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (!open() || !bindPrivate())
            return E_FAIL;
        DWORD msec = 5000, one = 1, buf = 2097152;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char *)&one, 4);
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (char *)&msec, 4);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (char *)&msec, 4);
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (char *)&buf, 4);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(49161);
        a.sin_addr.s_addr = inet_addr("169.254.42.1");
        u_long nonblock = 1;
        if (ioctlsocket(fd, FIONBIO, &nonblock))
            return E_FAIL;
        if (connect(fd, (sockaddr *)&a, sizeof a)) {
            if (WSAGetLastError() != WSAEWOULDBLOCK)
                return E_FAIL;
            fd_set wr, err;
            FD_ZERO(&wr);
            FD_SET(fd, &wr);
            err = wr;
            timeval tm = {1, 0};
            if (select(0, nullptr, &wr, &err, &tm) <= 0 || FD_ISSET(fd, &err))
                return E_FAIL;
        }
        nonblock = 0;
        if (ioctlsocket(fd, FIONBIO, &nonblock))
            return E_FAIL;
        Header h = {TAG, OPEN, (uint32_t)(sizeof fmt + extra.size()), 0, 0, 0};
        HR(move(&h, sizeof h, true));
        HR(move(&fmt, sizeof fmt, true));
        HR(move(extra.data(), extra.size(), true));
        Frame f;
        HR(receive(f));
        if (f.header.op != READY)
            return E_FAIL;
        seq.swap(f.data);
        return S_OK;
    }
    HRESULT process(Frame &f, std::deque<Frame> &out) {
        HR(move(&f.header, sizeof(Header), true));
        HR(move(f.data.data(), f.data.size(), true));
        for (;;) {
            Frame p;
            HR(receive(p));
            if (p.header.op == COMPLETE)
                return S_OK;
            if (p.header.op != OUTPUT || out.size() >= 32 || p.data.empty())
                return E_FAIL;
            out.push_back(std::move(p));
        }
    }
};
