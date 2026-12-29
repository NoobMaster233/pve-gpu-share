// Offline checks for the DXVA H.264 -> VA parameter conversion.
#include <cassert>
#define main avc_worker_entry
#include "host.cpp"
#undef main

int main() {
    uint8_t p[1040] = {};
    VASurfaceID surfaces[32] = {};
    bool ready[32] = {};
    VAPictureParameterBufferH264 pic = {};
    std::fill(p + 16, p + 32, 255);
    p[0] = 79;
    p[2] = 44;
    p[4] = 12;
    p[5] = 3;
    p[6] = 0x50; // reference picture, 4:2:0
    p[7] = 0x10; // frame_mbs_only
    surfaces[12] = 321;
    assert(picture(p, pic, surfaces, ready, 12, 1280, 720));
    assert(pic.CurrPic.picture_id == 321 && pic.pic_fields.bits.reference_pic_flag == 1);
    assert(pic.ReferenceFrames[0].picture_id == VA_INVALID_SURFACE);
    assert(!picture(p, pic, surfaces, ready, 12, 1280, 736));
    assert(!picture(p, pic, surfaces, ready, 13, 1280, 720));
    p[16] = 3;
    assert(!picture(p, pic, surfaces, ready, 12, 1280, 720));
    surfaces[3] = 123;
    ready[3] = true;
    assert(picture(p, pic, surfaces, ready, 12, 1280, 720));
    assert(pic.ReferenceFrames[0].picture_id == 123);
    assert(pic.ReferenceFrames[0].flags == VA_PICTURE_H264_SHORT_TERM_REFERENCE);
    p[16] = 0x83;
    assert(picture(p, pic, surfaces, ready, 12, 1280, 720));
    assert(pic.ReferenceFrames[0].flags == VA_PICTURE_H264_LONG_TERM_REFERENCE);
    p[8] = 2;
    assert(!picture(p, pic, surfaces, ready, 12, 1280, 720));
    uint8_t in[16], out[16];
    for (int i = 0; i < 16; ++i)
        in[i] = i;
    matrix(out, in, 4);
    const uint8_t raster[] = {0,1,5,6,2,4,7,12,3,8,11,13,9,10,14,15};
    assert(!memcmp(out, raster, sizeof out));
    puts("PASS: H.264 parameters, reference surfaces, scaling list");
}
