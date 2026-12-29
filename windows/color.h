// GPU color conversion for Windows applications using BGRA textures.
// One process has exactly one video context. NV12 clients bypass this path.
#include <libavutil/hwcontext_vaapi.h>
#include <va/va_vpp.h>
static VADisplay display;
static VAConfigID config = VA_INVALID_ID;
static VAContextID vpp = VA_INVALID_ID;
static VASurfaceID bgra = VA_INVALID_ID;
static VAImage image = {.image_id = VA_INVALID_ID};
static int rgb;
#define VA(expr)                                                                                   \
    do {                                                                                           \
        VAStatus s_ = (expr);                                                                      \
        if (s_ != VA_STATUS_SUCCESS) {                                                             \
            fprintf(stderr, "VPP %s %s\n", #expr, vaErrorStr(s_));                                 \
            return AVERROR_EXTERNAL;                                                               \
        }                                                                                          \
    } while (0)
static void free_color(void) {
    if (!display)
        return;
    if (vpp != VA_INVALID_ID)
        vaDestroyContext(display, vpp);
    if (image.image_id != VA_INVALID_ID)
        vaDestroyImage(display, image.image_id);
    if (bgra != VA_INVALID_ID)
        vaDestroySurfaces(display, &bgra, 1);
    if (config != VA_INVALID_ID)
        vaDestroyConfig(display, config);
}
static int setup_color(void) {
    display = ((AVVAAPIDeviceContext *)((AVHWDeviceContext *)device->data)->hwctx)->display;
    VA(vaCreateConfig(display, VAProfileNone, VAEntrypointVideoProc, NULL, 0, &config));
    VASurfaceAttrib fmt = {.type = VASurfaceAttribPixelFormat,
                           .flags = VA_SURFACE_ATTRIB_SETTABLE,
                           .value = {.type = VAGenericValueTypeInteger, .value.i = VA_FOURCC_BGRA}};
    VA(vaCreateSurfaces(display, VA_RT_FORMAT_RGB32, cfg.w, cfg.h, &bgra, 1, &fmt, 1));
    VA(vaCreateContext(display, config, cfg.w, cfg.h, VA_PROGRESSIVE, NULL, 0, &vpp));
    VAImageFormat f = {.fourcc = VA_FOURCC_BGRA,
                       .byte_order = VA_LSB_FIRST,
                       .bits_per_pixel = 32,
                       .depth = 32,
                       .red_mask = 0xff0000,
                       .green_mask = 0xff00,
                       .blue_mask = 0xff,
                       .alpha_mask = 0xff000000};
    VA(vaCreateImage(display, &f, cfg.w, cfg.h, &image));
    if (image.pitches[0] < 4 * cfg.w)
        return AVERROR(EINVAL);
    return 0;
}
static int transfer_color(int upload) {
    if (!upload)
        VA(vaGetImage(display, bgra, 0, 0, cfg.w, cfg.h, image.image_id));
    unsigned char *p;
    VA(vaMapBuffer(display, image.buf, (void **)&p));
    for (unsigned j = 0; j < cfg.h; j++) {
        unsigned char *a = p + image.offsets[0] + image.pitches[0] * j,
                      *b = storage + 4 * cfg.w * j;
        if (upload)
            memcpy(a, b, 4 * cfg.w);
        else
            memcpy(b, a, 4 * cfg.w);
    }
    VA(vaUnmapBuffer(display, image.buf));
    if (upload)
        VA(vaPutImage(display, bgra, image.image_id, 0, 0, cfg.w, cfg.h, 0, 0, cfg.w, cfg.h));
    return 0;
}
static int convert_color(AVFrame *hw) {
    VASurfaceID surface = (uintptr_t)hw->data[3];
    VASurfaceID target = cfg.encode ? surface : bgra;
    VARectangle box = {0, 0, hw->width, hw->height};
    VAProcColorStandardType yuv =
        hw->colorspace == AVCOL_SPC_SMPTE170M ? VAProcColorStandardBT601 : VAProcColorStandardBT709;
    VAProcPipelineParameterBuffer p = {
        .surface = cfg.encode ? bgra : surface,
        .surface_region = &box,
        .output_region = &box,
        .output_background_color = 0xff000000,
        .surface_color_standard = cfg.encode ? VAProcColorStandardSRGB : yuv,
        .output_color_standard = cfg.encode ? yuv : VAProcColorStandardSRGB};
    VABufferID id;
    VA(vaCreateBuffer(display, vpp, VAProcPipelineParameterBufferType, sizeof p, 1, &p, &id));
    VA(vaBeginPicture(display, vpp, target));
    VA(vaRenderPicture(display, vpp, &id, 1));
    VA(vaEndPicture(display, vpp));
    vaDestroyBuffer(display, id);
    VA(vaSyncSurface(display, target));
    return 0;
}
