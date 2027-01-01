#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_encoder.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define TR_ENCODER_SHM_FAIL_THRESHOLD 3u

/* NVENC backend entrypoints (tr_encoder_nvenc.c) */
extern void *tr_nvenc_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
extern int tr_nvenc_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
extern int tr_nvenc_set_bitrate(void *ctx, uint32_t bitrate_bps);
extern const char *tr_nvenc_backend_name(const void *ctx);
extern void tr_nvenc_destroy(void *ctx);
extern bool tr_nvenc_supports_hevc(void);
extern bool tr_nvenc_supports_av1(void);
extern bool tr_nvenc_supports_codec(tr_codec_t codec);
extern bool tr_nvenc_supports_dmabuf(tr_codec_t codec, bool hdr);
extern bool tr_nvenc_probe(bool *has_h264, bool *has_hevc, bool *has_av1);

#ifdef TAILREMOTE_HAS_VAAPI
/* VA-API backend entrypoints */
extern void *tr_vaapi_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
extern int tr_vaapi_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
extern int tr_vaapi_set_bitrate(void *ctx, uint32_t bitrate_bps);
extern const char *tr_vaapi_backend_name(const void *ctx);
extern void tr_vaapi_destroy(void *ctx);
extern bool tr_vaapi_supports_hevc(void);
extern bool tr_vaapi_supports_dmabuf(tr_codec_t codec, bool hdr);
extern bool tr_vaapi_probe(bool *has_h264, bool *has_hevc, char *vendor_out, size_t vendor_cap);
#endif

/* Software H.264 backend entrypoints (tr_encoder_sw.c) */
extern void *tr_sw_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
extern int tr_sw_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
extern int tr_sw_set_bitrate(void *ctx, uint32_t bitrate_bps);
extern const char *tr_sw_backend_name(const void *ctx);
extern void tr_sw_destroy(void *ctx);
extern bool tr_sw_supports_hevc(void);
extern bool tr_sw_probe(bool *has_h264, bool *has_hevc, char *vendor_out, size_t vendor_cap);

typedef struct tr_encoder_ops {
    tr_encoder_backend_t kind;
    void *(*create)(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
    int (*encode)(void *ctx, const tr_frame_t *frame, bool force_idr);
    int (*set_bitrate)(void *ctx, uint32_t bitrate_bps);
    const char *(*backend_name)(const void *ctx);
    void (*destroy)(void *ctx);
    bool (*supports_hevc)(void);
} tr_encoder_ops_t;

static const tr_encoder_ops_t k_nvenc_ops = {
    .kind          = TR_ENCODER_BACKEND_NVENC,
    .create        = tr_nvenc_create,
    .encode        = tr_nvenc_encode,
    .set_bitrate   = tr_nvenc_set_bitrate,
    .backend_name  = tr_nvenc_backend_name,
    .destroy       = tr_nvenc_destroy,
    .supports_hevc = tr_nvenc_supports_hevc,
};

#ifdef TAILREMOTE_HAS_VAAPI
static const tr_encoder_ops_t k_vaapi_ops = {
    .kind          = TR_ENCODER_BACKEND_VAAPI,
    .create        = tr_vaapi_create,
    .encode        = tr_vaapi_encode,
    .set_bitrate   = tr_vaapi_set_bitrate,
    .backend_name  = tr_vaapi_backend_name,
    .destroy       = tr_vaapi_destroy,
    .supports_hevc = tr_vaapi_supports_hevc,
};
#endif

static const tr_encoder_ops_t k_sw_ops = {
    .kind          = TR_ENCODER_BACKEND_SW,
    .create        = tr_sw_create,
    .encode        = tr_sw_encode,
    .set_bitrate   = tr_sw_set_bitrate,
    .backend_name  = tr_sw_backend_name,
    .destroy       = tr_sw_destroy,
    .supports_hevc = tr_sw_supports_hevc,
};

static const tr_encoder_ops_t *const k_backends[] = {
    &k_nvenc_ops,
#ifdef TAILREMOTE_HAS_VAAPI
    &k_vaapi_ops,
#endif
    &k_sw_ops,
};

static atomic_bool g_hevc_runtime_disabled = false;
static atomic_bool g_av1_runtime_disabled = false;

struct tr_encoder {
    const tr_encoder_ops_t *ops;
    void                   *impl;
    size_t                  backend_idx;
    tr_encoder_cfg_t        cfg;
    tr_packet_cb            on_pkt;
    void                   *userdata;
    uint32_t                consecutive_shm_failures;
};

static bool try_fallback_backend(tr_encoder_t *enc) {
    size_t count = sizeof(k_backends) / sizeof(k_backends[0]);
    if (!enc || enc->backend_idx + 1 >= count) {
        return false;
    }

    for (size_t i = enc->backend_idx + 1; i < count; i++) {
        void *next_impl = k_backends[i]->create(&enc->cfg, enc->on_pkt, enc->userdata);
        if (next_impl) {
            enc->ops->destroy(enc->impl);
            enc->ops = k_backends[i];
            enc->impl = next_impl;
            enc->backend_idx = i;
            enc->consecutive_shm_failures = 0;
            return true;
        }
    }

    if ((enc->cfg.codec == TR_CODEC_HEVC || enc->cfg.codec == TR_CODEC_AV1) && !enc->cfg.hdr) {
        tr_codec_t prev_codec = enc->cfg.codec;
        tr_encoder_cfg_t h264_cfg = enc->cfg;
        h264_cfg.codec = TR_CODEC_H264;
        for (size_t i = enc->backend_idx + 1; i < count; i++) {
            void *next_impl = k_backends[i]->create(&h264_cfg, enc->on_pkt, enc->userdata);
            if (next_impl) {
                enc->ops->destroy(enc->impl);
                enc->ops = k_backends[i];
                enc->impl = next_impl;
                enc->backend_idx = i;
                enc->cfg = h264_cfg;
                enc->consecutive_shm_failures = 0;
                if (prev_codec == TR_CODEC_AV1) atomic_store(&g_av1_runtime_disabled, true);
                else atomic_store(&g_hevc_runtime_disabled, true);
                return true;
            }
        }
    }

    return false;
}

tr_encoder_t *tr_encoder_create(const tr_encoder_cfg_t *cfg,
                                tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt) {
        return NULL;
    }

    size_t count = sizeof(k_backends) / sizeof(k_backends[0]);
    size_t tried = SIZE_MAX;
    if (cfg->preferred_backend != TR_ENCODER_BACKEND_AUTO) {
        for (size_t i = 0; i < count; i++) {
            if (k_backends[i]->kind != cfg->preferred_backend) continue;
            tried = i;
            void *impl = k_backends[i]->create(cfg, on_pkt, userdata);
            if (impl) {
                tr_encoder_t *enc = (tr_encoder_t *)calloc(1, sizeof(*enc));
                if (!enc) {
                    k_backends[i]->destroy(impl);
                    return NULL;
                }
                enc->ops         = k_backends[i];
                enc->impl        = impl;
                enc->backend_idx = i;
                enc->cfg         = *cfg;
                enc->on_pkt      = on_pkt;
                enc->userdata    = userdata;
                return enc;
            }
            break;
        }
    }

    for (size_t i = 0; i < count; i++) {
        if (i == tried) continue;
        void *impl = k_backends[i]->create(cfg, on_pkt, userdata);
        if (impl) {
            tr_encoder_t *enc = (tr_encoder_t *)calloc(1, sizeof(*enc));
            if (!enc) {
                k_backends[i]->destroy(impl);
                return NULL;
            }
            enc->ops         = k_backends[i];
            enc->impl        = impl;
            enc->backend_idx = i;
            enc->cfg         = *cfg;
            enc->on_pkt      = on_pkt;
            enc->userdata    = userdata;
            return enc;
        }
    }
    return NULL;
}

int tr_encoder_encode(tr_encoder_t *enc, const tr_frame_t *frame, bool force_idr) {
    if (!enc || !enc->ops || !enc->impl) {
        return -1;
    }
    int rc = enc->ops->encode(enc->impl, frame, force_idr);
    if (rc == 0) {
        enc->consecutive_shm_failures = 0;
        return 0;
    }
    if (frame && !frame->is_dmabuf) {
        enc->consecutive_shm_failures++;
        if (enc->consecutive_shm_failures >= TR_ENCODER_SHM_FAIL_THRESHOLD &&
            try_fallback_backend(enc)) {
            rc = enc->ops->encode(enc->impl, frame, true);
            if (rc == 0) {
                enc->consecutive_shm_failures = 0;
            }
        }
    }
    return rc;
}

int tr_encoder_set_bitrate(tr_encoder_t *enc, uint32_t bitrate_bps) {
    if (!enc || !enc->ops || !enc->impl) {
        return -1;
    }
    if (enc->cfg.bitrate_bps == bitrate_bps) return 0;
    int rc = enc->ops->set_bitrate(enc->impl, bitrate_bps);
    if (rc == 0) enc->cfg.bitrate_bps = bitrate_bps;
    return rc;
}

const char *tr_encoder_backend_name(const tr_encoder_t *enc) {
    if (!enc || !enc->ops || !enc->impl) {
        return "none";
    }
    return enc->ops->backend_name(enc->impl);
}

tr_codec_t tr_encoder_codec(const tr_encoder_t *enc) {
    if (!enc) {
        return TR_CODEC_H264;
    }
    return enc->cfg.codec;
}

bool tr_encoder_supports_hevc(void) {
    if (atomic_load(&g_hevc_runtime_disabled)) {
        return false;
    }
    size_t count = sizeof(k_backends) / sizeof(k_backends[0]);
    for (size_t i = 0; i < count; i++) {
        if (k_backends[i]->supports_hevc && k_backends[i]->supports_hevc()) {
            return true;
        }
    }
    return false;
}

static pthread_once_t hdr_probe_once = PTHREAD_ONCE_INIT;
static bool hdr10_supported;

static void discard_probe_packet(const tr_encoded_pkt_t *pkt, void *userdata) {
    (void)pkt;
    (void)userdata;
}

static void probe_hdr10(void) {
    tr_encoder_cfg_t cfg = {.codec = TR_CODEC_HEVC, .hdr = true, .width = 1280,
        .height = 720, .fps = 30, .bitrate_bps = 4000000};
    tr_encoder_t *enc = tr_encoder_create(&cfg, discard_probe_packet, NULL);
    hdr10_supported = enc != NULL;
    tr_encoder_destroy(enc);
}

bool tr_encoder_supports_av1(void) {
    if (atomic_load(&g_av1_runtime_disabled)) {
        return false;
    }
    return tr_nvenc_supports_av1();
}

bool tr_encoder_supports_hdr10(void) {
    pthread_once(&hdr_probe_once, probe_hdr10);
    return hdr10_supported;
}

bool tr_encoder_supports_dmabuf(tr_codec_t codec, bool hdr) {
    if (hdr && codec != TR_CODEC_HEVC) {
        return false;
    }
    if (tr_nvenc_supports_codec(codec)) {
        return tr_nvenc_supports_dmabuf(codec, hdr);
    }
    if (codec == TR_CODEC_AV1) {
        return false;
    }
#ifdef TAILREMOTE_HAS_VAAPI
    return tr_vaapi_supports_dmabuf(codec, hdr);
#else
    return false;
#endif
}

bool tr_encoder_supports_dmabuf_for_backend(tr_encoder_backend_t backend, tr_codec_t codec, bool hdr) {
    if (backend == TR_ENCODER_BACKEND_AUTO) {
        return tr_encoder_supports_dmabuf(codec, hdr);
    }
    if (backend == TR_ENCODER_BACKEND_SW) {
        return false;
    }
    if (hdr && codec != TR_CODEC_HEVC) {
        return false;
    }
    if (backend == TR_ENCODER_BACKEND_NVENC) {
        return tr_nvenc_supports_codec(codec) && tr_nvenc_supports_dmabuf(codec, hdr);
    }
    if (backend == TR_ENCODER_BACKEND_VAAPI) {
        if (codec == TR_CODEC_AV1) {
            return false;
        }
#ifdef TAILREMOTE_HAS_VAAPI
        return tr_vaapi_supports_dmabuf(codec, hdr);
#else
        return false;
#endif
    }
    return false;
}

static tr_encoder_backends_t probe_backends_uncached(void) {
    tr_encoder_backends_t b;
    memset(&b, 0, sizeof(b));
    if (tr_nvenc_probe(&b.nvenc_h264, &b.nvenc_hevc, &b.nvenc_av1)) {
        b.nvenc = b.nvenc_h264 || b.nvenc_hevc || b.nvenc_av1;
    }
#ifdef TAILREMOTE_HAS_VAAPI
    char va_vendor[64] = {0};
    if (tr_vaapi_probe(&b.vaapi_h264, &b.vaapi_hevc, va_vendor, sizeof(va_vendor))) {
        b.vaapi = b.vaapi_h264 || b.vaapi_hevc;
    }
#endif
    char sw_vendor[64] = {0};
    bool sw_hevc = false;
    if (tr_sw_probe(&b.sw_h264, &sw_hevc, sw_vendor, sizeof(sw_vendor))) {
        b.sw = b.sw_h264;
    }
    return b;
}

#ifndef TR_SW_TEST_HOOKS
static pthread_once_t g_backends_probe_once = PTHREAD_ONCE_INIT;
static tr_encoder_backends_t g_backends_cached;

static void probe_backends_once(void) {
    g_backends_cached = probe_backends_uncached();
}
#endif

void tr_encoder_probe_backends(tr_encoder_backends_t *out) {
    if (!out) {
        return;
    }
#ifdef TR_SW_TEST_HOOKS
    *out = probe_backends_uncached();
#else
    pthread_once(&g_backends_probe_once, probe_backends_once);
    *out = g_backends_cached;
#endif
    if (atomic_load(&g_hevc_runtime_disabled)) {
        out->nvenc_hevc = false;
        out->vaapi_hevc = false;
    }
    if (atomic_load(&g_av1_runtime_disabled)) {
        out->nvenc_av1 = false;
    }
    out->nvenc = out->nvenc_h264 || out->nvenc_hevc || out->nvenc_av1;
    out->vaapi = out->vaapi_h264 || out->vaapi_hevc;
    out->sw = out->sw_h264;
}

void tr_encoder_probe(tr_encoder_probe_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->backend = "none";

    if (tr_nvenc_probe(&out->h264, &out->hevc, &out->av1)) {
        if (atomic_load(&g_hevc_runtime_disabled)) {
            out->hevc = false;
        }
        if (atomic_load(&g_av1_runtime_disabled)) {
            out->av1 = false;
        }
        out->backend = "nvenc";
        return;
    }
#ifdef TAILREMOTE_HAS_VAAPI
    if (tr_vaapi_probe(&out->h264, &out->hevc, out->vendor, sizeof(out->vendor))) {
        if (atomic_load(&g_hevc_runtime_disabled)) {
            out->hevc = false;
        }
        out->backend = "vaapi";
        return;
    }
#endif
    if (tr_sw_probe(&out->h264, &out->hevc, out->vendor, sizeof(out->vendor))) {
        out->backend = "sw_h264";
        return;
    }
}

#ifdef TR_SW_TEST_HOOKS
void tr_encoder_test_reset_runtime(void) {
    atomic_store(&g_hevc_runtime_disabled, false);
    atomic_store(&g_av1_runtime_disabled, false);
}
#endif

void tr_encoder_destroy(tr_encoder_t *enc) {
    if (!enc) {
        return;
    }
    if (enc->ops && enc->impl) {
        enc->ops->destroy(enc->impl);
    }
    free(enc);
}
