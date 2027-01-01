#include "tr_encoder_nvenc_internal.h"
#include "tr_nvenc_dmabuf.h"
#include "tr_capture_refresh.h"
#include "tr_hdr10.h"
static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static int ensure_cuda_input(tr_nvenc_ctx_t *enc, NV_ENC_BUFFER_FORMAT fmt) {
    bool is_p010 = (fmt == NV_ENC_BUFFER_FORMAT_YUV420_10BIT);
    size_t want_row_bytes = (size_t)enc->width * (is_p010 ? 2U : 4U);
    size_t want_rows = is_p010 ? ((size_t)enc->height * 3U) / 2U : (size_t)enc->height;

    if (enc->reg_res && enc->buf_fmt == fmt && enc->cu_buf) {
        return 0;
    }

    if (enc->reg_res) {
        enc->libs.fn.nvEncUnregisterResource(enc->nv_enc, enc->reg_res);
        enc->reg_res = NULL;
    }

    bool prev_is_p010 = (enc->buf_fmt == NV_ENC_BUFFER_FORMAT_YUV420_10BIT);
    if (!enc->cu_buf || prev_is_p010 != is_p010) {
        if (enc->cu_buf) {
            enc->libs.cuMemFree(enc->cu_buf);
            enc->cu_buf = 0;
            enc->cu_pitch = 0;
        }
        if (enc->libs.cuMemAllocPitch(&enc->cu_buf, &enc->cu_pitch,
                                      want_row_bytes, want_rows, 16U) != CUDA_SUCCESS) {
            fprintf(stderr, "[nvenc] cuMemAllocPitch failed\n");
            return -1;
        }
    }

    NV_ENC_REGISTER_RESOURCE reg;
    memset(&reg, 0, sizeof(reg));
    reg.version            = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType       = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    reg.width              = enc->width;
    reg.height             = enc->height;
    reg.pitch              = (uint32_t)enc->cu_pitch;
    reg.resourceToRegister = (void *)(uintptr_t)enc->cu_buf;
    reg.bufferFormat       = fmt;
    reg.bufferUsage        = NV_ENC_INPUT_IMAGE;

    NVENCSTATUS st = enc->libs.fn.nvEncRegisterResource(enc->nv_enc, &reg);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncRegisterResource failed: %d\n", (int)st);
        return -1;
    }
    enc->reg_res = reg.registeredResource;
    enc->buf_fmt = fmt;
    return 0;
}

static void set_rate(NV_ENC_RC_PARAMS *rc, uint32_t bitrate_bps, tr_stream_profile_t profile) {
    uint32_t div = (profile == TR_STREAM_PROFILE_GAMING) ? 10U :
                   (profile == TR_STREAM_PROFILE_QUALITY) ? 4U : 8U;
    uint32_t vbv = bitrate_bps / div;
    if (vbv < 65536U) {
        vbv = 65536U;
    }
    rc->averageBitRate = rc->maxBitRate = bitrate_bps;
    rc->vbvBufferSize = rc->vbvInitialDelay = vbv;
}

static int fill_preset_chain(int max_idx, NV_ENC_GUID out_guids[7]) {
    const NV_ENC_GUID k_presets[7] = {
        NV_ENC_PRESET_P1_GUID,
        NV_ENC_PRESET_P2_GUID,
        NV_ENC_PRESET_P3_GUID,
        NV_ENC_PRESET_P4_GUID,
        NV_ENC_PRESET_P5_GUID,
        NV_ENC_PRESET_P6_GUID,
        NV_ENC_PRESET_P7_GUID,
    };
    if (max_idx < 0) max_idx = 0;
    if (max_idx > 6) max_idx = 6;
    int n = 0;
    for (int i = max_idx; i >= 0; --i) {
        out_guids[n++] = k_presets[i];
    }
    return n;
}

static int select_nvenc_presets(uint32_t width, uint32_t height, uint32_t fps,
                                tr_stream_profile_t profile, tr_encoder_preset_t preset,
                                NV_ENC_GUID out_guids[7]) {
    if (preset >= TR_ENCODER_PRESET_P1 && preset <= TR_ENCODER_PRESET_P7) {
        return fill_preset_chain((int)preset - 1, out_guids);
    }
    const char *env = getenv("TAILREMOTE_NVENC_PRESET");
    if (env && (env[0] == 'p' || env[0] == 'P') && env[1] >= '1' && env[1] <= '7' && env[2] == '\0') {
        return fill_preset_chain((int)(env[1] - '1'), out_guids);
    }
    if (profile == TR_STREAM_PROFILE_GAMING) {
        return fill_preset_chain(0, out_guids);
    }
    if (profile == TR_STREAM_PROFILE_QUALITY) {
        int top = ((uint64_t)width * (uint64_t)height <= 2560ULL * 1440ULL && fps <= 60U) ? 5 : 4;
        return fill_preset_chain(top, out_guids);
    }
    if ((uint64_t)width * (uint64_t)height <= 2560ULL * 1440ULL && fps <= 60U) {
        return fill_preset_chain(3, out_guids);
    }
    return fill_preset_chain(2, out_guids);
}

void tr_nvenc_destroy(void *ctx_ptr) {
    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)ctx_ptr;
    if (!enc) {
        return;
    }

    pthread_mutex_lock(&enc->lock);
    if (enc->cu_ctx) {
        enc->libs.cuCtxPushCurrent(enc->cu_ctx);
    }

    if (enc->nv_enc) {
        if (enc->reg_res) {
            enc->libs.fn.nvEncUnregisterResource(enc->nv_enc, enc->reg_res);
            enc->reg_res = NULL;
        }
        if (enc->bitstream_buf) {
            enc->libs.fn.nvEncDestroyBitstreamBuffer(enc->nv_enc, enc->bitstream_buf);
            enc->bitstream_buf = NULL;
        }
        enc->libs.fn.nvEncDestroyEncoder(enc->nv_enc);
        enc->nv_enc = NULL;
    }

    tr_nvenc_scale_destroy(enc);
    tr_nvenc_dmabuf_destroy(enc->dmabuf, &enc->libs);
    enc->dmabuf = NULL;

    if (enc->cu_buf) {
        enc->libs.cuMemFree(enc->cu_buf);
        enc->cu_buf = 0;
    }

    if (enc->cu_stream && enc->libs.cuStreamDestroy) {
        (void)enc->libs.cuStreamDestroy(enc->cu_stream);
        enc->cu_stream = NULL;
    }

    if (enc->cu_ctx) {
        CUcontext popped = NULL;
        enc->libs.cuCtxPopCurrent(&popped);
        enc->libs.cuCtxDestroy(enc->cu_ctx);
        enc->cu_ctx = NULL;
    }

    free(enc->scale_buf);
    enc->scale_buf = NULL;
    enc->scale_buf_size = 0;

    tr_nvenc_unload_libs(&enc->libs);
    pthread_mutex_unlock(&enc->lock);
    pthread_mutex_destroy(&enc->lock);
    free(enc);
}

void *tr_nvenc_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt || cfg->width == 0 || cfg->height == 0 || (cfg->hdr && cfg->codec != TR_CODEC_HEVC)) {
        return NULL;
    }

    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)calloc(1, sizeof(*enc));
    if (!enc) {
        return NULL;
    }
    pthread_mutex_init(&enc->lock, NULL);

    enc->codec       = cfg->codec;
    enc->hdr         = cfg->hdr;
    enc->profile     = cfg->profile;
    enc->preset      = cfg->preset;
    enc->width       = cfg->width;
    enc->height      = cfg->height;
    enc->fps         = cfg->fps > 0 ? cfg->fps : 60U;
    enc->bitrate_bps = cfg->bitrate_bps > 0 ? cfg->bitrate_bps : 8000000U;
    enc->on_pkt      = on_pkt;
    enc->userdata    = userdata;
    enc->first_frame = true;
    snprintf(enc->backend_tag, sizeof(enc->backend_tag), "%s",
             cfg->codec == TR_CODEC_AV1 ? "nvenc_av1" :
             cfg->codec == TR_CODEC_HEVC ? "nvenc_hevc" : "nvenc_h264");

    if (!tr_nvenc_load_libs(&enc->libs)) {
        tr_nvenc_destroy(enc);
        return NULL;
    }

    if (enc->libs.cuInit(0) != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuInit failed\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    int dev_count = 0;
    if (enc->libs.cuDeviceGetCount(&dev_count) != CUDA_SUCCESS || dev_count <= 0) {
        fprintf(stderr, "[nvenc] no CUDA devices found\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    CUdevice dev = 0;
    if (enc->libs.cuDeviceGet(&dev, 0) != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc] cuDeviceGet(0) failed\n");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    if (enc->libs.cuCtxCreate(&enc->cu_ctx, CU_CTX_SCHED_BLOCKING_SYNC, dev) != CUDA_SUCCESS) {
        if (enc->libs.cuCtxCreate(&enc->cu_ctx, 0, dev) != CUDA_SUCCESS) {
            fprintf(stderr, "[nvenc] cuCtxCreate failed\n");
            tr_nvenc_destroy(enc);
            return NULL;
        }
    }

    if (enc->libs.cuStreamCreate) {
        if (enc->libs.cuStreamCreate(&enc->cu_stream, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS) {
            enc->cu_stream = NULL;
        }
    }

    /* Open NVENC session */
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sess;
    memset(&sess, 0, sizeof(sess));
    sess.version    = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    sess.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    sess.device     = enc->cu_ctx;
    sess.apiVersion = NVENCAPI_VERSION;

    NVENCSTATUS st = enc->libs.fn.nvEncOpenEncodeSessionEx(&sess, &enc->nv_enc);
    if (st != NV_ENC_SUCCESS || !enc->nv_enc) {
        fprintf(stderr, "[nvenc] nvEncOpenEncodeSessionEx failed: %d\n", (int)st);
        tr_nvenc_destroy(enc);
        return NULL;
    }

    NV_ENC_GUID codec_guid = (cfg->codec == TR_CODEC_AV1)
        ? NV_ENC_CODEC_AV1_GUID
        : (cfg->codec == TR_CODEC_HEVC)
            ? NV_ENC_CODEC_HEVC_GUID
            : NV_ENC_CODEC_H264_GUID;

    if (!tr_nvenc_codec_guid_supported(&enc->libs, enc->nv_enc, &codec_guid)) {
        fprintf(stderr, "[nvenc] requested codec (%s) not supported by GPU\n", enc->backend_tag);
        tr_nvenc_destroy(enc);
        return NULL;
    }

    /* Fetch preset config according to profile/preset override (always fallback down to P1) */
    NV_ENC_GUID preset_candidates[7];
    int n_presets = select_nvenc_presets(enc->width, enc->height, enc->fps,
                                         enc->profile, enc->preset, preset_candidates);
    NV_ENC_TUNING_INFO tuning_candidates[2];
    int n_tunings = 0;
    if (enc->profile == TR_STREAM_PROFILE_QUALITY) {
        tuning_candidates[n_tunings++] = NV_ENC_TUNING_INFO_LOW_LATENCY;
    }
    tuning_candidates[n_tunings++] = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;

    NV_ENC_GUID preset_guid = preset_candidates[0];
    NV_ENC_TUNING_INFO tuning_info = tuning_candidates[0];
    NV_ENC_PRESET_CONFIG preset_cfg;
    st = NV_ENC_ERR_GENERIC;
    for (int ti = 0; ti < n_tunings && st != NV_ENC_SUCCESS; ++ti) {
        tuning_info = tuning_candidates[ti];
        for (int pi = 0; pi < n_presets; ++pi) {
            preset_guid = preset_candidates[pi];
            memset(&preset_cfg, 0, sizeof(preset_cfg));
            preset_cfg.version           = NV_ENC_PRESET_CONFIG_VER;
            preset_cfg.presetCfg.version = NV_ENC_CONFIG_VER;
            st = enc->libs.fn.nvEncGetEncodePresetConfigEx(
                enc->nv_enc, codec_guid, preset_guid, tuning_info, &preset_cfg);
            if (st == NV_ENC_SUCCESS) break;
        }
    }
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncGetEncodePresetConfigEx failed: %d\n", (int)st);
        tr_nvenc_destroy(enc);
        return NULL;
    }

    enc->enc_cfg                  = preset_cfg.presetCfg;
    enc->enc_cfg.version          = NV_ENC_CONFIG_VER;
    enc->enc_cfg.gopLength        = NVENC_INFINITE_GOPLENGTH;
    enc->enc_cfg.frameIntervalP   = 1; /* 0 B-frames (IPP) */
    enc->enc_cfg.frameFieldMode   = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;

    /* Rate control: zero-reorder-delay CBR tuned for profile */
    enc->enc_cfg.rcParams.version         = NV_ENC_RC_PARAMS_VER;
    enc->enc_cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    set_rate(&enc->enc_cfg.rcParams, enc->bitrate_bps, enc->profile);
    enc->enc_cfg.rcParams.zeroReorderDelay = 1;
    enc->enc_cfg.rcParams.enableLookahead  = 0;
    if (enc->profile == TR_STREAM_PROFILE_GAMING) {
        enc->enc_cfg.rcParams.multiPass             = NV_ENC_MULTI_PASS_DISABLED;
        enc->enc_cfg.rcParams.enableAQ              = 0;
        enc->enc_cfg.rcParams.aqStrength            = 0;
        enc->enc_cfg.rcParams.lowDelayKeyFrameScale = 1;
    } else if (enc->profile == TR_STREAM_PROFILE_QUALITY) {
        enc->enc_cfg.rcParams.multiPass             = NV_ENC_TWO_PASS_FULL_RESOLUTION;
        enc->enc_cfg.rcParams.enableAQ              = 1;
        enc->enc_cfg.rcParams.aqStrength            = 10;
        enc->enc_cfg.rcParams.lowDelayKeyFrameScale = 3;
    } else {
        enc->enc_cfg.rcParams.multiPass             = NV_ENC_TWO_PASS_QUARTER_RESOLUTION;
        enc->enc_cfg.rcParams.enableAQ              = 1;
        enc->enc_cfg.rcParams.aqStrength            = 8;
        enc->enc_cfg.rcParams.lowDelayKeyFrameScale = 2;
    }

    if (cfg->codec == TR_CODEC_AV1) {
        enc->enc_cfg.profileGUID = NV_ENC_AV1_PROFILE_MAIN_GUID;
        NV_ENC_CONFIG_AV1 *av1 = &enc->enc_cfg.encodeCodecConfig.av1Config;
        av1->level                    = NV_ENC_LEVEL_AV1_AUTOSELECT;
        av1->tier                     = (enc->bitrate_bps > 100000000U) ? 1 : 0;
        av1->outputAnnexBFormat       = 0; /* raw OBU stream with size fields for RTP packetizer */
        av1->disableSeqHdr            = 0;
        av1->repeatSeqHdr             = 1;
        av1->chromaFormatIDC          = 1; /* YUV 4:2:0 */
        av1->inputPixelBitDepthMinus8 = 0;
        av1->pixelBitDepthMinus8      = 0;
        av1->idrPeriod                = NVENC_INFINITE_GOPLENGTH;
        av1->colorPrimaries           = 1; /* BT.709 */
        av1->transferCharacteristics  = 13; /* sRGB */
        av1->matrixCoefficients       = 1; /* BT.709 */
        av1->colorRange               = 0;
    } else if (cfg->codec == TR_CODEC_HEVC) {
        enc->enc_cfg.profileGUID = cfg->hdr ? NV_ENC_HEVC_PROFILE_MAIN10_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
        NV_ENC_CONFIG_HEVC *hevc = &enc->enc_cfg.encodeCodecConfig.hevcConfig;
        hevc->level               = NV_ENC_LEVEL_AUTOSELECT;
        hevc->idrPeriod           = NVENC_INFINITE_GOPLENGTH;
        hevc->repeatSPSPPS        = 1;
        hevc->disableSPSPPS       = 0;
        hevc->chromaFormatIDC     = 1; /* YUV 4:2:0 */
        hevc->pixelBitDepthMinus8 = cfg->hdr ? 2 : 0;
        hevc->sliceMode           = 0;
        hevc->sliceModeData       = 0;
        hevc->hevcVUIParameters.videoSignalTypePresentFlag   = 1;
        hevc->hevcVUIParameters.videoFormat                  = 5;
        hevc->hevcVUIParameters.videoFullRangeFlag           = 0;
        hevc->hevcVUIParameters.colourDescriptionPresentFlag = 1;
        hevc->hevcVUIParameters.colourPrimaries              = cfg->hdr ? 9 : 1;
        hevc->hevcVUIParameters.transferCharacteristics      = cfg->hdr ? 16 : 13;
        hevc->hevcVUIParameters.colourMatrix                 = cfg->hdr ? 9 : 1;
        hevc->hevcVUIParameters.bitstreamRestrictionFlag     = 1;
    } else {
        if (cfg->h264_profile_idc == 66) {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_BASELINE_GUID;
        } else if (cfg->h264_profile_idc == 77) {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_MAIN_GUID;
        } else if (cfg->h264_profile_idc == 100 && (cfg->h264_profile_iop & 0x80U)) {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_CONSTRAINED_HIGH_GUID;
        } else {
            enc->enc_cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        }

        NV_ENC_CONFIG_H264 *h264 = &enc->enc_cfg.encodeCodecConfig.h264Config;
        h264->level             = NV_ENC_LEVEL_AUTOSELECT;
        h264->idrPeriod         = NVENC_INFINITE_GOPLENGTH;
        h264->repeatSPSPPS      = 1;
        h264->disableSPSPPS     = 0;
        h264->chromaFormatIDC   = 1; /* YUV 4:2:0 */
        h264->sliceMode         = 0;
        h264->sliceModeData     = 0;
        h264->entropyCodingMode = (cfg->h264_profile_idc == 66)
            ? NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC
            : NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
        h264->h264VUIParameters.videoSignalTypePresentFlag   = 1;
        h264->h264VUIParameters.videoFormat                  = 5;
        h264->h264VUIParameters.videoFullRangeFlag           = 0;
        h264->h264VUIParameters.colourDescriptionPresentFlag = 1;
        h264->h264VUIParameters.colourPrimaries              = 1; /* BT.709 */
        h264->h264VUIParameters.transferCharacteristics      = 13; /* sRGB */
        h264->h264VUIParameters.colourMatrix                 = 1; /* BT.709 */
        h264->h264VUIParameters.bitstreamRestrictionFlag     = 1;
    }

    memset(&enc->init_params, 0, sizeof(enc->init_params));
    enc->init_params.version           = NV_ENC_INITIALIZE_PARAMS_VER;
    enc->init_params.encodeGUID        = codec_guid;
    enc->init_params.presetGUID        = preset_guid;
    enc->init_params.encodeWidth       = enc->width;
    enc->init_params.encodeHeight      = enc->height;
    enc->init_params.darWidth          = enc->width;
    enc->init_params.darHeight         = enc->height;
    enc->init_params.frameRateNum      = enc->fps;
    enc->init_params.frameRateDen      = 1;
    enc->init_params.enableEncodeAsync = 0;
    enc->init_params.enablePTD         = 1;
    enc->init_params.encodeConfig      = &enc->enc_cfg;
    enc->init_params.maxEncodeWidth    = enc->width;
    enc->init_params.maxEncodeHeight   = enc->height;
    enc->init_params.tuningInfo        = tuning_info;

    st = enc->libs.fn.nvEncInitializeEncoder(enc->nv_enc, &enc->init_params);
    if (st != NV_ENC_SUCCESS &&
        enc->enc_cfg.rcParams.multiPass == NV_ENC_TWO_PASS_FULL_RESOLUTION) {
        enc->enc_cfg.rcParams.multiPass = NV_ENC_TWO_PASS_QUARTER_RESOLUTION;
        st = enc->libs.fn.nvEncInitializeEncoder(enc->nv_enc, &enc->init_params);
    }
    if (st != NV_ENC_SUCCESS &&
        (enc->enc_cfg.rcParams.enableAQ || enc->enc_cfg.rcParams.multiPass != NV_ENC_MULTI_PASS_DISABLED)) {
        enc->enc_cfg.rcParams.enableAQ = 0;
        enc->enc_cfg.rcParams.aqStrength = 0;
        enc->enc_cfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
        st = enc->libs.fn.nvEncInitializeEncoder(enc->nv_enc, &enc->init_params);
    }
    if (st != NV_ENC_SUCCESS &&
        enc->init_params.tuningInfo != NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY) {
        enc->init_params.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        st = enc->libs.fn.nvEncInitializeEncoder(enc->nv_enc, &enc->init_params);
    }
    if (st != NV_ENC_SUCCESS && cfg->codec == TR_CODEC_AV1 &&
        enc->enc_cfg.encodeCodecConfig.av1Config.tier != 0) {
        enc->enc_cfg.encodeCodecConfig.av1Config.tier = 0;
        st = enc->libs.fn.nvEncInitializeEncoder(enc->nv_enc, &enc->init_params);
    }
    if (st != NV_ENC_SUCCESS) {
        const char *err = enc->libs.fn.nvEncGetLastErrorString
            ? enc->libs.fn.nvEncGetLastErrorString(enc->nv_enc)
            : "unknown";
        fprintf(stderr, "[nvenc] nvEncInitializeEncoder failed: %d (%s)\n", (int)st, err ? err : "");
        tr_nvenc_destroy(enc);
        return NULL;
    }

    if (enc->cu_stream && enc->libs.fn.nvEncSetIOCudaStreams) {
        NVENCSTATUS sst = enc->libs.fn.nvEncSetIOCudaStreams(
            enc->nv_enc, &enc->cu_stream, &enc->cu_stream);
        if (sst != NV_ENC_SUCCESS) {
            fprintf(stderr, "[nvenc] nvEncSetIOCudaStreams failed: %d\n", (int)sst);
        }
    }

    /* Create EGL/GL DMA-BUF helper before allocating/registering input so frame 0 uses exact format. */
    enc->dmabuf = tr_nvenc_dmabuf_create(&enc->libs, enc->width, enc->height, cfg->hdr);

    NV_ENC_BUFFER_FORMAT init_fmt = cfg->hdr
        ? (enc->dmabuf ? NV_ENC_BUFFER_FORMAT_ABGR10 : NV_ENC_BUFFER_FORMAT_YUV420_10BIT)
        : (enc->dmabuf ? NV_ENC_BUFFER_FORMAT_ABGR : NV_ENC_BUFFER_FORMAT_ARGB);

    if (ensure_cuda_input(enc, init_fmt) != 0) {
        tr_nvenc_destroy(enc);
        return NULL;
    }

    NV_ENC_CREATE_BITSTREAM_BUFFER bs;
    memset(&bs, 0, sizeof(bs));
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    st = enc->libs.fn.nvEncCreateBitstreamBuffer(enc->nv_enc, &bs);
    if (st != NV_ENC_SUCCESS || !bs.bitstreamBuffer) {
        fprintf(stderr, "[nvenc] nvEncCreateBitstreamBuffer failed: %d\n", (int)st);
        tr_nvenc_destroy(enc);
        return NULL;
    }
    enc->bitstream_buf = bs.bitstreamBuffer;

    if (cfg->hdr) {
        enc->scale_buf_size = (size_t)enc->width * enc->height * 3U;
        enc->scale_buf = malloc(enc->scale_buf_size);
        if (!enc->scale_buf) { tr_nvenc_destroy(enc); return NULL; }
    }
    /* Pop CUDA context from creating thread */
    CUcontext popped = NULL;
    enc->libs.cuCtxPopCurrent(&popped);
    return enc;
}

static void scale_rgb32_bilinear(const uint8_t *src, uint32_t src_stride,
                                 uint32_t src_w, uint32_t src_h,
                                 uint8_t *dst, uint32_t dst_w, uint32_t dst_h) {
    for (uint32_t dy = 0; dy < dst_h; ++dy) {
        int64_t num_y = (2LL * (int64_t)dy + 1) * (int64_t)src_h - (int64_t)dst_h;
        if (num_y < 0) num_y = 0;
        int64_t max_y = 2LL * (int64_t)(src_h - 1U) * (int64_t)dst_h;
        if (num_y > max_y) num_y = max_y;
        int64_t pos_y = (num_y << 8) / (2LL * (int64_t)dst_h);
        uint32_t y0 = (uint32_t)(pos_y >> 8);
        uint32_t y1 = (y0 + 1U < src_h) ? (y0 + 1U) : (src_h - 1U);
        int wy = (int)(pos_y & 0xFF);
        int inv_wy = 256 - wy;

        const uint8_t *row0 = src + (size_t)y0 * src_stride;
        const uint8_t *row1 = src + (size_t)y1 * src_stride;
        uint8_t *out_row = dst + (size_t)dy * (size_t)dst_w * 4U;

        for (uint32_t dx = 0; dx < dst_w; ++dx) {
            int64_t num_x = (2LL * (int64_t)dx + 1) * (int64_t)src_w - (int64_t)dst_w;
            if (num_x < 0) num_x = 0;
            int64_t max_x = 2LL * (int64_t)(src_w - 1U) * (int64_t)dst_w;
            if (num_x > max_x) num_x = max_x;
            int64_t pos_x = (num_x << 8) / (2LL * (int64_t)dst_w);
            uint32_t x0 = (uint32_t)(pos_x >> 8);
            uint32_t x1 = (x0 + 1U < src_w) ? (x0 + 1U) : (src_w - 1U);
            int wx = (int)(pos_x & 0xFF);
            int inv_wx = 256 - wx;

            const uint8_t *p00 = row0 + (size_t)x0 * 4U;
            const uint8_t *p01 = row0 + (size_t)x1 * 4U;
            const uint8_t *p10 = row1 + (size_t)x0 * 4U;
            const uint8_t *p11 = row1 + (size_t)x1 * 4U;
            uint8_t *out = out_row + (size_t)dx * 4U;
            for (int c = 0; c < 3; ++c) {
                int top = p00[c] * inv_wx + p01[c] * wx;
                int bot = p10[c] * inv_wx + p11[c] * wx;
                out[c] = (uint8_t)((top * inv_wy + bot * wy + 32768) >> 16);
            }
            out[3] = 255;
        }
    }
}

static NVENCSTATUS reconfigure(tr_nvenc_ctx_t *enc, uint32_t fps, uint32_t bitrate_bps) {
    set_rate(&enc->enc_cfg.rcParams, bitrate_bps, enc->profile);
    NV_ENC_RECONFIGURE_PARAMS reconf = {0};
    reconf.version = NV_ENC_RECONFIGURE_PARAMS_VER;
    reconf.reInitEncodeParams = enc->init_params;
    reconf.reInitEncodeParams.frameRateNum = fps;
    reconf.reInitEncodeParams.encodeConfig = &enc->enc_cfg;
    NVENCSTATUS st = enc->libs.fn.nvEncReconfigureEncoder(enc->nv_enc, &reconf);
    if (st == NV_ENC_SUCCESS) {
        enc->init_params.frameRateNum = fps;
        enc->bitrate_bps = bitrate_bps;
    }
    return st;
}

int tr_nvenc_encode(void *ctx_ptr, const tr_frame_t *frame, bool force_idr) {
    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)ctx_ptr;
    if (!enc || !frame || frame->width == 0 || frame->height == 0) {
        return -1;
    }
    if (frame->is_dmabuf) {
        if (!enc->dmabuf) return -1;
    } else if (!frame->shm_data) {
        return -1;
    }

    pthread_mutex_lock(&enc->lock);
    if (enc->libs.cuCtxPushCurrent(enc->cu_ctx) != CUDA_SUCCESS) {
        pthread_mutex_unlock(&enc->lock);
        return -1;
    }

    int rc = -1;
    NV_ENC_INPUT_PTR mapped_input = NULL;
    bool bs_locked = false;

    bool hdr_abgr10_shm = enc->hdr && !frame->is_dmabuf && frame->hdr &&
        (frame->drm_format == TR_DRM_FORMAT_ABGR2101010 ||
         frame->drm_format == TR_DRM_FORMAT_XBGR2101010) &&
        frame->width == enc->width && frame->height == enc->height && !frame->y_invert;

    NV_ENC_BUFFER_FORMAT want_fmt = enc->hdr
        ? ((frame->is_dmabuf || hdr_abgr10_shm)
               ? NV_ENC_BUFFER_FORMAT_ABGR10
               : NV_ENC_BUFFER_FORMAT_YUV420_10BIT)
        : (frame->is_dmabuf
               ? NV_ENC_BUFFER_FORMAT_ABGR /* GL_RGBA8 blit outputs [R,G,B,A] */
               : ((frame->drm_format == TR_DRM_FORMAT_ABGR8888 ||
                   frame->drm_format == TR_DRM_FORMAT_XBGR8888)
                      ? NV_ENC_BUFFER_FORMAT_ABGR
                      : NV_ENC_BUFFER_FORMAT_ARGB));

    if (ensure_cuda_input(enc, want_fmt) != 0) {
        goto done;
    }

    double t0 = mono_ms();

    if (enc->codec != TR_CODEC_H264 && !enc->hdr && enc->profile != TR_STREAM_PROFILE_GAMING) {
        uint32_t fps = force_idr ? enc->fps : tr_refresh_fps(frame->settle_step, enc->fps);
        if (fps != enc->init_params.frameRateNum) reconfigure(enc, fps, enc->bitrate_bps);
    }

    const uint8_t *upload_ptr = frame->shm_data;
    size_t upload_pitch = frame->stride ? (size_t)frame->stride : (size_t)frame->width * 4U;
    bool gpu_scaled = false;
    if (frame->is_dmabuf) {
        if (tr_nvenc_dmabuf_upload(enc, frame) != 0) {
            goto done;
        }
        gpu_scaled = true;
    } else if (hdr_abgr10_shm) {
        upload_ptr = frame->shm_data;
        upload_pitch = frame->stride ? (size_t)frame->stride : (size_t)frame->width * 4U;
    } else if (enc->hdr) {
        if (!frame->hdr || !tr_hdr10_to_p010(frame, enc->width, enc->height,
            enc->scale_buf, enc->width * 2U,
            enc->scale_buf + (size_t)enc->width * enc->height * 2U, enc->width * 2U)) goto done;
        upload_ptr = enc->scale_buf;
        upload_pitch = enc->width * 2U;
    } else if (frame->hdr) { goto done;
    } else if (frame->width != enc->width || frame->height != enc->height) {
        if (tr_nvenc_scale_gpu(enc, frame, upload_pitch) == 0) {
            gpu_scaled = true;
        } else {
            size_t need = (size_t)enc->width * (size_t)enc->height * 4U;
            if (enc->scale_buf_size < need) {
                uint8_t *buf = (uint8_t *)realloc(enc->scale_buf, need);
                if (!buf) {
                    goto done;
                }
                enc->scale_buf = buf;
                enc->scale_buf_size = need;
            }
            scale_rgb32_bilinear(frame->shm_data, (uint32_t)upload_pitch,
                                 frame->width, frame->height,
                                 enc->scale_buf, enc->width, enc->height);
            upload_ptr = enc->scale_buf;
            upload_pitch = (size_t)enc->width * 4U;
        }
    }

    if (!gpu_scaled) {
        CUDA_MEMCPY2D cp;
        memset(&cp, 0, sizeof(cp));
        cp.srcMemoryType = CU_MEMORYTYPE_HOST;
        cp.srcHost       = upload_ptr;
        cp.srcPitch      = upload_pitch;
        cp.dstMemoryType = CU_MEMORYTYPE_DEVICE;
        cp.dstDevice     = enc->cu_buf;
        cp.dstPitch      = enc->cu_pitch;
        bool is_p010 = (enc->buf_fmt == NV_ENC_BUFFER_FORMAT_YUV420_10BIT);
        cp.WidthInBytes  = (size_t)enc->width * (is_p010 ? 2U : 4U);
        cp.Height        = is_p010 ? ((size_t)enc->height * 3U) / 2U : (size_t)enc->height;

        CUresult cu_rc = enc->libs.cuMemcpy2DAsync
            ? enc->libs.cuMemcpy2DAsync(&cp, enc->cu_stream)
            : enc->libs.cuMemcpy2D(&cp);
        if (cu_rc != CUDA_SUCCESS) {
            fprintf(stderr, "[nvenc] cuMemcpy2D failed: %d\n", (int)cu_rc);
            goto done;
        }
    }

    /* Map CUDA device resource for NVENC */
    NV_ENC_MAP_INPUT_RESOURCE map;
    memset(&map, 0, sizeof(map));
    map.version            = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = enc->reg_res;

    NVENCSTATUS st = enc->libs.fn.nvEncMapInputResource(enc->nv_enc, &map);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncMapInputResource failed: %d\n", (int)st);
        goto done;
    }
    mapped_input = map.mappedResource;

    /* Encode picture */
    NV_ENC_PIC_PARAMS pic;
    memset(&pic, 0, sizeof(pic));
    pic.version         = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth      = enc->width;
    pic.inputHeight     = enc->height;
    pic.inputPitch      = (uint32_t)enc->cu_pitch;
    pic.inputBuffer     = mapped_input;
    pic.outputBitstream = enc->bitstream_buf;
    pic.bufferFmt       = map.mappedBufferFmt;
    pic.pictureStruct   = NV_ENC_PIC_STRUCT_FRAME;
    pic.inputTimeStamp  = (uint64_t)frame->pts_us;
    pic.frameIdx        = enc->frame_idx++;

    if (force_idr || enc->first_frame) {
        pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    }

    st = enc->libs.fn.nvEncEncodePicture(enc->nv_enc, &pic);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncEncodePicture failed: %d\n", (int)st);
        goto done;
    }
    enc->first_frame = false;

    /* Lock and emit Annex-B bitstream */
    NV_ENC_LOCK_BITSTREAM lock;
    memset(&lock, 0, sizeof(lock));
    lock.version         = NV_ENC_LOCK_BITSTREAM_VER;
    lock.outputBitstream = enc->bitstream_buf;

    st = enc->libs.fn.nvEncLockBitstream(enc->nv_enc, &lock);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncLockBitstream failed: %d\n", (int)st);
        goto done;
    }
    bs_locked = true;

    double encode_ms = mono_ms() - t0;

    if (lock.bitstreamBufferPtr && lock.bitstreamSizeInBytes > 0) {
        tr_encoded_pkt_t pkt;
        pkt.data        = (const uint8_t *)lock.bitstreamBufferPtr;
        pkt.size        = (size_t)lock.bitstreamSizeInBytes;
        pkt.pts_us      = frame->pts_us;
        pkt.is_keyframe = (lock.pictureType == NV_ENC_PIC_TYPE_IDR ||
                           lock.pictureType == NV_ENC_PIC_TYPE_I);
        pkt.encode_ms   = encode_ms;
        enc->on_pkt(&pkt, enc->userdata);
    }

    rc = 0;

done:
    if (bs_locked) {
        enc->libs.fn.nvEncUnlockBitstream(enc->nv_enc, enc->bitstream_buf);
    }
    if (mapped_input) {
        enc->libs.fn.nvEncUnmapInputResource(enc->nv_enc, mapped_input);
    }
    CUcontext popped = NULL;
    enc->libs.cuCtxPopCurrent(&popped);
    pthread_mutex_unlock(&enc->lock);
    return rc;
}

int tr_nvenc_set_bitrate(void *ctx_ptr, uint32_t bitrate_bps) {
    tr_nvenc_ctx_t *enc = (tr_nvenc_ctx_t *)ctx_ptr;
    if (!enc || bitrate_bps == 0) {
        return -1;
    }

    pthread_mutex_lock(&enc->lock);
    if (bitrate_bps == enc->bitrate_bps) {
        pthread_mutex_unlock(&enc->lock);
        return 0;
    }

    if (enc->libs.cuCtxPushCurrent(enc->cu_ctx) != CUDA_SUCCESS) {
        pthread_mutex_unlock(&enc->lock);
        return -1;
    }

    NVENCSTATUS st = reconfigure(enc, enc->init_params.frameRateNum, bitrate_bps);
    if (st != NV_ENC_SUCCESS) {
        fprintf(stderr, "[nvenc] nvEncReconfigureEncoder(%u bps) failed: %d\n",
                bitrate_bps, (int)st);
    }

    CUcontext popped = NULL;
    enc->libs.cuCtxPopCurrent(&popped);
    pthread_mutex_unlock(&enc->lock);
    return st == NV_ENC_SUCCESS ? 0 : -1;
}

const char *tr_nvenc_backend_name(const void *ctx_ptr) {
    const tr_nvenc_ctx_t *enc = (const tr_nvenc_ctx_t *)ctx_ptr;
    return enc ? enc->backend_tag : "nvenc";
}
