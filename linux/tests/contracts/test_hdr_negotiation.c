#ifdef TAILREMOTE_HAS_PIPEWIRE
#include "capture/tr_capture_pipewire_internal.h"
#include "capture/pipewire/tr_pw_dmabuf_mods.h"
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/filter.h>
#include <spa/pod/iter.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)

void test_hdr_negotiation(void) {
    const uint32_t keys[] = {SPA_FORMAT_VIDEO_colorPrimaries, SPA_FORMAT_VIDEO_transferFunction,
        SPA_FORMAT_VIDEO_colorMatrix, SPA_FORMAT_VIDEO_colorRange};
    const uint32_t values[] = {SPA_VIDEO_COLOR_PRIMARIES_BT2020, TR_SPA_VIDEO_TRANSFER_SMPTE2084,
        SPA_VIDEO_COLOR_MATRIX_BT2020, SPA_VIDEO_COLOR_RANGE_16_235};
    for (unsigned fixed = 0; fixed < 2; fixed++) {
        for (unsigned omitted = 0; omitted <= 5; omitted++) {
            uint8_t producer_buf[1024], consumer_buf[8192], result_buf[4096];
            struct spa_pod_builder producer = SPA_POD_BUILDER_INIT(producer_buf, sizeof(producer_buf));
            struct spa_pod_builder consumer = SPA_POD_BUILDER_INIT(consumer_buf, sizeof(consumer_buf));
            struct spa_pod_frame object;
            struct spa_rectangle size = SPA_RECTANGLE(1920, 1080);
            struct spa_fraction fps = SPA_FRACTION(30, 1);
            spa_pod_builder_push_object(&producer, &object, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
            spa_pod_builder_add(&producer,
                SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3,
                    SPA_VIDEO_FORMAT_P010_10LE, SPA_VIDEO_FORMAT_P010_10LE, SPA_VIDEO_FORMAT_BGRA),
                SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size),
                SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&fps), 0);
            for (unsigned i = 0; i < 4; i++) {
                if (omitted == 0 || omitted == i + 1) continue;
                spa_pod_builder_prop(&producer, keys[i], 0);
                spa_pod_builder_id(&producer, values[i]);
            }
            const struct spa_pod *offer = spa_pod_builder_pop(&producer, &object);
            const struct spa_pod *params[8];
            uint32_t count = tr_pw_build_hdr_params(&consumer, params, 30, false, fixed != 0, 0,
                SPA_VIDEO_FORMAT_P010_10LE, &size, &fps, 0, 0, true);
            bool matched = false;
            for (uint32_t i = 0; i < count; i++) {
                struct spa_pod_builder result = SPA_POD_BUILDER_INIT(result_buf, sizeof(result_buf));
                struct spa_pod *filtered = NULL;
                if (spa_pod_filter(&result, &filtered, offer, params[i]) < 0) continue;
                CHECK(spa_pod_fixate(filtered) == 0);
                struct spa_video_info_raw info = {0};
                CHECK(spa_format_video_raw_parse(filtered, &info) >= 0);
                bool hdr = info.format == SPA_VIDEO_FORMAT_P010_10LE &&
                    info.color_primaries == SPA_VIDEO_COLOR_PRIMARIES_BT2020 &&
                    (uint32_t)info.transfer_function == TR_SPA_VIDEO_TRANSFER_SMPTE2084 &&
                    info.color_matrix == SPA_VIDEO_COLOR_MATRIX_BT2020 &&
                    info.color_range == SPA_VIDEO_COLOR_RANGE_16_235;
                CHECK(hdr == (omitted == 5));
                CHECK(hdr || info.format == SPA_VIDEO_FORMAT_BGRA);
                matched = true;
                break;
            }
            CHECK(matched);
        }
    }

    for (unsigned hdr = 0; hdr < 2; hdr++) {
        for (unsigned sized = 0; sized < 2; sized++) {
            uint8_t shm_buf[8192], dma_buf[8192];
            struct spa_pod_builder b_shm = SPA_POD_BUILDER_INIT(shm_buf, sizeof(shm_buf));
            struct spa_pod_builder b_dma = SPA_POD_BUILDER_INIT(dma_buf, sizeof(dma_buf));
            const struct spa_pod *shm_params[8], *dma_params[8];
            uint32_t req_w = sized ? 1920u : 0u;
            uint32_t req_h = sized ? 1080u : 0u;

            uint32_t n_shm = tr_pw_build_hdr_params(&b_shm, shm_params, 60, false, false, 0,
                SPA_VIDEO_FORMAT_UNKNOWN, NULL, NULL, req_w, req_h, hdr != 0);
            CHECK(n_shm > 0);
            for (uint32_t i = 0; i < n_shm; i++) {
                CHECK(spa_pod_find_prop(shm_params[i], NULL, SPA_FORMAT_VIDEO_modifier) == NULL);
            }

            uint32_t n_dma = tr_pw_build_hdr_params(&b_dma, dma_params, 60, true, false, 0,
                SPA_VIDEO_FORMAT_UNKNOWN, NULL, NULL, req_w, req_h, hdr != 0);
            CHECK(n_dma > 0);
            bool saw_modifier = false;
            for (uint32_t i = 0; i < n_dma; i++) {
                if (spa_pod_find_prop(dma_params[i], NULL, SPA_FORMAT_VIDEO_modifier) != NULL) {
                    saw_modifier = true;
                }
            }
            CHECK(saw_modifier);
        }
    }

    for (unsigned allow = 0; allow < 2; allow++) {
        uint8_t meta_buf[4096];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(meta_buf, sizeof(meta_buf));
        const struct spa_pod *meta_params[4];
        uint32_t n = tr_pw_build_buffer_meta_params(&b, meta_params, allow != 0);
        CHECK(n == 4u);
        const struct spa_pod_prop *bc = spa_pod_find_prop(meta_params[0], NULL, SPA_PARAM_BUFFERS_buffers);
        CHECK(bc != NULL);
        uint32_t bn = 0, bchoice = 0;
        const struct spa_pod *bval = spa_pod_get_values(&bc->value, &bn, &bchoice);
        CHECK(bval != NULL && bval->type == SPA_TYPE_Int && bn >= 1u);
        CHECK(((const int32_t *)SPA_POD_BODY_CONST(bval))[0] == 6);
        const struct spa_pod_prop *dt = spa_pod_find_prop(meta_params[0], NULL, SPA_PARAM_BUFFERS_dataType);
        CHECK(dt != NULL);
        uint32_t n_vals = 0, choice = 0;
        const struct spa_pod *val_pod = spa_pod_get_values(&dt->value, &n_vals, &choice);
        CHECK(val_pod != NULL && val_pod->type == SPA_TYPE_Int && n_vals >= 1u);
        const int32_t *vals = (const int32_t *)SPA_POD_BODY_CONST(val_pod);
        bool has_dmabuf = (((uint32_t)vals[0]) & (1u << SPA_DATA_DmaBuf)) != 0u;
        CHECK(has_dmabuf == (allow != 0));
    }

    uint64_t qmods[24];
    size_t qn = tr_pw_query_dmabuf_modifiers(false, qmods, 24);
    CHECK(qn >= 2u);
    bool saw_linear = false, saw_invalid = false;
    for (size_t i = 0; i < qn; i++) {
        if (qmods[i] == TR_DRM_FORMAT_MOD_LINEAR) saw_linear = true;
        if (qmods[i] == TR_DRM_FORMAT_MOD_INVALID) saw_invalid = true;
    }
    CHECK(saw_linear && saw_invalid);

    {
        uint8_t fmt_buf[8192];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(fmt_buf, sizeof(fmt_buf));
        const struct spa_pod *params[4];
        uint32_t n = tr_pw_build_enum_format_params(&b, params, 60u, true, false,
            TR_DRM_FORMAT_MOD_INVALID, SPA_VIDEO_FORMAT_UNKNOWN, NULL, NULL, 0u, 0u);
        CHECK(n >= 2u);
        CHECK(spa_pod_find_prop(params[0], NULL, SPA_FORMAT_VIDEO_maxFramerate) != NULL);
        CHECK(spa_pod_find_prop(params[1], NULL, SPA_FORMAT_VIDEO_maxFramerate) != NULL);
        const struct spa_pod_prop *mp = spa_pod_find_prop(params[0], NULL, SPA_FORMAT_VIDEO_modifier);
        CHECK(mp != NULL);
        uint32_t mn = 0, mchoice = 0;
        const struct spa_pod *mval = spa_pod_get_values(&mp->value, &mn, &mchoice);
        CHECK(mval != NULL && mval->type == SPA_TYPE_Long && mn >= 3u);
        /* Verify intersection with a tiled modifier offer when EGL reports one. */
        if (qmods[0] != TR_DRM_FORMAT_MOD_LINEAR && qmods[0] != TR_DRM_FORMAT_MOD_INVALID) {
            uint8_t prod_buf[1024], res_buf[4096];
            struct spa_pod_builder pb = SPA_POD_BUILDER_INIT(prod_buf, sizeof(prod_buf));
            struct spa_pod_frame pf, mf;
            struct spa_rectangle sz = SPA_RECTANGLE(3840, 2160);
            struct spa_fraction fr0 = SPA_FRACTION(0, 1);
            struct spa_fraction fr60 = SPA_FRACTION(60, 1);
            spa_pod_builder_push_object(&pb, &pf, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
            spa_pod_builder_add(&pb,
                SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3,
                    SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRx),
                SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&sz),
                SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&fr0),
                SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&fr60, &fr0, &fr60),
                0);
            spa_pod_builder_prop(&pb, SPA_FORMAT_VIDEO_modifier,
                SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
            spa_pod_builder_push_choice(&pb, &mf, SPA_CHOICE_Enum, 0);
            spa_pod_builder_long(&pb, (int64_t)qmods[0]);
            spa_pod_builder_long(&pb, (int64_t)qmods[0]);
            spa_pod_builder_pop(&pb, &mf);
            const struct spa_pod *kwin_offer = spa_pod_builder_pop(&pb, &pf);
            struct spa_pod_builder rb = SPA_POD_BUILDER_INIT(res_buf, sizeof(res_buf));
            struct spa_pod *filtered = NULL;
            CHECK(spa_pod_filter(&rb, &filtered, kwin_offer, params[0]) == 0);
            const struct spa_pod_prop *fmp = spa_pod_find_prop(filtered, NULL, SPA_FORMAT_VIDEO_modifier);
            CHECK(fmp != NULL);
            uint32_t fn = 0, fchoice = 0;
            const struct spa_pod *fval = spa_pod_get_values(&fmp->value, &fn, &fchoice);
            CHECK(fval != NULL && fval->type == SPA_TYPE_Long && fn >= 1u);
            const int64_t *fmods = (const int64_t *)SPA_POD_BODY_CONST(fval);
            uint64_t cand = (uint64_t)fmods[0];
            CHECK(tr_pw_select_dmabuf_modifier(&cand, 1u) == qmods[0]);
        }
    }

    puts("test_hdr_negotiation: SPA HDR & DMA-BUF/SHM negotiation contracts passed");
}
#endif
