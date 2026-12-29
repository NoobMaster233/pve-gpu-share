// One unprivileged process per H.264 VLD session. stdin/stdout are the private TAP socket.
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

#define REQ(v)                                                                                    \
    do {                                                                                          \
        if (!(v)) {                                                                               \
            fprintf(stderr, "rejected at %d: %s\n", __LINE__, #v);                                \
            return 1;                                                                             \
        }                                                                                         \
    } while (0)
#define VA(v)                                                                                     \
    do {                                                                                          \
        auto rc = (v);                                                                            \
        if (rc != VA_STATUS_SUCCESS) {                                                            \
            fprintf(stderr, "VA error line %d: %s\n", __LINE__, vaErrorStr(rc));                  \
            return 1;                                                                             \
        }                                                                                         \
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
        r.flags = (id & 128) ? VA_PICTURE_H264_LONG_TERM_REFERENCE
                             : VA_PICTURE_H264_SHORT_TERM_REFERENCE;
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
    uint32_t hello = 0x31435641;
    REQ(transfer(&hello, sizeof hello, true));
    VASurfaceID refs[32];
    bool ready[32] = {};
    VAContextID ctx = VA_INVALID_ID;
    uint32_t header[8], w = 0, h = 0, frames = 0;
    // Idle playback can be paused indefinitely. The read timeout only applies
    // once the next frame starts. Service-level limits bound concurrent users.
    pollfd input{0, POLLIN, 0};
    while (poll(&input, 1, -1) > 0 && transfer(header, sizeof header)) {
        REQ(header[0] == 0x31435641);
        if (!frames) {
            w = header[1];
            h = header[2];
            REQ(w >= 32 && h >= 32 && w <= 1920 && h <= 1088 && !(w % 16) && !(h % 16));
            VA(vaCreateSurfaces(d, VA_RT_FORMAT_YUV420, w, h, refs, 32, nullptr, 0));
            VA(vaCreateContext(d, config, w, h, VA_PROGRESSIVE, refs, 32, &ctx));
        }
        unsigned layer = header[3], pn = header[4], qn = header[5], sn = header[6], bn = header[7];
        REQ(header[1] == w && header[2] == h && layer < 32);
        REQ(pn == 1040 && qn == 224 && sn >= 10 && sn <= 65536 && !(sn % 10) && bn > 4 &&
            bn <= (4u << 20));
        std::vector<uint8_t> packet(pn + qn + sn + bn);
        REQ(transfer(packet.data(), packet.size()));
        uint8_t *p = packet.data(), *q = p + pn, *s = q + qn, *bs = s + sn;
        VAPictureParameterBufferH264 pic = {};
        REQ(picture(p, pic, refs, ready, layer, w, h));
        VAIQMatrixBufferH264 iq = {};
        for (int i = 0; i < 6; i++)
            matrix(iq.ScalingList4x4[i], q + 16 * i, 4);
        for (int i = 0; i < 2; i++)
            matrix(iq.ScalingList8x8[i], q + 96 + 64 * i, 8);
        std::vector<VASliceParameterBufferBase> slices(sn / 10);
        uint32_t last = 0;
        for (unsigned i = 0; i < slices.size(); i++) {
            uint32_t off = value<uint32_t>(s + 10 * i), len = value<uint32_t>(s + 10 * i + 4);
            REQ(!value<uint16_t>(s + 10 * i + 8) && off >= last && off < bn && len > 4 &&
                len <= bn - off);
            last = off + len;
            auto *ptr = bs + off;
            REQ(ptr[0] == 0 && ptr[1] == 0 && ptr[2] == 1 &&
                ((ptr[3] & 31) == 1 || (ptr[3] & 31) == 5));
            slices[i] = {len - 3, off + 3, VA_SLICE_DATA_FLAG_ALL};
        }
        VABufferID ids[4];
        VA(vaCreateBuffer(d, ctx, VAPictureParameterBufferType, sizeof pic, 1, &pic, ids));
        VA(vaCreateBuffer(d, ctx, VAIQMatrixBufferType, sizeof iq, 1, &iq, ids + 1));
        VA(vaCreateBuffer(d, ctx, VASliceParameterBufferType, sizeof(slices[0]), slices.size(),
                          slices.data(), ids + 2));
        VA(vaCreateBuffer(d, ctx, VASliceDataBufferType, bn, 1, bs, ids + 3));
        auto surface = refs[layer];
        VA(vaBeginPicture(d, ctx, surface));
        VA(vaRenderPicture(d, ctx, ids, 4));
        VA(vaEndPicture(d, ctx));
        for (auto id : ids)
            vaDestroyBuffer(d, id);
        VA(vaSyncSurface(d, surface));
        ready[layer] = true;
        VAImage image;
        VA(vaDeriveImage(d, surface, &image));
        REQ(image.format.fourcc == VA_FOURCC_NV12 && image.num_planes == 2);
        uint8_t *ptr = nullptr;
        VA(vaMapBuffer(d, image.buf, (void **)&ptr));
        uint32_t bytes = w * h * 3 / 2;
        std::vector<uint8_t> frame(bytes);
        for (unsigned k = 0; k < 2; k++) {
            unsigned lines = h >> k;
            REQ(image.pitches[k] >= w &&
                image.offsets[k] + uint64_t(image.pitches[k]) * (lines - 1) + w <=
                    image.data_size);
            for (unsigned j = 0; j < lines; j++)
                memcpy(frame.data() + k * w * h + j * w,
                       ptr + image.offsets[k] + j * image.pitches[k], w);
        }
        VA(vaUnmapBuffer(d, image.buf));
        VA(vaDestroyImage(d, image.image_id));
        REQ(transfer(&bytes, 4, true) && transfer(frame.data(), bytes, true));
        ++frames;
        if (frames == 1)
            fprintf(stderr, "DXVA-AVC first %ux%u layer=%u slices=%u bytes=%u\n", w, h, layer,
                    sn / 10, bn);
    }
    fprintf(stderr, "DXVA-AVC close %ux%u frames=%u drm-engine-video=%lld ns\n", w, h, frames,
            ticks(fd));
    if (frames) {
        vaDestroyContext(d, ctx);
        vaDestroySurfaces(d, refs, 32);
    }
    vaDestroyConfig(d, config);
    vaTerminate(d);
    close(fd);
    return 0;
}
