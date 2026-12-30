// One unprivileged process per D3D11 VLD session. stdin/stdout are the private TAP socket.
#include <va/va.h>
#include <va/va_drm.h>
#include <sys/socket.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <vector>
#include <algorithm>

#define REQ(v)                                                                                     \
    do {                                                                                           \
        if (!(v)) {                                                                                \
            fprintf(stderr, "rejected at %d: %s\n", __LINE__, #v);                                 \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
#define VA(v)                                                                                      \
    do {                                                                                           \
        auto rc = (v);                                                                             \
        if (rc != VA_STATUS_SUCCESS) {                                                             \
            fprintf(stderr, "VA error line %d: %s\n", __LINE__, vaErrorStr(rc));                   \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
static bool transfer(void *buf, size_t n, bool tx = false) {
    auto *p = (uint8_t *)buf;
    while (n) {
        ssize_t k = tx ? send(1, p, n, MSG_NOSIGNAL) : read(0, p, n);
        if (k <= 0)
            return false;
        p += k;
        n -= k;
    }
    return true;
}
template <typename T> static T value(const uint8_t *p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}
// Offsets in the little-endian, byte-packed DXVA_PicParams_H264 structure.
static bool picture(const uint8_t *p, VAPictureParameterBufferH264 &v, const VASurfaceID *surfaces,
                    const bool *ready, unsigned layer, unsigned w, unsigned h) {
    const auto word = [&](unsigned n) { return value<uint16_t>(p + n); };
    auto field = [&](unsigned n) { return (word(6) >> n) & 1; };
    if ((word(0) + 1u) * 16 != w || (word(2) + 1u) * 16 != h || p[4] != layer || p[5] > 16 ||
        field(0) || field(1) || field(2) || field(3) || ((word(6) >> 4) & 3) != 1 || !field(12) ||
        p[8] || p[9] || word(212) || p[216] > 12 || p[217] > 2 || p[218] > 12 || p[223])
        return false;
    v.picture_width_in_mbs_minus1 = word(0);
    v.picture_height_in_mbs_minus1 = word(2);
    v.num_ref_frames = p[5];
    v.frame_num = word(214);
    v.CurrPic.picture_id = surfaces[layer];
    v.CurrPic.frame_idx = v.frame_num;
    v.CurrPic.flags = field(6) ? VA_PICTURE_H264_SHORT_TERM_REFERENCE : 0;
    v.CurrPic.TopFieldOrderCnt = value<int32_t>(p + 32);
    v.CurrPic.BottomFieldOrderCnt = value<int32_t>(p + 36);
    for (int i = 0; i < 16; i++) {
        auto &r = v.ReferenceFrames[i];
        uint8_t id = p[16 + i];
        r.picture_id = VA_INVALID_SURFACE;
        r.flags = VA_PICTURE_H264_INVALID;
        if (id == 255)
            continue;
        unsigned index = id & 127;
        if (index >= 32 || index == layer || !ready[index])
            return false;
        r.picture_id = surfaces[index];
        r.frame_idx = word(176 + 2 * i);
        r.flags =
            (id & 128) ? VA_PICTURE_H264_LONG_TERM_REFERENCE : VA_PICTURE_H264_SHORT_TERM_REFERENCE;
        r.TopFieldOrderCnt = value<int32_t>(p + 40 + i * 8);
        r.BottomFieldOrderCnt = value<int32_t>(p + 44 + i * 8);
    }
    auto &s = v.seq_fields.bits;
    s.chroma_format_idc = 1;
    s.frame_mbs_only_flag = 1;
    s.direct_8x8_inference_flag = p[220];
    s.MinLumaBiPredSize8x8 = field(14);
    s.log2_max_frame_num_minus4 = p[216];
    s.pic_order_cnt_type = p[217];
    s.log2_max_pic_order_cnt_lsb_minus4 = p[218];
    s.delta_pic_order_always_zero_flag = p[219];
    v.pic_init_qp_minus26 = int8_t(p[172]);
    v.pic_init_qs_minus26 = int8_t(p[168]);
    v.chroma_qp_index_offset = int8_t(p[169]);
    v.second_chroma_qp_index_offset = int8_t(p[170]);
    auto &q = v.pic_fields.bits;
    q.entropy_coding_mode_flag = p[221];
    q.weighted_pred_flag = field(8);
    q.weighted_bipred_idc = (word(6) >> 9) & 3;
    q.transform_8x8_mode_flag = field(13);
    q.constrained_intra_pred_flag = field(7);
    q.pic_order_present_flag = p[222];
    q.deblocking_filter_control_present_flag = p[225];
    q.redundant_pic_cnt_present_flag = p[226];
    q.reference_pic_flag = field(6);
    return true;
}
// DXVA uses zig-zag order. VA expects each scaling list in raster order.
static void matrix(uint8_t *dst, const uint8_t *src, int side) {
    int i = 0;
    for (int sum = 0; sum <= 2 * (side - 1); sum++) {
        for (int j = 0; j < side; j++) {
            int y = (sum & 1) ? j : side - 1 - j, x = sum - y;
            if (x >= 0 && x < side)
                dst[y * side + x] = src[i++];
        }
    }
}
static long long ticks(int fd) {
    char name[80], line[512];
    snprintf(name, sizeof name, "/proc/self/fdinfo/%d", fd);
    FILE *f = fopen(name, "r");
    if (!f)
        return -1;
    long long n = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "drm-engine-video: %lld ns", &n) == 1)
            break;
    fclose(f);
    return n;
}
#include "hevc.h"
#include "shared-frame.h"
#include "vpp.h"
#include <time.h>
static long long now_us() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

int main() {
    timeval tv = {10, 0};
    setsockopt(0, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(1, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    REQ(fd >= 0);
    int a, b;
    VADisplay d = vaGetDisplayDRM(fd);
    REQ(d);
    VA(vaInitialize(d, &a, &b));
    VAConfigAttrib attr[2] = {{VAConfigAttribRTFormat, VA_RT_FORMAT_YUV420},
                              {VAConfigAttribDecSliceMode, VA_DEC_SLICE_MODE_BASE}};
    VAConfigID config;
    VA(vaCreateConfig(d, VAProfileH264High, VAEntrypointVLD, attr, 2, &config));
    // Retain the original AVC1 greeting for existing guests. The first frame
    // selects the codec for the entire connection.
    constexpr uint32_t hevc8 = 0x38435648, hevc10 = 0x41435648;
    uint32_t hello = 0x31435641;
    REQ(transfer(&hello, sizeof hello, true));
    VASurfaceID refs[32] = {};
    bool ready[32] = {};
    VAContextID ctx = VA_INVALID_ID;
    uint32_t header[8], w = 0, h = 0, frames = 0, mode = 0, coded_w = 0, coded_h = 0;
    const char *name = "AVC";
    long long decode_us = 0, download_us = 0, send_us = 0;
    std::vector<uint8_t> frame;
    SharedFrame shared;
    SharedVpp vpp;
    bool direct = false;
    unsigned direct_frames = 0;
    unsigned long long raw_bytes = 0;
    // Idle playback can be paused indefinitely. The read timeout only applies
    // once the next frame starts. Service-level limits bound concurrent users.
    pollfd input{0, POLLIN, 0};
    while (poll(&input, 1, -1) > 0 && transfer(header, sizeof header)) {
        const bool hv = header[0] != hello;
        const bool ten = header[0] == hevc10;
        REQ(!hv || ten || header[0] == hevc8);
        if (!frames) {
            mode = header[0];
            w = header[1];
            h = header[2];
            REQ(w >= 32 && h >= 32 && w <= 3840 && h <= 2176 && !(w % 16) && !(h % 16));
            if (hv) {
                name = ten ? "HEVC10" : "HEVC8";
                VA(vaDestroyConfig(d, config));
                attr[0].value = ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420;
                attr[1].value = VA_DEC_SLICE_MODE_NORMAL;
                VA(vaCreateConfig(d, ten ? VAProfileHEVCMain10 : VAProfileHEVCMain, VAEntrypointVLD,
                                  attr, 2, &config));
            }
        }
        bool requested = !frames && (header[3] & SharedFrame::request);
        if (requested)
            header[3] &= ~SharedFrame::request;
        unsigned layer = header[3], pn = header[4], qn = header[5], sn = header[6], bn = header[7];
        REQ(header[0] == mode && header[1] == w && header[2] == h && layer < 32);
        REQ(hv ? (pn == 232 && (!qn || qn == 1000)) : (pn == 1040 && qn == 224));
        REQ(sn >= 10 && sn <= 65536 && !(sn % 10) && bn > 4 && bn <= (4u << 20));
        std::vector<uint8_t> packet(pn + qn + sn + bn);
        REQ(transfer(packet.data(), packet.size()));
        uint8_t *p = packet.data(), *q = p + pn, *s = q + qn, *bs = s + sn;
        auto t0 = now_us();
        // Allocate only layers referenced by the client. A full 32-layer UHD
        // P010 array would exhaust the service memory limit.
        if (!ready[layer]) {
            VASurfaceAttrib pixel{};
            pixel.type = VASurfaceAttribPixelFormat;
            pixel.flags = VA_SURFACE_ATTRIB_SETTABLE;
            pixel.value.type = VAGenericValueTypeInteger;
            pixel.value.value.i = ten ? VA_FOURCC_P010 : VA_FOURCC_NV12;
            VA(vaCreateSurfaces(d, attr[0].value, w, h, refs + layer, 1, &pixel, 1));
        }
        hevc::Frame frame_h;
        VAPictureParameterBufferH264 pic = {};
        VAIQMatrixBufferH264 iq = {};
        unsigned width = w, height = h;
        if (hv) {
            REQ(hevc::picture(frame_h, p, refs, ready, layer, w, h, ten));
            REQ(!!qn == frame_h.pic.pic_fields.bits.scaling_list_enabled_flag);
            if (qn)
                hevc::scaling(frame_h.iq, q);
            width = frame_h.pic.pic_width_in_luma_samples;
            height = frame_h.pic.pic_height_in_luma_samples;
        } else {
            REQ(picture(p, pic, refs, ready, layer, w, h));
            for (int i = 0; i < 6; i++)
                matrix(iq.ScalingList4x4[i], q + 16 * i, 4);
            for (int i = 0; i < 2; i++)
                matrix(iq.ScalingList8x8[i], q + 96 + 64 * i, 8);
        }
        unsigned pitch = w * (ten ? 2 : 1);
        uint32_t bytes = pitch * h * 3 / 2;
        if (requested) {
            // Confirm both endpoints see this particular mapping before writing pixels.
            uint64_t cookie = 0;
            if (getrandom(&cookie, sizeof cookie, 0) == sizeof cookie &&
                shared.claim(getenv("PGS_FRAME_FILE"), bytes, cookie)) {
                uint32_t offer = SharedFrame::offer + shared.index, accepted = 0;
                REQ(transfer(&offer, 4, true) && transfer(&cookie, sizeof cookie, true) &&
                    transfer(&accepted, 4) && accepted <= 1);
                if (!accepted)
                    shared.reset();
            }
            fprintf(stderr, "DXVA transport=%s slot=%d\n", shared.base ? "ivshmem" : "tcp",
                    shared.base ? int(shared.index) : -1);
        }
        if (!frames) {
            coded_w = width;
            coded_h = height;
            VA(vaCreateContext(d, config, width, height, VA_PROGRESSIVE, nullptr, 0, &ctx));
        }
        REQ(width == coded_w && height == coded_h);
        std::vector<VASliceParameterBufferBase> slices(sn / 10);
        uint32_t last = 0;
        for (unsigned i = 0; i < slices.size(); i++) {
            uint32_t off = value<uint32_t>(s + 10 * i), len = value<uint32_t>(s + 10 * i + 4);
            REQ(!value<uint16_t>(s + 10 * i + 8) && off >= last && off < bn && len > 4 &&
                len <= bn - off);
            last = off + len;
            auto *ptr = bs + off;
            REQ(ptr[0] == 0 && ptr[1] == 0 && ptr[2] == 1);
            if (hv) {
                REQ(hevc::slice(frame_h, bs, off + 3, len - 3, i + 1 == slices.size()));
            } else {
                REQ((ptr[3] & 31) == 1 || (ptr[3] & 31) == 5);
                slices[i] = {len - 3, off + 3, VA_SLICE_DATA_FLAG_ALL};
            }
        }
        VABufferID ids[4];
        unsigned used = 0;
        auto add = [&](VABufferType type, unsigned size, unsigned count, void *data) {
            return vaCreateBuffer(d, ctx, type, size, count, data, &ids[used++]);
        };
        if (hv) {
            VA(add(VAPictureParameterBufferType, sizeof frame_h.pic, 1, &frame_h.pic));
            if (qn)
                VA(add(VAIQMatrixBufferType, sizeof frame_h.iq, 1, &frame_h.iq));
            VA(add(VASliceParameterBufferType, sizeof(hevc::Slice), frame_h.slices.size(),
                   frame_h.slices.data()));
        } else {
            VA(add(VAPictureParameterBufferType, sizeof pic, 1, &pic));
            VA(add(VAIQMatrixBufferType, sizeof iq, 1, &iq));
            VA(add(VASliceParameterBufferType, sizeof(slices[0]), slices.size(), slices.data()));
        }
        VA(add(VASliceDataBufferType, bn, 1, bs));
        auto surface = refs[layer];
        VA(vaBeginPicture(d, ctx, surface));
        VA(vaRenderPicture(d, ctx, ids, used));
        VA(vaEndPicture(d, ctx));
        while (used)
            vaDestroyBuffer(d, ids[--used]);
        VA(vaSyncSurface(d, surface));
        auto t1 = now_us();
        ready[layer] = true;
        if (!frames && shared.base) {
            const char *option = getenv("PGS_FRAME_VPP");
            direct = option && !strcmp(option, "1") &&
                     vpp.init(d, shared.pixels(), w, h, ten);
        }
        if (direct) {
            VA(vpp.write(surface, width, height));
            // Only the visible rectangle is guaranteed by the VPP operation.
            // Match the CPU path even on drivers that fill the border.
            unsigned row = width * (ten ? 2 : 1);
            for (unsigned k = 0; k < 2; ++k) {
                auto *plane = shared.pixels() + k * pitch * h;
                unsigned lines = height >> k;
                if (row < pitch)
                    for (unsigned j = 0; j < lines; ++j)
                        memset(plane + j * pitch + row, 0, pitch - row);
                memset(plane + lines * pitch, 0, ((h >> k) - lines) * pitch);
            }
        }
        if (!direct || !frames) {
            VAImage image;
            VA(vaDeriveImage(d, surface, &image));
            REQ(image.format.fourcc == (ten ? VA_FOURCC_P010 : VA_FOURCC_NV12) &&
                image.num_planes == 2);
            uint8_t *ptr = nullptr;
            VA(vaMapBuffer(d, image.buf, (void **)&ptr));
            // Both destinations are zeroed once and coded dimensions are fixed.
            if (!shared.base)
                frame.resize(bytes);
            uint8_t *dest = shared.base ? shared.pixels() : frame.data();
            // Verify VideoProc on the first picture. From the first mismatch
            // onward replace every row and use CPU readback for the session.
            bool matches = true;
            for (unsigned k = 0; k < 2; ++k) {
                unsigned lines = height >> k, row = width * (ten ? 2 : 1);
                REQ(image.pitches[k] >= row &&
                    image.offsets[k] + uint64_t(image.pitches[k]) * (lines - 1) + row <=
                        image.data_size);
                for (unsigned j = 0; j < lines; ++j) {
                    auto *dst = dest + k * pitch * h + j * pitch;
                    auto *src = ptr + image.offsets[k] + j * image.pitches[k];
                    if (direct && matches)
                        matches = !memcmp(dst, src, row);
                    if (!direct || !matches)
                        memcpy(dst, src, row);
                }
            }
            VA(vaUnmapBuffer(d, image.buf));
            VA(vaDestroyImage(d, image.image_id));
            if (!matches) {
                fprintf(stderr, "DXVA VideoProc pixel mismatch, using CPU readback\n");
                vpp.reset();
                direct = false;
            }
        }
        if (direct)
            ++direct_frames;
        auto t2 = now_us();
        if (shared.base) {
            // Do not overwrite this slot until the guest submits its next frame.
            shared.publish(frames + 1);
            uint32_t reply = SharedFrame::request | bytes;
            REQ(transfer(&reply, 4, true));
        } else {
            REQ(transfer(&bytes, 4, true) && transfer(frame.data(), bytes, true));
        }
        raw_bytes += bytes;
        decode_us += t1 - t0;
        download_us += t2 - t1;
        send_us += now_us() - t2;
        ++frames;
        if (frames == 1)
            fprintf(stderr, "DXVA-%s first %ux%u layer=%u slices=%u bytes=%u\n", name, w, h, layer,
                    sn / 10, bn);
    }
    fprintf(stderr, "DXVA-%s close %ux%u frames=%u drm-engine-video=%lld ns\n", name, w, h, frames,
            ticks(fd));
    if (frames) {
        fprintf(stderr, "DXVA-%s mean_us prepare_decode=%lld download=%lld send=%lld\n", name,
                decode_us / frames, download_us / frames, send_us / frames);
        fprintf(stderr, "DXVA raw_tcp_bytes=%llu shared_bytes=%llu\n",
                shared.base ? 0 : raw_bytes, shared.base ? raw_bytes : 0);
        fprintf(stderr, "DXVA vpp_frames=%u\n", direct_frames);
        vpp.reset();
        vaDestroyContext(d, ctx);
        for (unsigned i = 0; i < 32; ++i)
            if (ready[i])
                vaDestroySurfaces(d, refs + i, 1);
    }
    vaDestroyConfig(d, config);
    vaTerminate(d);
    close(fd);
    return 0;
}
