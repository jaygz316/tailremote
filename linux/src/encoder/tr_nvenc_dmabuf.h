#pragma once

#include "tr_encoder_nvenc_internal.h"

typedef struct tr_nvenc_dmabuf tr_nvenc_dmabuf_t;

/*
 * Create a headless EGL/GL DMA-BUF -> CUDA-GL interop helper (returns NULL if unavailable).
 * When width == 0 || height == 0, runs in probe-only mode without creating GL textures
 * or registering a CUDA graphics resource.
 * When width > 0 && height > 0, the caller's CUDA context must be pushed current.
 */
tr_nvenc_dmabuf_t *tr_nvenc_dmabuf_create(const nvenc_libs_t *libs, uint32_t width, uint32_t height, bool hdr);

/* Import DMA-BUF FD via EGLImage -> GL FBO blit (scaling/y-invert/detile) -> CUDA array -> enc->cu_buf. */
int tr_nvenc_dmabuf_upload(tr_nvenc_ctx_t *enc, const tr_frame_t *frame);

/* Destroy EGL/GL DMA-BUF helper (caller's CUDA context should be current if cu_res is registered). */
void tr_nvenc_dmabuf_destroy(tr_nvenc_dmabuf_t *d, const nvenc_libs_t *libs);

/* Cached probe for zero-copy NVENC DMA-BUF support (SDR 8-bit and HDR10 HEVC). */
bool tr_nvenc_supports_dmabuf(tr_codec_t codec, bool hdr);
