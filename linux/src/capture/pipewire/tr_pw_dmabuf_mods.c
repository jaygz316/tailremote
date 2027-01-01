#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_pw_dmabuf_mods.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TR_PW_MOD_LINEAR  0ULL
#define TR_PW_MOD_INVALID 0x00ffffffffffffffULL
#define TR_PW_MOD_CACHE_CAP 32

#define TR_PW_DRM_FORMAT_XRGB8888    0x34325258
#define TR_PW_DRM_FORMAT_ABGR2101010 0x30334241

typedef void *EGLDisplay;
typedef void *EGLDeviceEXT;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;

#define TR_EGL_NO_DISPLAY         ((EGLDisplay)0)
#define TR_EGL_EXTENSIONS         0x3055
#define TR_EGL_PLATFORM_DEVICE_EXT 0x313F
#define TR_EGL_DRM_DEVICE_FILE_EXT 0x3233

typedef void *(*PFN_eglGetProcAddress)(const char *procname);
typedef EGLBoolean (*PFN_eglInitialize)(EGLDisplay dpy, EGLint *major, EGLint *minor);
typedef const char *(*PFN_eglQueryString)(EGLDisplay dpy, EGLint name);
typedef EGLBoolean (*PFN_eglQueryDevicesEXT)(EGLint max_devices, EGLDeviceEXT *devices,
                                             EGLint *num_devices);
typedef EGLDisplay (*PFN_eglGetPlatformDisplayEXT)(EGLenum platform, void *native_display,
                                                   const EGLint *attrib_list);
typedef const char *(*PFN_eglQueryDeviceStringEXT)(EGLDeviceEXT device, EGLint name);
typedef EGLBoolean (*PFN_eglQueryDmaBufModifiersEXT)(EGLDisplay dpy, EGLint format,
                                                     EGLint max_modifiers, uint64_t *modifiers,
                                                     EGLBoolean *external_only,
                                                     EGLint *num_modifiers);

typedef struct {
    uint64_t sdr[TR_PW_MOD_CACHE_CAP];
    size_t sdr_count;
    uint64_t hdr[TR_PW_MOD_CACHE_CAP];
    size_t hdr_count;
} tr_pw_mod_cache_t;

static pthread_once_t g_mod_once = PTHREAD_ONCE_INIT;
static tr_pw_mod_cache_t g_mod_cache;

static bool has_ext(const char *exts, const char *needle) {
    if (!exts || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    const char *p = exts;
    while ((p = strstr(p, needle)) != NULL) {
        bool left_ok = (p == exts || p[-1] == ' ');
        bool right_ok = (p[nlen] == '\0' || p[nlen] == ' ');
        if (left_ok && right_ok) return true;
        p += nlen;
    }
    return false;
}

static bool drm_file_is_nvidia(const char *drm_file) {
    if (!drm_file || !drm_file[0]) return false;
    const char *base = strrchr(drm_file, '/');
    base = base ? base + 1 : drm_file;
    char vpath[128];
    int n = snprintf(vpath, sizeof(vpath), "/sys/class/drm/%s/device/vendor", base);
    if (n <= 0 || (size_t)n >= sizeof(vpath)) return false;
    FILE *f = fopen(vpath, "r");
    if (!f) return false;
    char buf[32] = {0};
    bool is_nv = (fgets(buf, sizeof(buf), f) != NULL && strstr(buf, "0x10de") != NULL);
    fclose(f);
    return is_nv;
}

static void append_unique_mod(uint64_t *dst, size_t *count, size_t max_count, uint64_t mod) {
    if (*count >= max_count) return;
    for (size_t i = 0; i < *count; ++i) {
        if (dst[i] == mod) return;
    }
    dst[(*count)++] = mod;
}

static size_t collect_mods_for_fourcc(PFN_eglQueryDmaBufModifiersEXT query_mods,
                                      EGLDisplay dpy,
                                      EGLint fourcc,
                                      uint64_t *out,
                                      size_t cap) {
    size_t count = 0;
    if (query_mods && dpy != TR_EGL_NO_DISPLAY && cap > 2) {
        EGLint num = 0;
        if (query_mods(dpy, fourcc, 0, NULL, NULL, &num) && num > 0) {
            if (num > 128) num = 128;
            uint64_t *mods = (uint64_t *)calloc((size_t)num, sizeof(uint64_t));
            EGLBoolean *ext_only = (EGLBoolean *)calloc((size_t)num, sizeof(EGLBoolean));
            if (mods && ext_only) {
                EGLint got = 0;
                if (query_mods(dpy, fourcc, num, mods, ext_only, &got) && got > 0) {
                    size_t non_special_cap = cap - 2;
                    for (EGLint i = 0; i < got; ++i) {
                        if (ext_only[i]) continue;
                        if (mods[i] == TR_PW_MOD_LINEAR || mods[i] == TR_PW_MOD_INVALID) continue;
                        append_unique_mod(out, &count, non_special_cap, mods[i]);
                    }
                }
            }
            free(ext_only);
            free(mods);
        }
    }
    append_unique_mod(out, &count, cap, TR_PW_MOD_LINEAR);
    append_unique_mod(out, &count, cap, TR_PW_MOD_INVALID);
    return count;
}

static void probe_modifiers_once(void) {
    const char *disable = getenv("TAILREMOTE_PW_NO_EGL_MODS");
    if (disable && strcmp(disable, "1") == 0) {
        g_mod_cache.sdr_count = collect_mods_for_fourcc(NULL, TR_EGL_NO_DISPLAY, 0,
                                                        g_mod_cache.sdr, TR_PW_MOD_CACHE_CAP);
        g_mod_cache.hdr_count = collect_mods_for_fourcc(NULL, TR_EGL_NO_DISPLAY, 0,
                                                        g_mod_cache.hdr, TR_PW_MOD_CACHE_CAP);
        return;
    }

    EGLDisplay matched_dpy = TR_EGL_NO_DISPLAY;
    PFN_eglQueryDmaBufModifiersEXT query_mods = NULL;

    void *egl_so = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (egl_so) {
        PFN_eglGetProcAddress get_proc =
            (PFN_eglGetProcAddress)dlsym(egl_so, "eglGetProcAddress");
        PFN_eglInitialize eglInitialize =
            (PFN_eglInitialize)dlsym(egl_so, "eglInitialize");
        PFN_eglQueryString eglQueryString =
            (PFN_eglQueryString)dlsym(egl_so, "eglQueryString");
        PFN_eglQueryDevicesEXT query_devices = get_proc
            ? (PFN_eglQueryDevicesEXT)get_proc("eglQueryDevicesEXT")
            : NULL;
        PFN_eglGetPlatformDisplayEXT get_platform_dpy = get_proc
            ? (PFN_eglGetPlatformDisplayEXT)get_proc("eglGetPlatformDisplayEXT")
            : NULL;
        PFN_eglQueryDeviceStringEXT query_dev_str = get_proc
            ? (PFN_eglQueryDeviceStringEXT)get_proc("eglQueryDeviceStringEXT")
            : NULL;
        PFN_eglQueryDmaBufModifiersEXT qm = get_proc
            ? (PFN_eglQueryDmaBufModifiersEXT)get_proc("eglQueryDmaBufModifiersEXT")
            : NULL;

        if (eglInitialize && eglQueryString && query_devices && get_platform_dpy && qm) {
            EGLDeviceEXT devs[16];
            EGLint ndevs = 0;
            if (query_devices(16, devs, &ndevs) && ndevs > 0) {
                /* Pass 1: prefer NVIDIA DRM device BEFORE calling eglInitialize (never terminate). */
                if (query_dev_str) {
                    for (EGLint i = 0; i < ndevs; ++i) {
                        const char *drm_file = query_dev_str(devs[i], TR_EGL_DRM_DEVICE_FILE_EXT);
                        if (!drm_file_is_nvidia(drm_file)) continue;
                        EGLDisplay dpy = get_platform_dpy(TR_EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                        if (dpy == TR_EGL_NO_DISPLAY) continue;
                        EGLint maj = 0, min = 0;
                        if (!eglInitialize(dpy, &maj, &min)) continue;
                        const char *exts = eglQueryString(dpy, TR_EGL_EXTENSIONS);
                        if (has_ext(exts, "EGL_EXT_image_dma_buf_import_modifiers")) {
                            matched_dpy = dpy;
                            query_mods = qm;
                            break;
                        }
                    }
                }
                /* Pass 2: fallback to first DRM-backed device supporting dma-buf modifiers. */
                if (matched_dpy == TR_EGL_NO_DISPLAY && query_dev_str) {
                    for (EGLint i = 0; i < ndevs; ++i) {
                        const char *drm_file = query_dev_str(devs[i], TR_EGL_DRM_DEVICE_FILE_EXT);
                        if (!drm_file || !drm_file[0] || drm_file_is_nvidia(drm_file)) continue;
                        EGLDisplay dpy = get_platform_dpy(TR_EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                        if (dpy == TR_EGL_NO_DISPLAY) continue;
                        EGLint maj = 0, min = 0;
                        if (!eglInitialize(dpy, &maj, &min)) continue;
                        const char *exts = eglQueryString(dpy, TR_EGL_EXTENSIONS);
                        if (has_ext(exts, "EGL_EXT_image_dma_buf_import_modifiers")) {
                            matched_dpy = dpy;
                            query_mods = qm;
                            break;
                        }
                    }
                }
            }
        }
        /* Keep libEGL.so.1 resident when a display stays initialized. */
        if (matched_dpy == TR_EGL_NO_DISPLAY) {
            dlclose(egl_so);
        }
    }

    g_mod_cache.sdr_count = collect_mods_for_fourcc(
        query_mods, matched_dpy, TR_PW_DRM_FORMAT_XRGB8888,
        g_mod_cache.sdr, TR_PW_MOD_CACHE_CAP);
    g_mod_cache.hdr_count = collect_mods_for_fourcc(
        query_mods, matched_dpy, TR_PW_DRM_FORMAT_ABGR2101010,
        g_mod_cache.hdr, TR_PW_MOD_CACHE_CAP);
}

size_t tr_pw_query_dmabuf_modifiers(bool hdr, uint64_t *out, size_t cap) {
    if (!out || cap == 0) return 0;
    pthread_once(&g_mod_once, probe_modifiers_once);
    const uint64_t *src = hdr ? g_mod_cache.hdr : g_mod_cache.sdr;
    size_t src_count = hdr ? g_mod_cache.hdr_count : g_mod_cache.sdr_count;
    size_t n = src_count < cap ? src_count : cap;
    for (size_t i = 0; i < n; ++i) {
        out[i] = src[i];
    }
    return n;
}
