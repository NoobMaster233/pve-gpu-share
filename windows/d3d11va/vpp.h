// Optional iHD VideoProc pass into a page-aligned, linear IVSHMEM destination.
// The tiled decoder references always stay on the host.
#pragma once
#include <va/va.h>
#include <va/va_vpp.h>

struct SharedVpp {
    VADisplay d = nullptr;
    VASurfaceID out = VA_INVALID_SURFACE;
    VAConfigID cfg = VA_INVALID_ID;
    VAContextID ctx = VA_INVALID_ID;
    uintptr_t address = 0;
    VASurfaceAttribExternalBuffers desc = {};

    SharedVpp() = default;
    SharedVpp(const SharedVpp &) = delete;
    SharedVpp &operator=(const SharedVpp &) = delete;
    ~SharedVpp() { reset(); }

    void reset() {
        if (ctx != VA_INVALID_ID)
            vaDestroyContext(d, ctx);
        if (cfg != VA_INVALID_ID)
            vaDestroyConfig(d, cfg);
        if (out != VA_INVALID_SURFACE)
            vaDestroySurfaces(d, &out, 1);
        ctx = cfg = out = VA_INVALID_ID;
    }

    bool init(VADisplay display, uint8_t *data, unsigned w, unsigned h, bool ten) {
        d = display;
        unsigned pitch = w * (ten ? 2 : 1);
        unsigned bytes = pitch * h * 3 / 2;
        address = reinterpret_cast<uintptr_t>(data);
        if (pitch % 64 || h % 32 || bytes % 4096 || address % 4096)
            return false;
        desc.pixel_format = ten ? VA_FOURCC_P010 : VA_FOURCC_NV12;
        desc.width = w;
        desc.height = h;
        desc.data_size = bytes;
        desc.num_planes = 2;
        desc.pitches[0] = desc.pitches[1] = pitch;
        desc.offsets[1] = pitch * h;
        desc.buffers = &address;
        desc.num_buffers = 1;
        VASurfaceAttrib attrs[3] = {};
        attrs[0].type = VASurfaceAttribPixelFormat;
        attrs[1].type = VASurfaceAttribMemoryType;
        attrs[2].type = VASurfaceAttribExternalBufferDescriptor;
        for (auto &attr : attrs) {
            attr.flags = VA_SURFACE_ATTRIB_SETTABLE;
            attr.value.type = VAGenericValueTypeInteger;
        }
        attrs[0].value.value.i = desc.pixel_format;
        attrs[1].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_USER_PTR;
        attrs[2].value.type = VAGenericValueTypePointer;
        attrs[2].value.value.p = &desc;
        if (vaCreateSurfaces(d, ten ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420, w, h, &out,
                             1, attrs, 3) ||
            vaCreateConfig(d, VAProfileNone, VAEntrypointVideoProc, nullptr, 0, &cfg) ||
            vaCreateContext(d, cfg, w, h, VA_PROGRESSIVE, &out, 1, &ctx)) {
            reset();
            return false;
        }
        return true;
    }

    VAStatus write(VASurfaceID src, unsigned width, unsigned height) {
        VAProcPipelineParameterBuffer params = {};
        VARectangle picture = {0, 0, uint16_t(width), uint16_t(height)};
        params.surface = src;
        params.surface_region = &picture;
        params.output_region = &picture;
        // Identity pass: prevent implicit color conversion when coded and
        // padded heights straddle a driver heuristic (e.g. 720 vs 768).
        // The original stream metadata remains with the guest application.
        params.surface_color_standard = params.output_color_standard = VAProcColorStandardBT709;
        VABufferID id = VA_INVALID_ID;
        VAStatus rc = vaCreateBuffer(d, ctx, VAProcPipelineParameterBufferType, sizeof params, 1,
                                     &params, &id);
        if (rc)
            return rc;
        rc = vaBeginPicture(d, ctx, out);
        if (!rc) {
            rc = vaRenderPicture(d, ctx, &id, 1);
            VAStatus end = vaEndPicture(d, ctx);
            if (!rc)
                rc = end;
        }
        vaDestroyBuffer(d, id);
        return rc ? rc : vaSyncSurface(d, out);
    }
};
