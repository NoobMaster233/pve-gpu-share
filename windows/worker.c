// One connection per Media Foundation transform. No software codec fallback.
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include "protocol.h"

static AVCodecContext *ctx;
static AVBufferRef *device;
static Format cfg;
static unsigned count;
static uint8_t storage[LIMIT + AV_INPUT_BUFFER_PADDING_SIZE];
#include "color.h"
static int io(void *data, size_t n, int sendit) {
    uint8_t *p = data;
    while (n) {
        ssize_t k = sendit ? write(1, p, n) : read(0, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return AVERROR(EPIPE);
        p += k;
        n -= k;
    }
    return 0;
}
static int respond(int op, void *p, unsigned len, int key, int64_t pts, int64_t duration) {
    Header m = {TAG, op, len, key, pts, duration};
    if (len > LIMIT || io(&m, sizeof m, 1) < 0 || io(p, len, 1) < 0)
        return AVERROR(EPIPE);
    if (op == OUTPUT)
        count++;
    return 0;
}
static enum AVPixelFormat choose(AVCodecContext *c, const enum AVPixelFormat *p) {
    for (; *p != AV_PIX_FMT_NONE; p++)
        if (*p == AV_PIX_FMT_VAAPI)
            return *p;
    return AV_PIX_FMT_NONE;
}
#define TRY(call)                                                                                  \
    do {                                                                                           \
        int status = (call);                                                                       \
        if (status < 0) {                                                                          \
            fprintf(stderr, "line %d %s: %s\n", __LINE__, #call, av_err2str(status));              \
            return status;                                                                         \
        }                                                                                          \
    } while (0)
static int setup(unsigned extra) {
    if (cfg.encode > 1 || cfg.hevc > 1 || cfg.w < 32 || cfg.h < 32 || cfg.w > 4096 ||
        cfg.h > 2304 || (cfg.w | cfg.h) & 1 || cfg.rate < 1 || cfg.rate > 1000000 ||
        cfg.scale < 1 || cfg.scale > 100000 || cfg.rate > 240 * cfg.scale ||
        cfg.bitrate > 250000000 || cfg.gop > 10000 || extra > 1048576)
        return AVERROR(EINVAL);
    const AVCodec *codec =
        cfg.encode ? avcodec_find_encoder_by_name(cfg.hevc ? "hevc_vaapi" : "h264_vaapi")
                   : avcodec_find_decoder(cfg.hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    if (!codec || !(ctx = avcodec_alloc_context3(codec)))
        return AVERROR(ENOMEM);
    TRY(av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, "/dev/dri/renderD128", NULL, 0));
    rgb = !!(cfg.profile & BGRA_FLAG);
    cfg.profile &= 65535;
    if (rgb) {
        if (cfg.w * cfg.h * 4 > LIMIT)
            return AVERROR(EINVAL);
        TRY(setup_color());
        fprintf(stderr, "BGRA VAAPI VPP active\n");
    }
    ctx->hw_device_ctx = av_buffer_ref(device);
    if (!ctx->hw_device_ctx)
        return AVERROR(ENOMEM);
    ctx->width = cfg.w;
    ctx->height = cfg.h;
    ctx->thread_count = 1;
    ctx->max_pixels = 4096 * 2304;
    ctx->framerate = (AVRational){cfg.rate, cfg.scale};
    ctx->pkt_timebase = (AVRational){1, 10000000};
    if (cfg.encode) {
        ctx->time_base = (AVRational){cfg.scale, cfg.rate};
        ctx->pix_fmt = AV_PIX_FMT_VAAPI;
        ctx->max_b_frames = 0;
        ctx->gop_size = cfg.gop ? cfg.gop : 60;
        ctx->bit_rate = cfg.bitrate ? cfg.bitrate : 4000000;
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (!cfg.hevc)
            ctx->profile = cfg.profile == 66   ? AV_PROFILE_H264_CONSTRAINED_BASELINE
                           : cfg.profile == 77 ? AV_PROFILE_H264_MAIN
                                               : AV_PROFILE_H264_HIGH;
        ctx->hw_frames_ctx = av_hwframe_ctx_alloc(device);
        if (!ctx->hw_frames_ctx)
            return AVERROR(ENOMEM);
        AVHWFramesContext *h = (AVHWFramesContext *)ctx->hw_frames_ctx->data;
        h->format = AV_PIX_FMT_VAAPI;
        h->sw_format = AV_PIX_FMT_NV12;
        h->width = cfg.w;
        h->height = cfg.h;
        TRY(av_hwframe_ctx_init(ctx->hw_frames_ctx));
        av_opt_set_int(ctx->priv_data, "async_depth", 1, 0);
    } else {
        ctx->get_format = choose;
        if (extra) {
            ctx->extradata_size = extra;
            ctx->extradata = av_mallocz(extra + AV_INPUT_BUFFER_PADDING_SIZE);
            if (!ctx->extradata)
                return AVERROR(ENOMEM);
            TRY(io(ctx->extradata, extra, 0));
        }
    }
    TRY(avcodec_open2(ctx, codec, NULL));
    fprintf(stderr, "MFT %s %s %ux%u @%u/%u header=%d\n", cfg.encode ? "encode" : "decode",
            codec->name, cfg.w, cfg.h, cfg.rate, cfg.scale, ctx->extradata_size);
    return respond(READY, ctx->extradata, cfg.encode ? ctx->extradata_size : 0, 0, 0, 0);
}
static int pull_frame(AVFrame *hw, AVFrame *cpu) {
    // Media Foundation sometimes negotiates coded size including the HEVC crop border.
    unsigned width = hw->width, height = hw->height;
    if (hw->format != AV_PIX_FMT_VAAPI || width < 2 || height < 2 || width > cfg.w ||
        height > cfg.h || cfg.w - width >= 128 || cfg.h - height >= 128 || ((width | height) & 1))
        return AVERROR(EINVAL);
    if (!count)
        fprintf(stderr, "visible %ux%u surface %ux%u\n", width, height, cfg.w, cfg.h);
    if (rgb) {
        TRY(convert_color(hw));
        TRY(transfer_color(0));
        return respond(OUTPUT, storage, cfg.w * cfg.h * 4, 1, hw->best_effort_timestamp,
                       hw->duration);
    }
    // Read the VA image directly into the wire buffer, avoiding a full-size temporary frame.
    TRY(av_hwframe_map(cpu, hw, AV_HWFRAME_MAP_READ));
    if (cpu->format != AV_PIX_FMT_NV12 && cpu->format != AV_PIX_FMT_P010LE)
        return AVERROR(EINVAL);
    uint8_t *d = storage;
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < (int)(cfg.h >> i); j++) {
            if (j >= (int)(height >> i)) {
                memset(d, i ? 128 : 16, cfg.w);
                d += cfg.w;
                continue;
            }
            uint8_t *s = cpu->data[i] + cpu->linesize[i] * j;
            if (width < cfg.w)
                memset(d + width, i ? 128 : 16, cfg.w - width);
            if (cpu->format == AV_PIX_FMT_NV12)
                memcpy(d, s, width);
            else
                for (unsigned k = 0; k < width; k++)
                    d[k] = s[2 * k + 1];
            d += cfg.w;
        }
    }
    return respond(OUTPUT, storage, d - storage, 1, hw->best_effort_timestamp, hw->duration);
}
static int work(AVFrame *hw, AVFrame *cpu, AVPacket *pkt) {
    Header m;
    TRY(io(&m, sizeof m, 0));
    if (m.tag != TAG || m.op != OPEN || m.bytes < sizeof cfg || m.bytes > sizeof cfg + 1048576)
        return AVERROR(EINVAL);
    TRY(io(&cfg, sizeof cfg, 0));
    if (cfg.encode && m.bytes != sizeof cfg)
        return AVERROR(EINVAL);
    TRY(setup(m.bytes - sizeof cfg));
    struct timeval pause = {0};
    setsockopt(0, SOL_SOCKET, SO_RCVTIMEO, &pause, sizeof pause);
    int64_t sequence = 0;
    int64_t stamp[64] = {0}, duration[64] = {0};
    while (!io(&m, sizeof m, 0)) {
        if (m.tag != TAG || m.bytes > LIMIT || (m.op != FINISH && m.op != SUBMIT))
            return AVERROR(EINVAL);
        const int end = m.op == FINISH;
        if (end && m.bytes)
            return AVERROR(EINVAL);
        if (cfg.encode) {
            if (!end) {
                if (m.bytes != (rgb ? cfg.w * cfg.h * 4 : cfg.w * cfg.h * 3 / 2))
                    return AVERROR(EINVAL);
                TRY(io(storage, m.bytes, 0));
                cpu->width = cfg.w;
                cpu->height = cfg.h;
                cpu->format = AV_PIX_FMT_NV12;
                cpu->data[0] = storage;
                cpu->data[1] = storage + cfg.w * cfg.h;
                cpu->linesize[0] = cpu->linesize[1] = cfg.w;
                TRY(av_hwframe_get_buffer(ctx->hw_frames_ctx, hw, 0));
                if (rgb) {
                    TRY(transfer_color(1));
                    TRY(convert_color(hw));
                } else
                    TRY(av_hwframe_transfer_data(hw, cpu, 0));
                hw->pts = sequence;
                if (m.flags & 1)
                    hw->pict_type = AV_PICTURE_TYPE_I;
                stamp[sequence % 64] = m.pts;
                duration[sequence % 64] = m.duration;
                sequence++;
            }
            TRY(avcodec_send_frame(ctx, end ? NULL : hw));
            av_frame_unref(hw);
            for (;;) {
                int r = avcodec_receive_packet(ctx, pkt);
                if (r == AVERROR_EOF || r == AVERROR(EAGAIN))
                    break;
                TRY(r);
                if (pkt->pts < 0 || pkt->pts >= sequence || sequence - pkt->pts > 64)
                    return AVERROR(EINVAL);
                unsigned i = pkt->pts % 64;
                TRY(respond(OUTPUT, pkt->data, pkt->size, !!(pkt->flags & AV_PKT_FLAG_KEY),
                            stamp[i], duration[i]));
                av_packet_unref(pkt);
            }
        } else {
            if (!end) {
                if (!m.bytes)
                    return AVERROR(EINVAL);
                TRY(av_new_packet(pkt, m.bytes));
                TRY(io(pkt->data, m.bytes, 0));
                pkt->pts = m.pts;
                pkt->dts = AV_NOPTS_VALUE;
                pkt->duration = m.duration;
                pkt->flags = m.flags & 1 ? AV_PKT_FLAG_KEY : 0;
            }
            TRY(avcodec_send_packet(ctx, end ? NULL : pkt));
            av_packet_unref(pkt);
            for (;;) {
                int r = avcodec_receive_frame(ctx, hw);
                if (r == AVERROR_EOF || r == AVERROR(EAGAIN))
                    break;
                TRY(r);
                TRY(pull_frame(hw, cpu));
                av_frame_unref(hw);
                av_frame_unref(cpu);
            }
        }
        TRY(respond(COMPLETE, NULL, 0, 0, 0, 0));
        if (end)
            break;
    }
    return 0;
}
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    struct timeval limit = {.tv_sec = 12};
    setsockopt(1, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    setsockopt(0, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    AVFrame *a = av_frame_alloc(), *b = av_frame_alloc();
    AVPacket *p = av_packet_alloc();
    if (!a || !b || !p)
        return 1;
    int r = work(a, b, p);
    if (r < 0)
        respond(FAILED, NULL, 0, 0, 0, 0);
    fprintf(stderr, "MFT %s %s frames=%u status=%d\n", cfg.encode ? "encode" : "decode",
            cfg.hevc ? "HEVC" : "AVC", count, r);
    for (int n = 3; n < 32; n++) {
        char fn[64], line[256];
        snprintf(fn, sizeof fn, "/proc/self/fdinfo/%d", n);
        FILE *f = fopen(fn, "r");
        if (!f)
            continue;
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "drm-engine-video:", 17))
                fputs(line, stderr);
        fclose(f);
    }
    free_color();
    av_frame_free(&a);
    av_frame_free(&b);
    av_packet_free(&p);
    avcodec_free_context(&ctx);
    av_buffer_unref(&device);
    return !!r;
}
