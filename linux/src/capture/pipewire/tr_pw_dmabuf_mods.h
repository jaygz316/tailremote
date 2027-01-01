#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Query DMA-BUF modifiers supported by the host EGL/GPU driver for PipeWire
 * format negotiation (SDR XRGB8888 or HDR ABGR2101010).
 *
 * Returns unique non-linear external_only==0 modifiers first, followed by
 * DRM_FORMAT_MOD_LINEAR (0) and DRM_FORMAT_MOD_INVALID (0x00ffffffffffffff).
 * Falls back to [LINEAR, INVALID] if EGL or the modifiers extension is absent
 * or if TAILREMOTE_PW_NO_EGL_MODS=1 is set.
 *
 * Never calls eglTerminate() on the matched display so it stays safe alongside
 * tr_nvenc_dmabuf's process-wide NVIDIA EGLDisplay.
 */
size_t tr_pw_query_dmabuf_modifiers(bool hdr, uint64_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
