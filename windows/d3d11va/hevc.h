// DXVA HEVC Main / Main10 for VA drivers requiring long-format VLD.
// The guest has already parsed VPS/SPS/PPS and constructed the DPB.
// Slice syntax follows H.265 section 7.3.6. Hardware consumes the CABAC data.
#pragma once

namespace hevc {
using Picture = VAPictureParameterBufferHEVC;
using Slice = VASliceParameterBufferHEVC;
using IQ = VAIQMatrixBufferHEVC;

struct Frame {
    Picture pic{};
    IQ iq{};
    std::vector<Slice> slices;
    // DXVA identifies RPS members by ReferenceFrames[] position, not by layer.
    std::vector<uint8_t> rps[2];
};

static bool picture(Frame &f, const uint8_t *p, const VASurfaceID *surfaces, const bool *ready,
                    unsigned layer, unsigned w, unsigned h, bool ten) {
    auto word = [&](int off) { return value<uint16_t>(p + off); };
    unsigned seq = word(4), tools = value<uint32_t>(p + 24), flags = value<uint32_t>(p + 28);
    auto t = [&](unsigned bit) { return (tools >> bit) & 1; };
    auto b = [&](unsigned bit) { return (flags >> bit) & 1; };
    // Single-layer 4:2:0, independent slices, no PCM, tiles or long-term pictures.
    unsigned depth = ten ? 2 : 0;
    unsigned expected = 1u | (depth << 3) | (depth << 6);
    if (layer >= 32 || (seq & 511) != expected || ((seq >> 9) & 15) > 12 || p[6] != layer ||
        p[7] > 15 || p[8] + p[9] > 3 || p[8] + p[9] < 1 || p[10] + p[11] > 3 || p[10] > p[8] + 1 ||
        p[12] > 4 || p[13] > 4 || p[14] > 64 || p[15] || p[16] >= 15 || p[17] >= 15 || t(3) ||
        t(17) || t(20) || b(7) || p[34] || p[35] || p[116] > p[9] || p[119] > 4)
        return false;
    const unsigned width = unsigned(word(0)) << (3 + p[8]);
    const unsigned height = unsigned(word(2)) << (3 + p[8]);
    if (width < 32 || height < 32 || width > w || height > h || w - width >= 128 ||
        h - height >= 128)
        return false;
    auto &v = f.pic;
    v.pic_width_in_luma_samples = width;
    v.pic_height_in_luma_samples = height;
    v.CurrPic.picture_id = surfaces[layer];
    v.CurrPic.pic_order_cnt = value<int32_t>(p + 120);
    bool seen[32] = {};
    for (unsigned i = 0; i < 15; ++i) {
        auto &ref = v.ReferenceFrames[i];
        unsigned slot = p[124 + i];
        if (slot == 255) {
            ref.picture_id = VA_INVALID_SURFACE;
            ref.flags = VA_PICTURE_HEVC_INVALID;
        } else {
            if (slot >= 32 || !ready[slot] || slot == layer || seen[slot])
                return false;
            seen[slot] = true;
            ref.picture_id = surfaces[slot];
            ref.pic_order_cnt = value<int32_t>(p + 140 + 4 * i);
        }
    }
    // The third set (LT current) has no supported members.
    for (unsigned i = 216; i < 224; ++i)
        if (p[i] != 255)
            return false;
    for (unsigned group = 0; group < 2; ++group) {
        for (unsigned j = 0; j < 8; ++j) {
            unsigned i = p[200 + 8 * group + j];
            if (i == 255)
                continue;
            if (i >= 15 || v.ReferenceFrames[i].flags)
                return false;
            v.ReferenceFrames[i].flags =
                group ? VA_PICTURE_HEVC_RPS_ST_CURR_AFTER : VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
            f.rps[group].push_back(i);
        }
    }
    if (f.rps[0].size() + f.rps[1].size() > 8)
        return false;
    auto &a = v.pic_fields.bits;
    a.chroma_format_idc = 1;
    a.scaling_list_enabled_flag = t(0);
    a.transform_skip_enabled_flag = b(1);
    a.amp_enabled_flag = t(1);
    a.strong_intra_smoothing_enabled_flag = t(19);
    a.sign_data_hiding_enabled_flag = t(25);
    a.constrained_intra_pred_flag = b(0);
    a.cu_qp_delta_enabled_flag = b(2);
    a.weighted_pred_flag = b(4);
    a.weighted_bipred_flag = b(5);
    a.transquant_bypass_enabled_flag = b(6);
    a.entropy_coding_sync_enabled_flag = b(8);
    a.pps_loop_filter_across_slices_enabled_flag = b(11);
    a.NoPicReorderingFlag = (seq >> 13) & 1;
    a.NoBiPredFlag = (seq >> 14) & 1;
    v.sps_max_dec_pic_buffering_minus1 = p[7];
    v.bit_depth_luma_minus8 = v.bit_depth_chroma_minus8 = depth;
    v.log2_min_luma_coding_block_size_minus3 = p[8];
    v.log2_diff_max_min_luma_coding_block_size = p[9];
    v.log2_min_transform_block_size_minus2 = p[10];
    v.log2_diff_max_min_transform_block_size = p[11];
    v.max_transform_hierarchy_depth_inter = p[12];
    v.max_transform_hierarchy_depth_intra = p[13];
    v.init_qp_minus26 = int8_t(p[18]);
    v.diff_cu_qp_delta_depth = p[116];
    v.pps_cb_qp_offset = int8_t(p[32]);
    v.pps_cr_qp_offset = int8_t(p[33]);
    v.log2_parallel_merge_level_minus2 = p[119];
    auto &s = v.slice_parsing_fields.bits;
    s.lists_modification_present_flag = b(14);
    s.sps_temporal_mvp_enabled_flag = t(18);
    s.cabac_init_present_flag = t(26);
    s.output_flag_present_flag = t(21);
    s.pps_slice_chroma_qp_offsets_present_flag = b(3);
    s.sample_adaptive_offset_enabled_flag = t(2);
    s.deblocking_filter_override_enabled_flag = b(12);
    s.pps_disable_deblocking_filter_flag = b(13);
    s.slice_segment_header_extension_present_flag = b(15);
    s.RapPicFlag = b(16);
    s.IdrPicFlag = b(17);
    s.IntraPicFlag = b(18);
    v.log2_max_pic_order_cnt_lsb_minus4 = (seq >> 9) & 15;
    v.num_short_term_ref_pic_sets = p[14];
    v.num_ref_idx_l0_default_active_minus1 = p[16];
    v.num_ref_idx_l1_default_active_minus1 = p[17];
    v.pps_beta_offset_div2 = int8_t(p[117]);
    v.pps_tc_offset_div2 = int8_t(p[118]);
    v.num_extra_slice_header_bits = (tools >> 22) & 7;
    v.st_rps_bits = word(20);
    return true;
}

static void scaling(IQ &matrix, const uint8_t *q) {
    // HEVC diagonal scan advances bottom-left to top-right on every diagonal.
    auto scan = [&](uint8_t *dst, int side) {
        for (int d = 0; d < 2 * side - 1; ++d)
            for (int x = 0; x < side; ++x)
                if (d >= x && d - x < side)
                    dst[(d - x) * side + x] = *q++;
    };
    for (auto &list : matrix.ScalingList4x4)
        scan(list, 4);
    for (auto &list : matrix.ScalingList8x8)
        scan(list, 8);
    for (auto &list : matrix.ScalingList16x16)
        scan(list, 8);
    for (auto &list : matrix.ScalingList32x32)
        scan(list, 8);
    memcpy(matrix.ScalingListDC16x16, q, 6);
    memcpy(matrix.ScalingListDC32x32, q + 6, 2);
}

struct Invalid {};
static void require(bool ok) {
    if (!ok)
        throw Invalid{};
}
static unsigned bits_for(unsigned n) {
    unsigned width = 0;
    for (unsigned v = n ? n - 1 : 0; v; v >>= 1)
        ++width;
    return width;
}
// Only unwrap the slice header. Keep the original EBSP for the GPU.
struct Bits {
    const uint8_t *data;
    unsigned size, pos = 2, remain = 0, zeroes = 0, escapes = 0;
    unsigned get(unsigned count = 1) {
        require(count <= 32);
        unsigned v = 0;
        while (count--) {
            if (!remain) {
                require(pos < size && pos < 16384);
                if (zeroes >= 2 && data[pos] == 3) {
                    ++pos;
                    ++escapes;
                    zeroes = 0;
                    require(pos < size && data[pos] <= 3);
                }
                zeroes = data[pos] == 0 ? zeroes + 1 : 0;
                ++pos;
                remain = 8;
            }
            v = (v << 1) | ((data[pos - 1] >> --remain) & 1);
        }
        return v;
    }
    void skip(unsigned n) {
        while (n > 32) {
            get(32);
            n -= 32;
        }
        get(n);
    }
    unsigned ue(unsigned limit) {
        unsigned prefix = 0;
        while (!get())
            require(++prefix <= 24);
        unsigned v = (1u << prefix) - 1 + get(prefix);
        require(v <= limit);
        return v;
    }
    int se(int lo, int hi) {
        int code = ue(2048);
        int v = code & 1 ? (code + 1) / 2 : -code / 2;
        require(v >= lo && v <= hi);
        return v;
    }
};

static void weights(Bits &r, Slice &s, const unsigned active[2]) {
    int luma = s.luma_log2_weight_denom = r.ue(7);
    s.delta_chroma_log2_weight_denom = r.se(-luma, 7 - luma);
    int chroma = luma + s.delta_chroma_log2_weight_denom;
    for (unsigned j = 0; j < 2; ++j) {
        bool y[15], c[15];
        for (unsigned i = 0; i < active[j]; ++i)
            y[i] = r.get();
        for (unsigned i = 0; i < active[j]; ++i)
            c[i] = r.get();
        for (unsigned i = 0; i < active[j]; ++i) {
            if (y[i]) {
                (j ? s.delta_luma_weight_l1 : s.delta_luma_weight_l0)[i] = r.se(-128, 127);
                (j ? s.luma_offset_l1 : s.luma_offset_l0)[i] = r.se(-128, 127);
            }
            if (c[i])
                for (unsigned k = 0; k < 2; ++k) {
                    int delta = r.se(-128, 127);
                    int offset = r.se(-512, 511);
                    (j ? s.delta_chroma_weight_l1 : s.delta_chroma_weight_l0)[i][k] = delta;
                    (j ? s.ChromaOffsetL1 : s.ChromaOffsetL0)[i][k] =
                        std::clamp(offset - ((128 * delta) >> chroma), -128, 127);
                }
        }
    }
}

static void references(Bits &r, const Frame &f, Slice &s) {
    const auto &v = f.pic;
    auto &flags = s.LongSliceFlags.fields;
    bool bi = flags.slice_type == 0;
    unsigned active[2] = {v.num_ref_idx_l0_default_active_minus1 + 1u,
                          bi ? v.num_ref_idx_l1_default_active_minus1 + 1u : 0};
    if (r.get()) {
        active[0] = r.ue(14) + 1;
        if (bi)
            active[1] = r.ue(14) + 1;
    }
    s.num_ref_idx_l0_active_minus1 = active[0] - 1;
    if (bi)
        s.num_ref_idx_l1_active_minus1 = active[1] - 1;
    for (unsigned j = 0; j <= (unsigned)bi; ++j) {
        const auto &first = f.rps[j], &second = f.rps[1 - j];
        unsigned count = first.size() + second.size();
        require(count > 0 && count <= 8);
        bool modify =
            v.slice_parsing_fields.bits.lists_modification_present_flag && count > 1 && r.get();
        for (unsigned i = 0; i < active[j]; ++i) {
            unsigned idx = modify ? r.get(bits_for(count)) : i % count;
            require(idx < count);
            s.RefPicList[j][i] = idx < first.size() ? first[idx] : second[idx - first.size()];
        }
    }
    if (bi)
        flags.mvd_l1_zero_flag = r.get();
    if (v.slice_parsing_fields.bits.cabac_init_present_flag)
        flags.cabac_init_flag = r.get();
    if (flags.slice_temporal_mvp_enabled_flag) {
        flags.collocated_from_l0_flag = !bi || r.get();
        unsigned count = active[!flags.collocated_from_l0_flag];
        s.collocated_ref_idx = count > 1 ? r.ue(count - 1) : 0;
    }
    if (bi ? v.pic_fields.bits.weighted_bipred_flag : v.pic_fields.bits.weighted_pred_flag)
        weights(r, s, active);
    s.five_minus_max_num_merge_cand = r.ue(4);
}

static bool slice(Frame &f, const uint8_t *bs, unsigned offset, unsigned length, bool last) try {
    const auto &v = f.pic;
    const auto &pp = v.slice_parsing_fields.bits;
    const auto &format = v.pic_fields.bits;
    Slice s{};
    s.slice_data_size = length;
    s.slice_data_offset = offset;
    s.slice_data_flag = VA_SLICE_DATA_FLAG_ALL;
    memset(s.RefPicList, 255, sizeof s.RefPicList);
    s.collocated_ref_idx = 255;
    auto &flags = s.LongSliceFlags.fields;
    flags.LastSliceOfPic = last;
    Bits r{bs + offset, length};
    require(length >= 4 && !(r.data[0] & 0x81) && (r.data[1] >> 3) == 0 && (r.data[1] & 7));
    const unsigned nal = r.data[0] >> 1;
    require((nal <= 9 || (nal >= 16 && nal <= 21)) && pp.RapPicFlag == (nal >= 16) &&
            pp.IdrPicFlag == (nal == 19 || nal == 20));
    const bool first = r.get();
    require(first == f.slices.empty());
    if (pp.RapPicFlag)
        r.get();
    r.ue(63); // PPS id
    const unsigned ctb = 1u << (3 + v.log2_min_luma_coding_block_size_minus3 +
                                v.log2_diff_max_min_luma_coding_block_size);
    const unsigned rows = (v.pic_height_in_luma_samples + ctb - 1) / ctb;
    const unsigned blocks = rows * ((v.pic_width_in_luma_samples + ctb - 1) / ctb);
    if (!first) {
        s.slice_segment_address = r.get(bits_for(blocks));
        require(s.slice_segment_address < blocks &&
                s.slice_segment_address > f.slices.back().slice_segment_address);
    }
    r.skip(v.num_extra_slice_header_bits);
    flags.slice_type = r.ue(2);
    if (pp.output_flag_present_flag)
        r.get();
    if (!pp.IdrPicFlag) {
        unsigned poc_bits = 4 + v.log2_max_pic_order_cnt_lsb_minus4;
        require(r.get(poc_bits) == (unsigned(v.CurrPic.pic_order_cnt) & ((1u << poc_bits) - 1)));
        if (r.get()) {
            require(v.num_short_term_ref_pic_sets &&
                    r.get(bits_for(v.num_short_term_ref_pic_sets)) < v.num_short_term_ref_pic_sets);
        } else {
            require(v.st_rps_bits > 0);
            r.skip(v.st_rps_bits);
        }
        if (pp.sps_temporal_mvp_enabled_flag)
            flags.slice_temporal_mvp_enabled_flag = r.get();
    }
    if (pp.sample_adaptive_offset_enabled_flag) {
        flags.slice_sao_luma_flag = r.get();
        flags.slice_sao_chroma_flag = r.get();
    }
    if (flags.slice_type != 2)
        references(r, f, s);
    s.slice_qp_delta = r.se(-63, 63);
    if (pp.pps_slice_chroma_qp_offsets_present_flag) {
        s.slice_cb_qp_offset = r.se(-12, 12);
        s.slice_cr_qp_offset = r.se(-12, 12);
    }
    flags.slice_deblocking_filter_disabled_flag = pp.pps_disable_deblocking_filter_flag;
    s.slice_beta_offset_div2 = v.pps_beta_offset_div2;
    s.slice_tc_offset_div2 = v.pps_tc_offset_div2;
    if (pp.deblocking_filter_override_enabled_flag && r.get()) {
        flags.slice_deblocking_filter_disabled_flag = r.get();
        if (!flags.slice_deblocking_filter_disabled_flag) {
            s.slice_beta_offset_div2 = r.se(-6, 6);
            s.slice_tc_offset_div2 = r.se(-6, 6);
        }
    }
    if (format.pps_loop_filter_across_slices_enabled_flag &&
        (flags.slice_sao_luma_flag || flags.slice_sao_chroma_flag ||
         !flags.slice_deblocking_filter_disabled_flag))
        flags.slice_loop_filter_across_slices_enabled_flag = r.get();
    if (format.entropy_coding_sync_enabled_flag) {
        unsigned entries = r.ue(rows - 1);
        // iHD consumes WPP entry offsets from the original bitstream.
        if (entries)
            r.skip(entries * (1 + r.ue(31)));
    }
    if (pp.slice_segment_header_extension_present_flag)
        r.skip(8 * r.ue(256));
    require(r.get() == 1);
    while (r.remain)
        require(!r.get());
    require(r.pos < length);
    s.slice_data_byte_offset = r.pos - r.escapes;
    s.slice_data_num_emu_prevn_bytes = r.escapes;
    f.slices.push_back(s);
    return true;
} catch (Invalid &) {
    return false;
}
} // namespace hevc
