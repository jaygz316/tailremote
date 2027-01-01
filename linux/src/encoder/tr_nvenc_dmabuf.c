#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_nvenc_dmabuf.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal EGL / GL constants (zero build-time EGL/GL header dependency). */
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef void *EGLImageKHR;
typedef void *EGLDeviceEXT;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;

#define TR_EGL_NO_DISPLAY                   ((EGLDisplay)0)
#define TR_EGL_NO_CONTEXT                   ((EGLContext)0)
#define TR_EGL_NO_SURFACE                   ((EGLSurface)0)
#define TR_EGL_NO_IMAGE_KHR                 ((EGLImageKHR)0)
#define TR_EGL_NONE                         0x3038
#define TR_EGL_VENDOR                       0x3053
#define TR_EGL_EXTENSIONS                   0x3055
#define TR_EGL_HEIGHT                       0x3056
#define TR_EGL_WIDTH                        0x3057
#define TR_EGL_OPENGL_API                   0x30A2
#define TR_EGL_PLATFORM_DEVICE_EXT          0x313F
#define TR_EGL_LINUX_DMA_BUF_EXT            0x3270
#define TR_EGL_LINUX_DRM_FOURCC_EXT         0x3271
#define TR_EGL_DMA_BUF_PLANE0_FD_EXT        0x3272
#define TR_EGL_DMA_BUF_PLANE0_OFFSET_EXT    0x3273
#define TR_EGL_DMA_BUF_PLANE0_PITCH_EXT     0x3274
#define TR_EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT 0x3443
#define TR_EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT 0x3444
#define TR_DRM_FORMAT_MOD_INVALID           0x00ffffffffffffffULL

#define TR_GL_TEXTURE_2D                    0x0DE1u
#define TR_GL_TEXTURE_MIN_FILTER            0x2801u
#define TR_GL_TEXTURE_MAG_FILTER            0x2800u
#define TR_GL_LINEAR                        0x2601
#define TR_GL_RGBA8                         0x8058
#define TR_GL_RGBA                          0x1908u
#define TR_GL_UNSIGNED_BYTE                 0x1401u
#define TR_GL_READ_FRAMEBUFFER              0x8CA8u
#define TR_GL_DRAW_FRAMEBUFFER              0x8CA9u
#define TR_GL_COLOR_ATTACHMENT0             0x8CE0u
#define TR_GL_COLOR_BUFFER_BIT              0x4000u

typedef void *(*PFN_eglGetProcAddress)(const char *procname);
typedef EGLBoolean (*PFN_eglInitialize)(EGLDisplay dpy, EGLint *major, EGLint *minor);
typedef EGLBoolean (*PFN_eglTerminate)(EGLDisplay dpy);
typedef const char *(*PFN_eglQueryString)(EGLDisplay dpy, EGLint name);
typedef EGLBoolean (*PFN_eglBindAPI)(EGLenum api);
typedef EGLContext (*PFN_eglCreateContext)(EGLDisplay dpy, EGLConfig config,
                                           EGLContext share_context, const EGLint *attrib_list);
typedef EGLBoolean (*PFN_eglDestroyContext)(EGLDisplay dpy, EGLContext ctx);
typedef EGLBoolean (*PFN_eglMakeCurrent)(EGLDisplay dpy, EGLSurface draw,
                                         EGLSurface read, EGLContext ctx);
typedef EGLImageKHR (*PFN_eglCreateImageKHR)(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                             void *buffer, const EGLint *attrib_list);
typedef EGLBoolean (*PFN_eglDestroyImageKHR)(EGLDisplay dpy, EGLImageKHR image);
typedef EGLBoolean (*PFN_eglQueryDevicesEXT)(EGLint max_devices, EGLDeviceEXT *devices,
                                             EGLint *num_devices);
typedef EGLDisplay (*PFN_eglGetPlatformDisplayEXT)(EGLenum platform, void *native_display,
                                                   const EGLint *attrib_list);

typedef void (*PFN_glGenTextures)(int n, unsigned int *textures);
typedef void (*PFN_glBindTexture)(unsigned int target, unsigned int texture);
typedef void (*PFN_glTexParameteri)(unsigned int target, unsigned int pname, int param);
typedef void (*PFN_glTexImage2D)(unsigned int target, int level, int internalformat,
                                 int width, int height, int border,
                                 unsigned int format, unsigned int type, const void *data);
typedef void (*PFN_glDeleteTextures)(int n, const unsigned int *textures);
typedef void (*PFN_glGenFramebuffers)(int n, unsigned int *framebuffers);
typedef void (*PFN_glBindFramebuffer)(unsigned int target, unsigned int framebuffer);
typedef void (*PFN_glFramebufferTexture2D)(unsigned int target, unsigned int attachment,
                                           unsigned int textarget, unsigned int texture, int level);
typedef void (*PFN_glDeleteFramebuffers)(int n, const unsigned int *framebuffers);
typedef void (*PFN_glBlitFramebuffer)(int srcX0, int srcY0, int srcX1, int srcY1,
                                      int dstX0, int dstY0, int dstX1, int dstY1,
                                      unsigned int mask, unsigned int filter);
typedef void (*PFN_glFinish)(void);
typedef unsigned int (*PFN_glGetError)(void);
typedef void (*PFN_glEGLImageTargetTexture2DOES)(unsigned int target, void *image);

struct tr_nvenc_dmabuf {
    void *egl_so;
    void *gl_so;
    EGLDisplay dpy;
    EGLContext ctx;
    bool has_modifiers;

    unsigned int src_tex;
    unsigned int dst_tex;
    unsigned int fbos[2];
    CUgraphicsResource cu_res;

    PFN_eglInitialize eglInitialize;
    PFN_eglTerminate eglTerminate;
    PFN_eglQueryString eglQueryString;
    PFN_eglBindAPI eglBindAPI;
    PFN_eglCreateContext eglCreateContext;
    PFN_eglDestroyContext eglDestroyContext;
    PFN_eglMakeCurrent eglMakeCurrent;
    PFN_eglCreateImageKHR eglCreateImageKHR;
    PFN_eglDestroyImageKHR eglDestroyImageKHR;

    PFN_glGenTextures glGenTextures;
    PFN_glBindTexture glBindTexture;
    PFN_glTexParameteri glTexParameteri;
    PFN_glTexImage2D glTexImage2D;
    PFN_glDeleteTextures glDeleteTextures;
    PFN_glGenFramebuffers glGenFramebuffers;
    PFN_glBindFramebuffer glBindFramebuffer;
    PFN_glFramebufferTexture2D glFramebufferTexture2D;
    PFN_glDeleteFramebuffers glDeleteFramebuffers;
    PFN_glBlitFramebuffer glBlitFramebuffer;
    PFN_glFinish glFinish;
    PFN_glGetError glGetError;
    PFN_glEGLImageTargetTexture2DOES glEGLImageTargetTexture2DOES;
};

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

static void *resolve_gl(PFN_eglGetProcAddress get_proc, void *gl_so, const char *name) {
    void *fn = get_proc ? get_proc(name) : NULL;
    if (!fn && gl_so) fn = dlsym(gl_so, name);
    return fn;
}

static bool init_nvidia_egl_display(tr_nvenc_dmabuf_t *d, EGLDisplay dpy) {
    if (dpy == TR_EGL_NO_DISPLAY) return false;
    EGLint major = 0, minor = 0;
    if (!d->eglInitialize(dpy, &major, &minor)) return false;

    const char *vendor = d->eglQueryString(dpy, TR_EGL_VENDOR);
    const char *exts = d->eglQueryString(dpy, TR_EGL_EXTENSIONS);
    bool is_nvidia = (vendor && strstr(vendor, "NVIDIA") != NULL);
    bool has_dmabuf = has_ext(exts, "EGL_EXT_image_dma_buf_import");
    if (!is_nvidia || !has_dmabuf) {
        d->eglTerminate(dpy);
        return false;
    }
    d->dpy = dpy;
    d->has_modifiers = has_ext(exts, "EGL_EXT_image_dma_buf_import_modifiers");
    return true;
}

tr_nvenc_dmabuf_t *tr_nvenc_dmabuf_create(const nvenc_libs_t *libs, uint32_t width, uint32_t height) {
    if (!libs || !libs->cuGraphicsGLRegisterImage ||
        !libs->cuGraphicsUnregisterResource ||
        !libs->cuGraphicsMapResources ||
        !libs->cuGraphicsUnmapResources ||
        !libs->cuGraphicsSubResourceGetMappedArray) {
        return NULL;
    }
    const char *disable = getenv("TAILREMOTE_NVENC_NO_DMABUF");
    if (disable && strcmp(disable, "1") == 0) {
        return NULL;
    }

    tr_nvenc_dmabuf_t *d = (tr_nvenc_dmabuf_t *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->dpy = TR_EGL_NO_DISPLAY;
    d->ctx = TR_EGL_NO_CONTEXT;

    d->egl_so = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!d->egl_so) {
        free(d);
        return NULL;
    }
    d->gl_so = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!d->gl_so) {
        d->gl_so = dlopen("libOpenGL.so.0", RTLD_LAZY | RTLD_LOCAL);
    }

    PFN_eglGetProcAddress get_proc = (PFN_eglGetProcAddress)dlsym(d->egl_so, "eglGetProcAddress");
    d->eglInitialize = (PFN_eglInitialize)dlsym(d->egl_so, "eglInitialize");
    d->eglTerminate = (PFN_eglTerminate)dlsym(d->egl_so, "eglTerminate");
    d->eglQueryString = (PFN_eglQueryString)dlsym(d->egl_so, "eglQueryString");
    d->eglBindAPI = (PFN_eglBindAPI)dlsym(d->egl_so, "eglBindAPI");
    d->eglCreateContext = (PFN_eglCreateContext)dlsym(d->egl_so, "eglCreateContext");
    d->eglDestroyContext = (PFN_eglDestroyContext)dlsym(d->egl_so, "eglDestroyContext");
    d->eglMakeCurrent = (PFN_eglMakeCurrent)dlsym(d->egl_so, "eglMakeCurrent");
    d->eglCreateImageKHR = get_proc
        ? (PFN_eglCreateImageKHR)get_proc("eglCreateImageKHR")
        : NULL;
    d->eglDestroyImageKHR = get_proc
        ? (PFN_eglDestroyImageKHR)get_proc("eglDestroyImageKHR")
        : NULL;

    d->glGenTextures = (PFN_glGenTextures)resolve_gl(get_proc, d->gl_so, "glGenTextures");
    d->glBindTexture = (PFN_glBindTexture)resolve_gl(get_proc, d->gl_so, "glBindTexture");
    d->glTexParameteri = (PFN_glTexParameteri)resolve_gl(get_proc, d->gl_so, "glTexParameteri");
    d->glTexImage2D = (PFN_glTexImage2D)resolve_gl(get_proc, d->gl_so, "glTexImage2D");
    d->glDeleteTextures = (PFN_glDeleteTextures)resolve_gl(get_proc, d->gl_so, "glDeleteTextures");
    d->glGenFramebuffers = (PFN_glGenFramebuffers)resolve_gl(get_proc, d->gl_so, "glGenFramebuffers");
    d->glBindFramebuffer = (PFN_glBindFramebuffer)resolve_gl(get_proc, d->gl_so, "glBindFramebuffer");
    d->glFramebufferTexture2D = (PFN_glFramebufferTexture2D)resolve_gl(get_proc, d->gl_so, "glFramebufferTexture2D");
    d->glDeleteFramebuffers = (PFN_glDeleteFramebuffers)resolve_gl(get_proc, d->gl_so, "glDeleteFramebuffers");
    d->glBlitFramebuffer = (PFN_glBlitFramebuffer)resolve_gl(get_proc, d->gl_so, "glBlitFramebuffer");
    d->glFinish = (PFN_glFinish)resolve_gl(get_proc, d->gl_so, "glFinish");
    d->glGetError = (PFN_glGetError)resolve_gl(get_proc, d->gl_so, "glGetError");
    d->glEGLImageTargetTexture2DOES = (PFN_glEGLImageTargetTexture2DOES)resolve_gl(
        get_proc, d->gl_so, "glEGLImageTargetTexture2DOES");

    if (!d->eglInitialize || !d->eglTerminate || !d->eglQueryString ||
        !d->eglBindAPI || !d->eglCreateContext || !d->eglDestroyContext ||
        !d->eglMakeCurrent || !d->eglCreateImageKHR || !d->eglDestroyImageKHR ||
        !d->glGenTextures || !d->glBindTexture || !d->glTexParameteri ||
        !d->glTexImage2D || !d->glDeleteTextures || !d->glGenFramebuffers ||
        !d->glBindFramebuffer || !d->glFramebufferTexture2D || !d->glDeleteFramebuffers ||
        !d->glBlitFramebuffer || !d->glFinish || !d->glGetError ||
        !d->glEGLImageTargetTexture2DOES) {
        tr_nvenc_dmabuf_destroy(d, libs);
        return NULL;
    }

    PFN_eglQueryDevicesEXT query_devices = get_proc
        ? (PFN_eglQueryDevicesEXT)get_proc("eglQueryDevicesEXT")
        : NULL;
    PFN_eglGetPlatformDisplayEXT get_platform_dpy = get_proc
        ? (PFN_eglGetPlatformDisplayEXT)get_proc("eglGetPlatformDisplayEXT")
        : NULL;

    if (query_devices && get_platform_dpy) {
        EGLDeviceEXT devs[16];
        EGLint ndevs = 0;
        if (query_devices(16, devs, &ndevs) && ndevs > 0) {
            for (EGLint i = 0; i < ndevs; ++i) {
                EGLDisplay cand = get_platform_dpy(TR_EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                if (init_nvidia_egl_display(d, cand)) {
                    break;
                }
            }
        }
    }

    if (d->dpy == TR_EGL_NO_DISPLAY) {
        tr_nvenc_dmabuf_destroy(d, libs);
        return NULL;
    }

    if (!d->eglBindAPI(TR_EGL_OPENGL_API)) {
        tr_nvenc_dmabuf_destroy(d, libs);
        return NULL;
    }
    d->ctx = d->eglCreateContext(d->dpy, NULL, TR_EGL_NO_CONTEXT, NULL);
    if (d->ctx == TR_EGL_NO_CONTEXT) {
        tr_nvenc_dmabuf_destroy(d, libs);
        return NULL;
    }

    if (width > 0 && height > 0) {
        if (!d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, d->ctx)) {
            tr_nvenc_dmabuf_destroy(d, libs);
            return NULL;
        }
        /* Clear any stale GL error state before creating resources. */
        while (d->glGetError() != 0u) {}

        d->glGenTextures(1, &d->src_tex);
        d->glGenTextures(1, &d->dst_tex);
        d->glGenFramebuffers(2, d->fbos);

        d->glBindTexture(TR_GL_TEXTURE_2D, d->dst_tex);
        d->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MIN_FILTER, TR_GL_LINEAR);
        d->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MAG_FILTER, TR_GL_LINEAR);
        d->glTexImage2D(TR_GL_TEXTURE_2D, 0, TR_GL_RGBA8, (int)width, (int)height, 0,
                        TR_GL_RGBA, TR_GL_UNSIGNED_BYTE, NULL);

        d->glBindTexture(TR_GL_TEXTURE_2D, d->src_tex);
        d->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MIN_FILTER, TR_GL_LINEAR);
        d->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MAG_FILTER, TR_GL_LINEAR);

        if (d->glGetError() != 0u || !d->src_tex || !d->dst_tex || !d->fbos[0] || !d->fbos[1]) {
            (void)d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
            tr_nvenc_dmabuf_destroy(d, libs);
            return NULL;
        }

        CUresult cu_rc = libs->cuGraphicsGLRegisterImage(
            &d->cu_res, d->dst_tex, TR_GL_TEXTURE_2D, CU_GRAPHICS_REGISTER_FLAGS_READ_ONLY);
        (void)d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
        if (cu_rc != CUDA_SUCCESS || !d->cu_res) {
            fprintf(stderr, "[nvenc-dmabuf] cuGraphicsGLRegisterImage failed: %d\n", (int)cu_rc);
            tr_nvenc_dmabuf_destroy(d, libs);
            return NULL;
        }
    }

    return d;
}

void tr_nvenc_dmabuf_destroy(tr_nvenc_dmabuf_t *d, const nvenc_libs_t *libs) {
    if (!d) return;
    bool made_current = false;
    if (d->dpy != TR_EGL_NO_DISPLAY && d->ctx != TR_EGL_NO_CONTEXT && d->eglMakeCurrent) {
        made_current = (d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, d->ctx) != 0);
    }
    if (d->cu_res && libs && libs->cuGraphicsUnregisterResource) {
        (void)libs->cuGraphicsUnregisterResource(d->cu_res);
        d->cu_res = NULL;
    }
    if (made_current) {
        if (d->fbos[0] || d->fbos[1]) {
            if (d->glDeleteFramebuffers) d->glDeleteFramebuffers(2, d->fbos);
            d->fbos[0] = d->fbos[1] = 0;
        }
        if (d->src_tex) {
            if (d->glDeleteTextures) d->glDeleteTextures(1, &d->src_tex);
            d->src_tex = 0;
        }
        if (d->dst_tex) {
            if (d->glDeleteTextures) d->glDeleteTextures(1, &d->dst_tex);
            d->dst_tex = 0;
        }
        (void)d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
    }
    if (d->dpy != TR_EGL_NO_DISPLAY && d->ctx != TR_EGL_NO_CONTEXT && d->eglDestroyContext) {
        d->eglDestroyContext(d->dpy, d->ctx);
        d->ctx = TR_EGL_NO_CONTEXT;
    }
    if (d->dpy != TR_EGL_NO_DISPLAY && d->eglTerminate) {
        d->eglTerminate(d->dpy);
        d->dpy = TR_EGL_NO_DISPLAY;
    }
    if (d->gl_so) {
        dlclose(d->gl_so);
        d->gl_so = NULL;
    }
    if (d->egl_so) {
        dlclose(d->egl_so);
        d->egl_so = NULL;
    }
    free(d);
}

static bool is_supported_sdr_dmabuf_format(uint32_t fmt) {
    return fmt == TR_DRM_FORMAT_XRGB8888 ||
           fmt == TR_DRM_FORMAT_ARGB8888 ||
           fmt == TR_DRM_FORMAT_XBGR8888 ||
           fmt == TR_DRM_FORMAT_ABGR8888;
}

int tr_nvenc_dmabuf_upload(tr_nvenc_ctx_t *enc, const tr_frame_t *frame) {
    if (!enc || !enc->dmabuf || !enc->dmabuf->cu_res || !frame || !frame->is_dmabuf || enc->hdr) {
        return -1;
    }
    if (!is_supported_sdr_dmabuf_format(frame->drm_format)) {
        return -1;
    }

    int fd = (frame->dmabuf_num_planes > 0 && frame->dmabuf_plane_fds[0] >= 0)
        ? frame->dmabuf_plane_fds[0]
        : frame->dmabuf_fd;
    uint32_t offset = (frame->dmabuf_num_planes > 0) ? frame->dmabuf_plane_offsets[0] : 0u;
    uint32_t pitch = (frame->dmabuf_num_planes > 0 && frame->dmabuf_plane_strides[0] > 0)
        ? frame->dmabuf_plane_strides[0]
        : frame->stride;
    if (fd < 0 || pitch == 0 || frame->width == 0 || frame->height == 0) {
        return -1;
    }

    tr_nvenc_dmabuf_t *d = enc->dmabuf;
    if (!d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, d->ctx)) {
        fprintf(stderr, "[nvenc-dmabuf] eglMakeCurrent failed\n");
        return -1;
    }

    int rc = -1;
    EGLImageKHR img = TR_EGL_NO_IMAGE_KHR;
    bool cu_mapped = false;

    EGLint attrs[20];
    int a = 0;
    attrs[a++] = TR_EGL_WIDTH;
    attrs[a++] = (EGLint)frame->width;
    attrs[a++] = TR_EGL_HEIGHT;
    attrs[a++] = (EGLint)frame->height;
    attrs[a++] = TR_EGL_LINUX_DRM_FOURCC_EXT;
    attrs[a++] = (EGLint)frame->drm_format;
    attrs[a++] = TR_EGL_DMA_BUF_PLANE0_FD_EXT;
    attrs[a++] = (EGLint)fd;
    attrs[a++] = TR_EGL_DMA_BUF_PLANE0_OFFSET_EXT;
    attrs[a++] = (EGLint)offset;
    attrs[a++] = TR_EGL_DMA_BUF_PLANE0_PITCH_EXT;
    attrs[a++] = (EGLint)pitch;
    if (d->has_modifiers && frame->drm_modifier != TR_DRM_FORMAT_MOD_INVALID) {
        attrs[a++] = TR_EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
        attrs[a++] = (EGLint)(frame->drm_modifier & 0xffffffffu);
        attrs[a++] = TR_EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
        attrs[a++] = (EGLint)(frame->drm_modifier >> 32);
    }
    attrs[a++] = TR_EGL_NONE;

    img = d->eglCreateImageKHR(d->dpy, TR_EGL_NO_CONTEXT,
                               TR_EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    if (img == TR_EGL_NO_IMAGE_KHR) {
        fprintf(stderr, "[nvenc-dmabuf] eglCreateImageKHR failed\n");
        goto done;
    }

    while (d->glGetError() != 0u) {}
    d->glBindTexture(TR_GL_TEXTURE_2D, d->src_tex);
    d->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MIN_FILTER, TR_GL_LINEAR);
    d->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MAG_FILTER, TR_GL_LINEAR);
    d->glEGLImageTargetTexture2DOES(TR_GL_TEXTURE_2D, img);
    unsigned int gl_err = d->glGetError();
    if (gl_err != 0u) {
        fprintf(stderr, "[nvenc-dmabuf] glEGLImageTargetTexture2DOES failed: 0x%x\n", gl_err);
        goto done;
    }

    d->glBindFramebuffer(TR_GL_READ_FRAMEBUFFER, d->fbos[0]);
    d->glFramebufferTexture2D(TR_GL_READ_FRAMEBUFFER, TR_GL_COLOR_ATTACHMENT0,
                              TR_GL_TEXTURE_2D, d->src_tex, 0);
    d->glBindFramebuffer(TR_GL_DRAW_FRAMEBUFFER, d->fbos[1]);
    d->glFramebufferTexture2D(TR_GL_DRAW_FRAMEBUFFER, TR_GL_COLOR_ATTACHMENT0,
                              TR_GL_TEXTURE_2D, d->dst_tex, 0);

    int sy0 = frame->y_invert ? (int)frame->height : 0;
    int sy1 = frame->y_invert ? 0 : (int)frame->height;
    d->glBlitFramebuffer(0, sy0, (int)frame->width, sy1,
                         0, 0, (int)enc->width, (int)enc->height,
                         TR_GL_COLOR_BUFFER_BIT, TR_GL_LINEAR);
    d->glFinish();
    gl_err = d->glGetError();
    if (gl_err != 0u) {
        fprintf(stderr, "[nvenc-dmabuf] glBlitFramebuffer failed: 0x%x\n", gl_err);
        goto done;
    }

    CUresult cu_rc = enc->libs.cuGraphicsMapResources(1u, &d->cu_res, NULL);
    if (cu_rc != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc-dmabuf] cuGraphicsMapResources failed: %d\n", (int)cu_rc);
        goto done;
    }
    cu_mapped = true;

    CUarray arr = NULL;
    cu_rc = enc->libs.cuGraphicsSubResourceGetMappedArray(&arr, d->cu_res, 0u, 0u);
    if (cu_rc != CUDA_SUCCESS || !arr) {
        fprintf(stderr, "[nvenc-dmabuf] cuGraphicsSubResourceGetMappedArray failed: %d\n", (int)cu_rc);
        goto done;
    }

    CUDA_MEMCPY2D cp;
    memset(&cp, 0, sizeof(cp));
    cp.srcMemoryType = CU_MEMORYTYPE_ARRAY;
    cp.srcArray = arr;
    cp.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    cp.dstDevice = enc->cu_buf;
    cp.dstPitch = enc->cu_pitch;
    cp.WidthInBytes = (size_t)enc->width * 4U;
    cp.Height = enc->height;

    cu_rc = enc->libs.cuMemcpy2DAsync
        ? enc->libs.cuMemcpy2DAsync(&cp, NULL)
        : enc->libs.cuMemcpy2D(&cp);
    if (cu_rc != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc-dmabuf] cuMemcpy2D failed: %d\n", (int)cu_rc);
        goto done;
    }

    rc = 0;

done:
    if (cu_mapped) {
        (void)enc->libs.cuGraphicsUnmapResources(1u, &d->cu_res, NULL);
    }
    if (img != TR_EGL_NO_IMAGE_KHR) {
        d->eglDestroyImageKHR(d->dpy, img);
    }
    (void)d->eglMakeCurrent(d->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
    return rc;
}

bool tr_nvenc_supports_dmabuf(tr_codec_t codec, bool hdr) {
    if (hdr) return false;
    const char *disable = getenv("TAILREMOTE_NVENC_NO_DMABUF");
    if (disable && strcmp(disable, "1") == 0) return false;
    if (!tr_nvenc_supports_codec(codec)) return false;

    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static bool probed = false;
    static bool supported = false;

    pthread_mutex_lock(&mu);
    if (!probed) {
        nvenc_libs_t libs;
        if (tr_nvenc_load_libs(&libs)) {
            tr_nvenc_dmabuf_t *d = tr_nvenc_dmabuf_create(&libs, 0u, 0u);
            supported = (d != NULL);
            tr_nvenc_dmabuf_destroy(d, &libs);
            tr_nvenc_unload_libs(&libs);
        }
        probed = true;
    }
    bool res = supported;
    pthread_mutex_unlock(&mu);
    return res;
}
