#pragma once

#include "tr_capture.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_CODEC_H264 = 0,
    TR_CODEC_HEVC = 1,
    TR_CODEC_AV1  = 2,
} tr_codec_t;

typedef enum {
    TR_ENCODER_BACKEND_AUTO  = 0,
    TR_ENCODER_BACKEND_NVENC = 1,
    TR_ENCODER_BACKEND_VAAPI = 2,
    TR_ENCODER_BACKEND_SW    = 3,
} tr_encoder_backend_t;

typedef enum {
    TR_STREAM_PROFILE_AUTO    = 0,
    TR_STREAM_PROFILE_GAMING  = 1,
    TR_STREAM_PROFILE_QUALITY = 2,
    TR_STREAM_PROFILE_SAVER   = 3,
} tr_stream_profile_t;

typedef enum {
    TR_ENCODER_PRESET_AUTO = 0,
    TR_ENCODER_PRESET_P1   = 1,
    TR_ENCODER_PRESET_P2   = 2,
    TR_ENCODER_PRESET_P3   = 3,
    TR_ENCODER_PRESET_P4   = 4,
    TR_ENCODER_PRESET_P5   = 5,
    TR_ENCODER_PRESET_P6   = 6,
    TR_ENCODER_PRESET_P7   = 7,
} tr_encoder_preset_t;

typedef struct {
    tr_codec_t codec;
    bool hdr;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t bitrate_bps;
    uint8_t h264_profile_idc; /* 66=Baseline, 77=Main, 100=High */
    uint8_t h264_profile_iop; /* bit 0x80 = constraint_set1_flag */
    int preferred_render_idx; /* >= 128 for /dev/dri/renderD<N>, 0 = auto */
    tr_encoder_backend_t preferred_backend;
    tr_stream_profile_t profile;
    tr_encoder_preset_t preset;
} tr_encoder_cfg_t;

typedef struct {
    const uint8_t *data;      /* Annex-B NAL bitstream */
    size_t size;
    int64_t pts_us;
    bool is_keyframe;
    double encode_ms;
} tr_encoded_pkt_t;

typedef void (*tr_packet_cb)(const tr_encoded_pkt_t *pkt, void *userdata);

typedef struct tr_encoder tr_encoder_t;

/* Create video encoder (auto-selects NVENC, VA-API, or software H.264 fallback). */
tr_encoder_t *tr_encoder_create(const tr_encoder_cfg_t *cfg,
                                tr_packet_cb on_pkt, void *userdata);

/* Encode one captured frame (DMA-BUF or SHM XRGB/ARGB). Returns 0 on success. */
int tr_encoder_encode(tr_encoder_t *enc, const tr_frame_t *frame, bool force_idr);

/* Update target bitrate dynamically (called from TailRTC BWE callback). Returns 0 on success. */
int tr_encoder_set_bitrate(tr_encoder_t *enc, uint32_t bitrate_bps);

/* Human-readable backend tag for diagnostics ("nvenc_h264", "vaapi_h264", "sw_x264", "sw_openh264"). */
const char *tr_encoder_backend_name(const tr_encoder_t *enc);

/* Active codec currently produced by the encoder instance. */
tr_codec_t tr_encoder_codec(const tr_encoder_t *enc);

/* Probe whether a hardware HEVC/AV1 encoder is available on this machine. */
bool tr_encoder_supports_hevc(void);
bool tr_encoder_supports_av1(void);
bool tr_encoder_supports_hdr10(void);
bool tr_encoder_supports_dmabuf(tr_codec_t codec, bool hdr);
bool tr_encoder_supports_dmabuf_for_backend(tr_encoder_backend_t backend, tr_codec_t codec, bool hdr);

typedef struct {
    const char *backend; /* "nvenc", "vaapi", "sw_h264", or "none" */
    bool h264;
    bool hevc;
    bool av1;
    char vendor[64];
} tr_encoder_probe_t;

typedef struct {
    bool nvenc;
    bool nvenc_h264;
    bool nvenc_hevc;
    bool nvenc_av1;
    bool vaapi;
    bool vaapi_h264;
    bool vaapi_hevc;
    bool sw;
    bool sw_h264;
} tr_encoder_backends_t;

/* Probe available encoder backend, codecs, and driver/library vendor. */
void tr_encoder_probe(tr_encoder_probe_t *out);

/* Probe every encoder backend available on this host. */
void tr_encoder_probe_backends(tr_encoder_backends_t *out);

void tr_encoder_destroy(tr_encoder_t *enc);

#ifdef __cplusplus
}
#endif
