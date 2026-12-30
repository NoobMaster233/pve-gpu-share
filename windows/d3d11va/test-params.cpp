// Offline checks for the DXVA H.264 / HEVC -> VA parameter conversion.
#include <cassert>
#define main avc_worker_entry
#include "host.cpp"
#undef main

static void hevc_tests() {
    uint8_t p[232] = {};
    VASurfaceID ids[32] = {};
    bool ready[32] = {};
    p[0] = 80;
    p[2] = 45;
    p[4] = 145;
    p[6] = 3;
    p[7] = 5;
    p[9] = 3;
    p[30] = 7; // IRAP, IDR, intra
    std::fill(p + 124, p + 139, 255);
    std::fill(p + 200, p + 224, 255);
    ids[3] = 27;
    hevc::Frame f;
    auto parse = [&](bool ten = true) {
        f = {};
        return hevc::picture(f, p, ids, ready, 3, 640, 384, ten);
    };
    assert(parse() && f.pic.CurrPic.picture_id == 27 && f.pic.pic_height_in_luma_samples == 360);
    assert(!parse(false));
    p[8] = 30;
    assert(!parse());
    p[8] = 0;
    p[28] = 128;
    assert(!parse());
    p[28] = 0; // tiles
    p[0] = 81;
    assert(!parse());
    p[0] = 80;
    p[124] = 1;
    p[200] = 0;
    assert(!parse());
    ready[1] = true;
    ids[1] = 38;
    assert(parse() && f.pic.ReferenceFrames[0].picture_id == 38);
    assert(f.pic.ReferenceFrames[0].flags == VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE);
    p[208] = 0;
    assert(!parse());
    p[208] = 255;
    p[200] = 15;
    assert(!parse());
    p[200] = 255;
    p[124] = 255;
    assert(parse());
    // IDR, first slice, PPS 0, I, qp_delta 0, cabac_alignment_one_bit.
    const uint8_t sample[] = {0x26, 1, 0xaf, 0x80};
    for (unsigned n = 0; n < sizeof sample; ++n)
        assert(!hevc::slice(f, sample, 0, n, true));
    assert(hevc::slice(f, sample, 0, sizeof sample, true));
    assert(f.slices.size() == 1 && f.slices[0].slice_data_byte_offset == 3);
    assert(f.slices[0].LongSliceFlags.fields.slice_type == 2);
    assert(!hevc::slice(f, sample, 0, sizeof sample, true));
    uint8_t q[1000] = {};
    for (int i = 0; i < 16; ++i)
        q[i] = i;
    q[999] = 23;
    hevc::scaling(f.iq, q);
    const uint8_t expected[] = {0, 2, 5, 9, 1, 4, 8, 12, 3, 7, 11, 14, 6, 10, 13, 15};
    assert(!memcmp(f.iq.ScalingList4x4[0], expected, sizeof expected));
    assert(f.iq.ScalingListDC32x32[1] == 23);
    const uint8_t escaped[] = {0x26, 1, 0, 0, 3, 2};
    hevc::Bits r{escaped, sizeof escaped};
    assert(r.get(24) == 2 && r.escapes == 1);
    puts("PASS: HEVC picture, P010, RPS, slice boundaries, escapes, scaling lists");
}

static void shared_tests() {
    char file[] = "/tmp/pgs-slot-XXXXXX";
    int fd = mkstemp(file);
    assert(fd >= 0);
    SharedFrame group[4], next;
    assert(!next.claim(nullptr, 100, 1));
    assert(!next.claim(file, 100, 1)); // wrong file size
    assert(!ftruncate(fd, SharedFrame::stride * SharedFrame::slots));
    assert(!next.claim(file, 0, 1));
    assert(!next.claim(file, SharedFrame::stride, 1));
    assert(!next.claim(file, 4096, 0));
    assert(!fchmod(fd, 0644));
    assert(!next.claim(file, 4096, 1));
    assert(!fchmod(fd, 0600));
    for (unsigned i = 0; i < SharedFrame::slots; ++i) {
        assert(group[i].claim(file, 4096, i + 1));
        assert(group[i].index == i);
        assert(value<uint64_t>(group[i].base) == i + 1);
        assert(!group[i].pixels()[0]);
        group[i].pixels()[0] = 99;
        group[i].publish(19);
        assert(value<uint32_t>(group[i].base + 8) == 19);
    }
    assert(!next.claim(file, 4096, 5));
    group[2].reset();
    uint8_t check[4097] = {};
    assert(pread(fd, check, sizeof check, 2 * SharedFrame::stride) == sizeof check);
    for (auto byte : check)
        assert(!byte);
    assert(next.claim(file, 4096, 5) && next.index == 2);
    assert(!next.pixels()[0] && group[3].pixels()[0] == 99);
    close(fd);
    assert(!unlink(file));
    puts("PASS: shared frame bounds, slot exclusion, wipe and reuse");
}

int main() {
    shared_tests();
    hevc_tests();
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
    const uint8_t raster[] = {0, 1, 5, 6, 2, 4, 7, 12, 3, 8, 11, 13, 9, 10, 14, 15};
    assert(!memcmp(out, raster, sizeof out));
    puts("PASS: H.264 parameters, reference surfaces, scaling list");
}
