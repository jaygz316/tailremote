#include "encoder/tr_encoder_nvenc_internal.h"
#include "encoder/tr_nvenc_dmabuf.h"
#include "tailrtc_internal.h"

extern void *tr_nvenc_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata);
extern int tr_nvenc_encode(void *ctx, const tr_frame_t *frame, bool force_idr);
extern void tr_nvenc_destroy(void *ctx);
extern bool tr_nvenc_probe(bool *has_h264, bool *has_hevc, bool *has_av1);

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HW_CHECK(cond)                                                                   \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "[test_nvenc_hw] FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

typedef struct {
    int count;
    bool got_seq_hdr;
    bool got_keyframe;
    uint8_t first_pkt[512 * 1024];
    size_t first_len;
} pkt_cap_t;

static int read_leb128(const uint8_t *buf, size_t len, size_t *off_io, uint64_t *val_out) {
    uint64_t val = 0;
    size_t off = *off_io;
    for (int i = 0; i < 8; i++) {
        if (off >= len) return -1;
        uint8_t b = buf[off++];
        val |= ((uint64_t)(b & 0x7Fu)) << (i * 7);
        if ((b & 0x80u) == 0) {
            *off_io = off;
            *val_out = val;
            return 0;
        }
    }
    return -1;
}

static bool av1_has_seq_hdr_obu(const uint8_t *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        uint8_t hdr = data[off++];
        uint8_t obu_type = (uint8_t)((hdr >> 3) & 0x0Fu);
        uint8_t has_ext = (uint8_t)((hdr >> 2) & 0x01u);
        uint8_t has_size = (uint8_t)((hdr >> 1) & 0x01u);
        if (has_ext) {
            if (off >= len) break;
            off++;
        }
        size_t pay = 0;
        if (has_size) {
            uint64_t sz = 0;
            if (read_leb128(data, len, &off, &sz) != 0 || sz > len - off) break;
            pay = (size_t)sz;
        } else {
            pay = len - off;
        }
        if (obu_type == 1u) return true;
        off += pay;
    }
    return false;
}

static void on_hw_pkt(const tr_encoded_pkt_t *pkt, void *ud) {
    pkt_cap_t *c = (pkt_cap_t *)ud;
    c->count++;
    if (pkt->is_keyframe) c->got_keyframe = true;
    if (c->first_len == 0 && pkt->data && pkt->size > 0) {
        size_t copy = pkt->size < sizeof(c->first_pkt) ? pkt->size : sizeof(c->first_pkt);
        memcpy(c->first_pkt, pkt->data, copy);
        c->first_len = copy;
        if (av1_has_seq_hdr_obu(pkt->data, pkt->size)) {
            c->got_seq_hdr = true;
        }
    }
}

typedef struct {
    uint8_t slot[1500];
    int count;
} rtp_cap_t;

static uint8_t *rtp_acq(void *ctx, size_t *out_cap) {
    rtp_cap_t *c = (rtp_cap_t *)ctx;
    *out_cap = sizeof(c->slot);
    return c->slot;
}

static int rtp_com(void *ctx, size_t len) {
    rtp_cap_t *c = (rtp_cap_t *)ctx;
    if (len < 13u) return -1;
    c->count++;
    return 0;
}

static void fill_xrgb_gradient(uint8_t *buf, uint32_t w, uint32_t h, uint32_t stride, uint8_t phase) {
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = buf + (size_t)y * stride;
        for (uint32_t x = 0; x < w; x++) {
            row[x * 4 + 0] = (uint8_t)((x + phase) & 0xFFu);
            row[x * 4 + 1] = (uint8_t)((y + phase) & 0xFFu);
            row[x * 4 + 2] = (uint8_t)(((x ^ y) + phase) & 0xFFu);
            row[x * 4 + 3] = 0xFFu;
        }
    }
}

static int test_dmabuf_hevc_gbm(void) {
    bool supported = tr_nvenc_supports_dmabuf(TR_CODEC_HEVC, false);
    printf("[test_nvenc_hw] tr_nvenc_supports_dmabuf(HEVC, sdr)=%s\n", supported ? "true" : "false");
    if (!supported) return 0;

    void *gbm_lib = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!gbm_lib) {
        printf("[test_nvenc_hw] libgbm.so.1 unavailable; skipping GBM DMA-BUF subtest\n");
        return 0;
    }

    typedef struct gbm_device *(*fn_create_dev)(int);
    typedef void (*fn_destroy_dev)(struct gbm_device *);
    typedef struct gbm_bo *(*fn_bo_create)(struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t);
    typedef int (*fn_bo_fd)(struct gbm_bo *);
    typedef uint32_t (*fn_bo_u32)(struct gbm_bo *);
    typedef uint64_t (*fn_bo_u64)(struct gbm_bo *);
    typedef void (*fn_bo_destroy)(struct gbm_bo *);

    fn_create_dev create_dev = (fn_create_dev)dlsym(gbm_lib, "gbm_create_device");
    fn_destroy_dev destroy_dev = (fn_destroy_dev)dlsym(gbm_lib, "gbm_device_destroy");
    fn_bo_create bo_create = (fn_bo_create)dlsym(gbm_lib, "gbm_bo_create");
    fn_bo_fd bo_get_fd = (fn_bo_fd)dlsym(gbm_lib, "gbm_bo_get_fd");
    fn_bo_u32 bo_get_stride = (fn_bo_u32)dlsym(gbm_lib, "gbm_bo_get_stride");
    fn_bo_u64 bo_get_mod = (fn_bo_u64)dlsym(gbm_lib, "gbm_bo_get_modifier");
    fn_bo_destroy bo_destroy = (fn_bo_destroy)dlsym(gbm_lib, "gbm_bo_destroy");
    if (!create_dev || !destroy_dev || !bo_create || !bo_get_fd || !bo_get_stride || !bo_destroy) {
        dlclose(gbm_lib);
        printf("[test_nvenc_hw] GBM symbols incomplete; skipping GBM DMA-BUF subtest\n");
        return 0;
    }

    int drm_fd = -1;
    struct gbm_device *dev = NULL;
    /* Pass 1: prefer NVIDIA render node (0x10de) on hybrid GPU systems. */
    for (int pass = 0; pass < 2 && !dev; pass++) {
        for (int idx = 128; idx <= 135; idx++) {
            char vpath[64];
            snprintf(vpath, sizeof(vpath), "/sys/class/drm/renderD%d/device/vendor", idx);
            FILE *vf = fopen(vpath, "r");
            bool is_nv = false;
            if (vf) {
                char vbuf[32] = {0};
                if (fgets(vbuf, sizeof(vbuf), vf) && strstr(vbuf, "0x10de")) is_nv = true;
                fclose(vf);
            }
            if ((pass == 0 && !is_nv) || (pass == 1 && is_nv)) continue;
            char path[32];
            snprintf(path, sizeof(path), "/dev/dri/renderD%d", idx);
            int fd = open(path, O_RDWR | O_CLOEXEC);
            if (fd < 0) continue;
            struct gbm_device *cand = create_dev(fd);
            if (cand) {
                drm_fd = fd;
                dev = cand;
                printf("[test_nvenc_hw] opened %s for GBM DMA-BUF test\n", path);
                break;
            }
            close(fd);
        }
    }
    if (!dev) {
        dlclose(gbm_lib);
        printf("[test_nvenc_hw] no GBM render node available; skipping GBM DMA-BUF subtest\n");
        return 0;
    }

    const uint32_t w = 1280u, h = 720u;
    /* GBM_BO_USE_RENDERING (1 << 2) | GBM_BO_USE_LINEAR (1 << 4) */
    struct gbm_bo *bo = bo_create(dev, w, h, TR_DRM_FORMAT_XRGB8888, (1u << 2) | (1u << 4));
    if (!bo) {
        bo = bo_create(dev, w, h, TR_DRM_FORMAT_XRGB8888, (1u << 2));
    }
    if (!bo) {
        destroy_dev(dev);
        close(drm_fd);
        dlclose(gbm_lib);
        printf("[test_nvenc_hw] gbm_bo_create failed; skipping GBM DMA-BUF subtest\n");
        return 0;
    }

    int dmabuf_fd = bo_get_fd(bo);
    uint32_t stride = bo_get_stride(bo);
    uint64_t mod = bo_get_mod ? bo_get_mod(bo) : 0ULL;
    if (dmabuf_fd < 0) {
        bo_destroy(bo);
        destroy_dev(dev);
        close(drm_fd);
        dlclose(gbm_lib);
        printf("[test_nvenc_hw] gbm_bo_get_fd failed; skipping GBM DMA-BUF subtest\n");
        return 0;
    }

    pkt_cap_t *cap = (pkt_cap_t *)calloc(1, sizeof(*cap));
    HW_CHECK(cap != NULL);
    tr_encoder_cfg_t cfg = {
        .codec = TR_CODEC_HEVC,
        .hdr = false,
        .width = w,
        .height = h,
        .fps = 60,
        .bitrate_bps = 8000000u,
    };
    void *enc = tr_nvenc_create(&cfg, on_hw_pkt, cap);
    HW_CHECK(enc != NULL);

    tr_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.width = w;
    frame.height = h;
    frame.stride = stride;
    frame.drm_format = TR_DRM_FORMAT_XRGB8888;
    frame.drm_modifier = mod;
    frame.is_dmabuf = true;
    frame.dmabuf_id = 42u;
    frame.dmabuf_fd = dmabuf_fd;
    frame.dmabuf_num_planes = 1;
    frame.dmabuf_plane_fds[0] = dmabuf_fd;
    frame.dmabuf_plane_offsets[0] = 0;
    frame.dmabuf_plane_strides[0] = stride;
    frame.pts_us = 16667;

    /* Encode 3 frames with same dmabuf_id to exercise EGLImageKHR LRU cache hit path. */
    int rc = 0;
    for (int f = 0; f < 3 && rc == 0; f++) {
        frame.pts_us = 16667 * (f + 1);
        rc = tr_nvenc_encode(enc, &frame, f == 0);
    }
    if (rc == 0) {
        HW_CHECK(cap->count >= 3);
        printf("[test_nvenc_hw] GBM DMA-BUF HEVC zero-copy encode + LRU cache PASS (pkts=%d, bytes=%zu)\n",
               cap->count, cap->first_len);
    } else {
        fprintf(stderr, "[test_nvenc_hw] GBM DMA-BUF HEVC zero-copy encode FAILED (rc=%d)\n", rc);
    }

    /* Multi-session shared EGLDisplay test: open enc2, destroy enc, keep encoding on enc2. */
    if (rc == 0) {
        pkt_cap_t *cap2 = (pkt_cap_t *)calloc(1, sizeof(*cap2));
        HW_CHECK(cap2 != NULL);
        void *enc2 = tr_nvenc_create(&cfg, on_hw_pkt, cap2);
        if (!enc2) {
            tr_nvenc_destroy(enc);
            free(cap2);
            close(dmabuf_fd); bo_destroy(bo); destroy_dev(dev); close(drm_fd); dlclose(gbm_lib);
            HW_CHECK(false);
        }
        tr_nvenc_destroy(enc);
        enc = NULL;
        frame.pts_us = 100000;
        rc = tr_nvenc_encode(enc2, &frame, true);
        int cnt2 = cap2->count;
        tr_nvenc_destroy(enc2);
        free(cap2);
        if (rc != 0 || cnt2 < 1) {
            free(cap); close(dmabuf_fd); bo_destroy(bo); destroy_dev(dev); close(drm_fd); dlclose(gbm_lib);
            HW_CHECK(rc == 0 && cnt2 >= 1);
        }
        printf("[test_nvenc_hw] Multi-session shared EGLDisplay survival PASS (pkts=%d)\n", cnt2);
    }

    /* HDR10 10-bit zero-copy DMA-BUF subtest (ABGR2101010 -> GL_RGBA16 -> PTX ABGR10). */
    if (rc == 0 && tr_nvenc_supports_dmabuf(TR_CODEC_HEVC, true)) {
        struct gbm_bo *bo10 = bo_create(dev, w, h, TR_DRM_FORMAT_ABGR2101010, (1u << 2) | (1u << 4));
        if (!bo10) bo10 = bo_create(dev, w, h, TR_DRM_FORMAT_ABGR2101010, (1u << 2));
        if (bo10) {
            int fd10 = bo_get_fd(bo10);
            uint32_t stride10 = bo_get_stride(bo10);
            uint64_t mod10 = bo_get_mod ? bo_get_mod(bo10) : 0ULL;
            if (fd10 >= 0) {
                pkt_cap_t *cap10 = (pkt_cap_t *)calloc(1, sizeof(*cap10));
                tr_encoder_cfg_t cfg10 = cfg;
                cfg10.hdr = true;
                void *enc10 = cap10 ? tr_nvenc_create(&cfg10, on_hw_pkt, cap10) : NULL;
                int cnt10 = 0;
                size_t len10 = 0;
                if (enc10) {
                    tr_frame_t f10 = frame;
                    f10.drm_format = TR_DRM_FORMAT_ABGR2101010;
                    f10.drm_modifier = mod10;
                    f10.stride = stride10;
                    f10.dmabuf_id = 99u;
                    f10.dmabuf_fd = fd10;
                    f10.dmabuf_plane_fds[0] = fd10;
                    f10.dmabuf_plane_strides[0] = stride10;
                    f10.hdr = true;
                    f10.pts_us = 16667;
                    rc = tr_nvenc_encode(enc10, &f10, true);
                    cnt10 = cap10->count;
                    len10 = cap10->first_len;
                    tr_nvenc_destroy(enc10);
                } else {
                    rc = -1;
                }
                free(cap10);
                close(fd10);
                if (rc == 0 && cnt10 >= 1) {
                    printf("[test_nvenc_hw] GBM DMA-BUF HDR10 ABGR2101010 encode PASS (pkts=%d, bytes=%zu)\n",
                           cnt10, len10);
                } else {
                    fprintf(stderr, "[test_nvenc_hw] GBM DMA-BUF HDR10 ABGR2101010 encode FAILED (rc=%d, pkts=%d)\n",
                            rc, cnt10);
                    rc = -1;
                }
            }
            bo_destroy(bo10);
        } else {
            printf("[test_nvenc_hw] GBM ABGR2101010 BO unavailable; skipping HDR10 subtest\n");
        }
    }

    if (enc) tr_nvenc_destroy(enc);
    free(cap);
    close(dmabuf_fd);
    bo_destroy(bo);
    destroy_dev(dev);
    close(drm_fd);
    dlclose(gbm_lib);
    return rc == 0 ? 0 : 1;
}

int main(void) {
    bool h264 = false, hevc = false, av1 = false;
    bool ok = tr_nvenc_probe(&h264, &hevc, &av1);
    if (!ok || (!h264 && !hevc && !av1)) {
        printf("[test_nvenc_hw] SKIP (no NVENC GPU available)\n");
        return 77;
    }
    printf("[test_nvenc_hw] probe: h264=%d hevc=%d av1=%d\n", h264, hevc, av1);
    HW_CHECK(h264 && hevc && av1);

    const uint32_t w = 1280u, h = 720u, stride = w * 4u;
    uint8_t *img = (uint8_t *)malloc((size_t)stride * h);
    pkt_cap_t *cap = (pkt_cap_t *)calloc(1, sizeof(*cap));
    HW_CHECK(img != NULL && cap != NULL);
    fill_xrgb_gradient(img, w, h, stride, 17);

    tr_encoder_cfg_t cfg = {
        .codec = TR_CODEC_AV1,
        .hdr = false,
        .width = w,
        .height = h,
        .fps = 60,
        .bitrate_bps = 6000000u,
    };
    void *enc = tr_nvenc_create(&cfg, on_hw_pkt, cap);
    HW_CHECK(enc != NULL);

    tr_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.width = w;
    frame.height = h;
    frame.stride = stride;
    frame.drm_format = TR_DRM_FORMAT_XRGB8888;
    frame.shm_data = img;
    frame.shm_size = (size_t)stride * h;
    frame.pts_us = 10000;

    int rc = tr_nvenc_encode(enc, &frame, true);
    HW_CHECK(rc == 0);
    HW_CHECK(cap->count >= 1);
    HW_CHECK(cap->first_len > 0);
    HW_CHECK(cap->got_keyframe);
    HW_CHECK(cap->got_seq_hdr);
    printf("[test_nvenc_hw] NVENC AV1 encode PASS (pkts=%d, bytes=%zu, seq_hdr=%d)\n",
           cap->count, cap->first_len, cap->got_seq_hdr);

    /* Feed the real NVENC AV1 bitstream into TailRTC's AOM RTP packetizer. */
    tailrtc_rtp_sender_t sender;
    tailrtc_rtp_sender_init(&sender, 0x12345678u, 45u, 1180u);
    tailrtc_video_frame_t vf;
    memset(&vf, 0, sizeof(vf));
    vf.codec = TAILRTC_CODEC_AV1;
    vf.data = cap->first_pkt;
    vf.len = cap->first_len;
    vf.rtp_timestamp_90khz = 90000u;
    vf.is_keyframe = 1;

    uint32_t expected = tailrtc_av1_packet_count(&vf, 1180u);
    HW_CHECK(expected >= 1u);
    rtp_cap_t rcap = {0};
    int rpkts = tailrtc_av1_packetize_frame(&sender, &vf, rtp_acq, rtp_com, &rcap);
    HW_CHECK(rpkts > 0 && (uint32_t)rpkts == expected && rcap.count == rpkts);
    printf("[test_nvenc_hw] TailRTC AV1 packetize PASS (rtp_pkts=%d)\n", rpkts);

    tr_nvenc_destroy(enc);

    /* Profile smoke checks: Gaming (P1) and Quality (P6/low-latency) */
    for (int pi = 0; pi < 2; pi++) {
        tr_stream_profile_t prof = (pi == 0) ? TR_STREAM_PROFILE_GAMING : TR_STREAM_PROFILE_QUALITY;
        const char *pname = (pi == 0) ? "gaming" : "quality";
        pkt_cap_t *pcap = (pkt_cap_t *)calloc(1, sizeof(*pcap));
        HW_CHECK(pcap != NULL);
        tr_encoder_cfg_t pcfg = {
            .codec = TR_CODEC_HEVC,
            .hdr = false,
            .width = w,
            .height = h,
            .fps = 60,
            .bitrate_bps = (pi == 0) ? 150000000u : 250000000u,
            .profile = prof,
            .preset = TR_ENCODER_PRESET_AUTO,
        };
        void *penc = tr_nvenc_create(&pcfg, on_hw_pkt, pcap);
        HW_CHECK(penc != NULL);
        int prc = tr_nvenc_encode(penc, &frame, true);
        HW_CHECK(prc == 0);
        HW_CHECK(pcap->count >= 1 && pcap->first_len > 0 && pcap->got_keyframe);
        printf("[test_nvenc_hw] NVENC HEVC profile=%s PASS (pkts=%d, bytes=%zu)\n",
               pname, pcap->count, pcap->first_len);
        tr_nvenc_destroy(penc);
        free(pcap);
    }

    /* High-bitrate AV1 Quality check (250 Mbps -> High Tier) */
    {
        pkt_cap_t *acap = (pkt_cap_t *)calloc(1, sizeof(*acap));
        HW_CHECK(acap != NULL);
        tr_encoder_cfg_t acfg = {
            .codec = TR_CODEC_AV1,
            .hdr = false,
            .width = w,
            .height = h,
            .fps = 60,
            .bitrate_bps = 250000000u,
            .profile = TR_STREAM_PROFILE_QUALITY,
            .preset = TR_ENCODER_PRESET_AUTO,
        };
        void *aenc = tr_nvenc_create(&acfg, on_hw_pkt, acap);
        HW_CHECK(aenc != NULL);
        int arc = tr_nvenc_encode(aenc, &frame, true);
        HW_CHECK(arc == 0);
        HW_CHECK(acap->count >= 1 && acap->first_len > 0 && acap->got_keyframe && acap->got_seq_hdr);
        printf("[test_nvenc_hw] NVENC AV1 profile=quality 250Mbps PASS (pkts=%d, bytes=%zu)\n",
               acap->count, acap->first_len);
        tr_nvenc_destroy(aenc);
        free(acap);
    }

    free(cap);
    free(img);

    if (test_dmabuf_hevc_gbm() != 0) {
        return 1;
    }

    printf("[test_nvenc_hw] PASS\n");
    return 0;
}
