#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_nvenc_dmabuf.h"

#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if __has_include(<linux/dma-buf.h>)
#include <linux/dma-buf.h>
#endif

#ifndef DMA_BUF_IOCTL_EXPORT_SYNC_FILE
struct tr_dma_buf_export_sync_file {
    uint32_t flags;
    int32_t fd;
};
#define TR_DMA_BUF_SYNC_READ  (1u << 0)
#define TR_DMA_BUF_BASE       'b'
#define TR_DMA_BUF_IOCTL_EXPORT_SYNC_FILE _IOWR(TR_DMA_BUF_BASE, 2, struct tr_dma_buf_export_sync_file)
#else
#define tr_dma_buf_export_sync_file dma_buf_export_sync_file
#define TR_DMA_BUF_SYNC_READ DMA_BUF_SYNC_READ
#define TR_DMA_BUF_IOCTL_EXPORT_SYNC_FILE DMA_BUF_IOCTL_EXPORT_SYNC_FILE
#endif

/* Minimal EGL / GL constants (zero build-time EGL/GL header dependency). */
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef void *EGLImageKHR;
typedef void *EGLDeviceEXT;
typedef void *EGLSyncKHR;
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;

#define TR_EGL_NO_DISPLAY                   ((EGLDisplay)0)
#define TR_EGL_NO_CONTEXT                   ((EGLContext)0)
#define TR_EGL_NO_SURFACE                   ((EGLSurface)0)
#define TR_EGL_NO_IMAGE_KHR                 ((EGLImageKHR)0)
#define TR_EGL_NO_SYNC_KHR                  ((EGLSyncKHR)0)
#define TR_EGL_NONE                         0x3038
#define TR_EGL_VENDOR                       0x3053
#define TR_EGL_EXTENSIONS                   0x3055
#define TR_EGL_HEIGHT                       0x3056
#define TR_EGL_WIDTH                        0x3057
#define TR_EGL_OPENGL_API                   0x30A2
#define TR_EGL_PLATFORM_DEVICE_EXT          0x313F
#define TR_EGL_DRM_DEVICE_FILE_EXT          0x3233
#define TR_EGL_LINUX_DMA_BUF_EXT            0x3270
#define TR_EGL_LINUX_DRM_FOURCC_EXT         0x3271
#define TR_EGL_DMA_BUF_PLANE0_FD_EXT        0x3272
#define TR_EGL_DMA_BUF_PLANE0_OFFSET_EXT    0x3273
#define TR_EGL_DMA_BUF_PLANE0_PITCH_EXT     0x3274
#define TR_EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT 0x3443
#define TR_EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT 0x3444
#define TR_EGL_SYNC_NATIVE_FENCE_ANDROID    0x3144
#define TR_EGL_SYNC_NATIVE_FENCE_FD_ANDROID 0x3145
#define TR_DRM_FORMAT_MOD_INVALID           0x00ffffffffffffffULL

#define TR_GL_TEXTURE_2D                    0x0DE1u
#define TR_GL_TEXTURE_MIN_FILTER            0x2801u
#define TR_GL_TEXTURE_MAG_FILTER            0x2800u
#define TR_GL_NEAREST                       0x2600
#define TR_GL_LINEAR                        0x2601
#define TR_GL_RGBA8                         0x8058
#define TR_GL_RGBA16                        0x805B
#define TR_GL_RGBA                          0x1908u
#define TR_GL_UNSIGNED_BYTE                 0x1401u
#define TR_GL_UNSIGNED_SHORT                0x1403u
#define TR_GL_READ_FRAMEBUFFER              0x8CA8u
#define TR_GL_DRAW_FRAMEBUFFER              0x8CA9u
#define TR_GL_COLOR_ATTACHMENT0             0x8CE0u
#define TR_GL_COLOR_BUFFER_BIT              0x4000u

#define TR_NVENC_DMABUF_CACHE_SIZE          8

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
typedef const char *(*PFN_eglQueryDeviceStringEXT)(EGLDeviceEXT device, EGLint name);
typedef EGLSyncKHR (*PFN_eglCreateSyncKHR)(EGLDisplay dpy, EGLenum type, const EGLint *attrib_list);
typedef EGLBoolean (*PFN_eglDestroySyncKHR)(EGLDisplay dpy, EGLSyncKHR sync);
typedef EGLint (*PFN_eglWaitSyncKHR)(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags);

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
typedef void (*PFN_glFlush)(void);
typedef unsigned int (*PFN_glGetError)(void);
typedef void (*PFN_glEGLImageTargetTexture2DOES)(unsigned int target, void *image);

typedef struct {
    bool used;
    uint64_t dmabuf_id;
    int fd;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t offset;
    uint32_t drm_format;
    uint64_t drm_modifier;
    EGLImageKHR img;
    unsigned int tex;
    unsigned int fbo;
    uint64_t last_used;
} tr_nvenc_egl_cache_entry_t;

typedef struct {
    bool initialized;
    bool available;
    void *egl_so;
    void *gl_so;
    EGLDisplay dpy;
    bool has_modifiers;
    bool has_native_fence_sync;

    PFN_eglInitialize eglInitialize;
    PFN_eglTerminate eglTerminate;
    PFN_eglQueryString eglQueryString;
    PFN_eglBindAPI eglBindAPI;
    PFN_eglCreateContext eglCreateContext;
    PFN_eglDestroyContext eglDestroyContext;
    PFN_eglMakeCurrent eglMakeCurrent;
    PFN_eglCreateImageKHR eglCreateImageKHR;
    PFN_eglDestroyImageKHR eglDestroyImageKHR;
    PFN_eglCreateSyncKHR eglCreateSyncKHR;
    PFN_eglDestroySyncKHR eglDestroySyncKHR;
    PFN_eglWaitSyncKHR eglWaitSyncKHR;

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
    PFN_glFlush glFlush;
    PFN_glGetError glGetError;
    PFN_glEGLImageTargetTexture2DOES glEGLImageTargetTexture2DOES;
} tr_nvenc_egl_shared_t;

static pthread_mutex_t g_egl_mu = PTHREAD_MUTEX_INITIALIZER;
static tr_nvenc_egl_shared_t g_egl;

static const char k_pack_rgba16_abgr10_ptx[] =
    ".version 6.0\n"
    ".target sm_50\n"
    ".address_size 64\n"
    ".visible .entry pack_rgba16_to_abgr10(\n"
    "    .param .u64 p_src,\n"
    "    .param .u32 p_src_pitch,\n"
    "    .param .u64 p_dst,\n"
    "    .param .u32 p_dst_pitch,\n"
    "    .param .u32 p_w,\n"
    "    .param .u32 p_h\n"
    ") {\n"
    "    .reg .pred %p<3>;\n"
    "    .reg .u32 %r<16>;\n"
    "    .reg .u64 %rd<8>;\n"
    "    mov.u32 %r0, %ctaid.x;\n"
    "    mov.u32 %r1, %ntid.x;\n"
    "    mov.u32 %r2, %tid.x;\n"
    "    mad.lo.u32 %r3, %r0, %r1, %r2;\n"
    "    mov.u32 %r4, %ctaid.y;\n"
    "    mov.u32 %r5, %ntid.y;\n"
    "    mov.u32 %r6, %tid.y;\n"
    "    mad.lo.u32 %r7, %r4, %r5, %r6;\n"
    "    ld.param.u32 %r8, [p_w];\n"
    "    ld.param.u32 %r9, [p_h];\n"
    "    setp.ge.u32 %p0, %r3, %r8;\n"
    "    setp.ge.u32 %p1, %r7, %r9;\n"
    "    or.pred %p2, %p0, %p1;\n"
    "    @%p2 bra DONE;\n"
    "    ld.param.u64 %rd0, [p_src];\n"
    "    ld.param.u32 %r10, [p_src_pitch];\n"
    "    mul.wide.u32 %rd1, %r7, %r10;\n"
    "    add.u64 %rd0, %rd0, %rd1;\n"
    "    mul.wide.u32 %rd2, %r3, 8;\n"
    "    add.u64 %rd0, %rd0, %rd2;\n"
    "    ld.global.v2.u32 {%r11, %r12}, [%rd0];\n"
    "    bfe.u32 %r13, %r11, 6, 10;\n"
    "    bfe.u32 %r14, %r11, 22, 10;\n"
    "    bfe.u32 %r15, %r12, 6, 10;\n"
    "    shl.b32 %r14, %r14, 10;\n"
    "    shl.b32 %r15, %r15, 20;\n"
    "    or.b32 %r13, %r13, %r14;\n"
    "    or.b32 %r13, %r13, %r15;\n"
    "    or.b32 %r13, %r13, 0xc0000000;\n"
    "    ld.param.u64 %rd3, [p_dst];\n"
    "    ld.param.u32 %r10, [p_dst_pitch];\n"
    "    mul.wide.u32 %rd4, %r7, %r10;\n"
    "    add.u64 %rd3, %rd3, %rd4;\n"
    "    mul.wide.u32 %rd5, %r3, 4;\n"
    "    add.u64 %rd3, %rd3, %rd5;\n"
    "    st.global.u32 [%rd3], %r13;\n"
    "DONE:\n"
    "    ret;\n"
    "}\n";

struct tr_nvenc_dmabuf {
    tr_nvenc_egl_shared_t *sh;
    EGLContext ctx;
    bool hdr;

    unsigned int dst_tex;
    unsigned int dst_fbo;
    unsigned int transient_tex;
    unsigned int transient_fbo;
    CUgraphicsResource cu_res;
    CUdeviceptr hdr_staging;
    size_t hdr_staging_pitch;
    CUmodule hdr_pack_mod;
    CUfunction hdr_pack_fn;

    uint64_t use_seq;
    tr_nvenc_egl_cache_entry_t cache[TR_NVENC_DMABUF_CACHE_SIZE];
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

static bool drm_device_file_is_nvidia(const char *drm_file) {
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

static bool init_nvidia_egl_display(tr_nvenc_egl_shared_t *sh, EGLDisplay dpy) {
    if (dpy == TR_EGL_NO_DISPLAY) return false;
    EGLint major = 0, minor = 0;
    if (!sh->eglInitialize(dpy, &major, &minor)) return false;

    const char *vendor = sh->eglQueryString(dpy, TR_EGL_VENDOR);
    const char *exts = sh->eglQueryString(dpy, TR_EGL_EXTENSIONS);
    bool is_nvidia = (vendor && strstr(vendor, "NVIDIA") != NULL);
    bool has_dmabuf = has_ext(exts, "EGL_EXT_image_dma_buf_import");
    if (!is_nvidia || !has_dmabuf) {
        sh->eglTerminate(dpy);
        return false;
    }
    sh->dpy = dpy;
    sh->has_modifiers = has_ext(exts, "EGL_EXT_image_dma_buf_import_modifiers");
    sh->has_native_fence_sync =
        has_ext(exts, "EGL_ANDROID_native_fence_sync") &&
        has_ext(exts, "EGL_KHR_wait_sync") &&
        sh->eglCreateSyncKHR && sh->eglDestroySyncKHR && sh->eglWaitSyncKHR;
    return true;
}

/* Initialize process-wide shared NVIDIA EGLDisplay once; never terminated by per-encoder destroy. */
static tr_nvenc_egl_shared_t *get_shared_egl(void) {
    pthread_mutex_lock(&g_egl_mu);
    if (g_egl.initialized) {
        tr_nvenc_egl_shared_t *ret = g_egl.available ? &g_egl : NULL;
        pthread_mutex_unlock(&g_egl_mu);
        return ret;
    }
    g_egl.initialized = true;
    g_egl.dpy = TR_EGL_NO_DISPLAY;

    g_egl.egl_so = dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g_egl.egl_so) {
        pthread_mutex_unlock(&g_egl_mu);
        return NULL;
    }
    g_egl.gl_so = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g_egl.gl_so) {
        g_egl.gl_so = dlopen("libOpenGL.so.0", RTLD_LAZY | RTLD_LOCAL);
    }

    PFN_eglGetProcAddress get_proc = (PFN_eglGetProcAddress)dlsym(g_egl.egl_so, "eglGetProcAddress");
    g_egl.eglInitialize = (PFN_eglInitialize)dlsym(g_egl.egl_so, "eglInitialize");
    g_egl.eglTerminate = (PFN_eglTerminate)dlsym(g_egl.egl_so, "eglTerminate");
    g_egl.eglQueryString = (PFN_eglQueryString)dlsym(g_egl.egl_so, "eglQueryString");
    g_egl.eglBindAPI = (PFN_eglBindAPI)dlsym(g_egl.egl_so, "eglBindAPI");
    g_egl.eglCreateContext = (PFN_eglCreateContext)dlsym(g_egl.egl_so, "eglCreateContext");
    g_egl.eglDestroyContext = (PFN_eglDestroyContext)dlsym(g_egl.egl_so, "eglDestroyContext");
    g_egl.eglMakeCurrent = (PFN_eglMakeCurrent)dlsym(g_egl.egl_so, "eglMakeCurrent");
    g_egl.eglCreateImageKHR = get_proc
        ? (PFN_eglCreateImageKHR)get_proc("eglCreateImageKHR")
        : NULL;
    g_egl.eglDestroyImageKHR = get_proc
        ? (PFN_eglDestroyImageKHR)get_proc("eglDestroyImageKHR")
        : NULL;
    g_egl.eglCreateSyncKHR = get_proc
        ? (PFN_eglCreateSyncKHR)get_proc("eglCreateSyncKHR")
        : NULL;
    g_egl.eglDestroySyncKHR = get_proc
        ? (PFN_eglDestroySyncKHR)get_proc("eglDestroySyncKHR")
        : NULL;
    g_egl.eglWaitSyncKHR = get_proc
        ? (PFN_eglWaitSyncKHR)get_proc("eglWaitSyncKHR")
        : NULL;

    g_egl.glGenTextures = (PFN_glGenTextures)resolve_gl(get_proc, g_egl.gl_so, "glGenTextures");
    g_egl.glBindTexture = (PFN_glBindTexture)resolve_gl(get_proc, g_egl.gl_so, "glBindTexture");
    g_egl.glTexParameteri = (PFN_glTexParameteri)resolve_gl(get_proc, g_egl.gl_so, "glTexParameteri");
    g_egl.glTexImage2D = (PFN_glTexImage2D)resolve_gl(get_proc, g_egl.gl_so, "glTexImage2D");
    g_egl.glDeleteTextures = (PFN_glDeleteTextures)resolve_gl(get_proc, g_egl.gl_so, "glDeleteTextures");
    g_egl.glGenFramebuffers = (PFN_glGenFramebuffers)resolve_gl(get_proc, g_egl.gl_so, "glGenFramebuffers");
    g_egl.glBindFramebuffer = (PFN_glBindFramebuffer)resolve_gl(get_proc, g_egl.gl_so, "glBindFramebuffer");
    g_egl.glFramebufferTexture2D = (PFN_glFramebufferTexture2D)resolve_gl(get_proc, g_egl.gl_so, "glFramebufferTexture2D");
    g_egl.glDeleteFramebuffers = (PFN_glDeleteFramebuffers)resolve_gl(get_proc, g_egl.gl_so, "glDeleteFramebuffers");
    g_egl.glBlitFramebuffer = (PFN_glBlitFramebuffer)resolve_gl(get_proc, g_egl.gl_so, "glBlitFramebuffer");
    g_egl.glFlush = (PFN_glFlush)resolve_gl(get_proc, g_egl.gl_so, "glFlush");
    g_egl.glGetError = (PFN_glGetError)resolve_gl(get_proc, g_egl.gl_so, "glGetError");
    g_egl.glEGLImageTargetTexture2DOES = (PFN_glEGLImageTargetTexture2DOES)resolve_gl(
        get_proc, g_egl.gl_so, "glEGLImageTargetTexture2DOES");

    if (!g_egl.eglInitialize || !g_egl.eglTerminate || !g_egl.eglQueryString ||
        !g_egl.eglBindAPI || !g_egl.eglCreateContext || !g_egl.eglDestroyContext ||
        !g_egl.eglMakeCurrent || !g_egl.eglCreateImageKHR || !g_egl.eglDestroyImageKHR ||
        !g_egl.glGenTextures || !g_egl.glBindTexture || !g_egl.glTexParameteri ||
        !g_egl.glTexImage2D || !g_egl.glDeleteTextures || !g_egl.glGenFramebuffers ||
        !g_egl.glBindFramebuffer || !g_egl.glFramebufferTexture2D || !g_egl.glDeleteFramebuffers ||
        !g_egl.glBlitFramebuffer || !g_egl.glFlush || !g_egl.glGetError ||
        !g_egl.glEGLImageTargetTexture2DOES) {
        pthread_mutex_unlock(&g_egl_mu);
        return NULL;
    }

    PFN_eglQueryDevicesEXT query_devices = get_proc
        ? (PFN_eglQueryDevicesEXT)get_proc("eglQueryDevicesEXT")
        : NULL;
    PFN_eglGetPlatformDisplayEXT get_platform_dpy = get_proc
        ? (PFN_eglGetPlatformDisplayEXT)get_proc("eglGetPlatformDisplayEXT")
        : NULL;
    PFN_eglQueryDeviceStringEXT query_dev_str = get_proc
        ? (PFN_eglQueryDeviceStringEXT)get_proc("eglQueryDeviceStringEXT")
        : NULL;

    if (query_devices && get_platform_dpy) {
        EGLDeviceEXT devs[16];
        EGLint ndevs = 0;
        if (query_devices(16, devs, &ndevs) && ndevs > 0) {
            /* Pass 1: match NVIDIA DRM device file before initializing EGL (avoids Intel Mesa init). */
            if (query_dev_str) {
                for (EGLint i = 0; i < ndevs; ++i) {
                    const char *drm_file = query_dev_str(devs[i], TR_EGL_DRM_DEVICE_FILE_EXT);
                    if (!drm_device_file_is_nvidia(drm_file)) continue;
                    EGLDisplay cand = get_platform_dpy(TR_EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                    if (init_nvidia_egl_display(&g_egl, cand)) break;
                }
            }
            /* Pass 2: fallback probe only for devices without a known non-NVIDIA DRM node. */
            if (g_egl.dpy == TR_EGL_NO_DISPLAY) {
                for (EGLint i = 0; i < ndevs; ++i) {
                    if (query_dev_str) {
                        const char *drm_file = query_dev_str(devs[i], TR_EGL_DRM_DEVICE_FILE_EXT);
                        if (drm_file && drm_file[0] && !drm_device_file_is_nvidia(drm_file)) continue;
                    }
                    EGLDisplay cand = get_platform_dpy(TR_EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
                    if (init_nvidia_egl_display(&g_egl, cand)) break;
                }
            }
        }
    }

    g_egl.available = (g_egl.dpy != TR_EGL_NO_DISPLAY);
    tr_nvenc_egl_shared_t *ret = g_egl.available ? &g_egl : NULL;
    pthread_mutex_unlock(&g_egl_mu);
    return ret;
}

static void evict_cache_slot(tr_nvenc_dmabuf_t *d, tr_nvenc_egl_cache_entry_t *e) {
    tr_nvenc_egl_shared_t *sh = d->sh;
    if (!e->used) return;
    if (e->fbo) {
        sh->glDeleteFramebuffers(1, &e->fbo);
        e->fbo = 0;
    }
    if (e->tex) {
        sh->glDeleteTextures(1, &e->tex);
        e->tex = 0;
    }
    if (e->img != TR_EGL_NO_IMAGE_KHR) {
        sh->eglDestroyImageKHR(sh->dpy, e->img);
        e->img = TR_EGL_NO_IMAGE_KHR;
    }
    e->used = false;
}

tr_nvenc_dmabuf_t *tr_nvenc_dmabuf_create(const nvenc_libs_t *libs, uint32_t width, uint32_t height, bool hdr) {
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

    if (hdr && (!libs->cuModuleLoadData || !libs->cuModuleGetFunction ||
                !libs->cuLaunchKernel || !libs->cuMemAllocPitch || !libs->cuMemFree)) {
        return NULL;
    }

    tr_nvenc_egl_shared_t *sh = get_shared_egl();
    if (!sh) return NULL;

    tr_nvenc_dmabuf_t *d = (tr_nvenc_dmabuf_t *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->sh = sh;
    d->ctx = TR_EGL_NO_CONTEXT;
    d->hdr = hdr;

    pthread_mutex_lock(&g_egl_mu);
    bool bound = sh->eglBindAPI(TR_EGL_OPENGL_API) != 0;
    if (bound) {
        d->ctx = sh->eglCreateContext(sh->dpy, NULL, TR_EGL_NO_CONTEXT, NULL);
    }
    pthread_mutex_unlock(&g_egl_mu);

    if (d->ctx == TR_EGL_NO_CONTEXT) {
        tr_nvenc_dmabuf_destroy(d, libs);
        return NULL;
    }

    if (width > 0 && height > 0) {
        if (!sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, d->ctx)) {
            tr_nvenc_dmabuf_destroy(d, libs);
            return NULL;
        }
        while (sh->glGetError() != 0u) {}

        sh->glGenTextures(1, &d->dst_tex);
        sh->glGenTextures(1, &d->transient_tex);
        sh->glGenFramebuffers(1, &d->dst_fbo);
        sh->glGenFramebuffers(1, &d->transient_fbo);

        sh->glBindTexture(TR_GL_TEXTURE_2D, d->dst_tex);
        sh->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MIN_FILTER, TR_GL_LINEAR);
        sh->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MAG_FILTER, TR_GL_LINEAR);
        if (hdr) {
            sh->glTexImage2D(TR_GL_TEXTURE_2D, 0, TR_GL_RGBA16, (int)width, (int)height, 0,
                             TR_GL_RGBA, TR_GL_UNSIGNED_SHORT, NULL);
        } else {
            sh->glTexImage2D(TR_GL_TEXTURE_2D, 0, TR_GL_RGBA8, (int)width, (int)height, 0,
                             TR_GL_RGBA, TR_GL_UNSIGNED_BYTE, NULL);
        }

        sh->glBindFramebuffer(TR_GL_DRAW_FRAMEBUFFER, d->dst_fbo);
        sh->glFramebufferTexture2D(TR_GL_DRAW_FRAMEBUFFER, TR_GL_COLOR_ATTACHMENT0,
                                   TR_GL_TEXTURE_2D, d->dst_tex, 0);

        sh->glBindTexture(TR_GL_TEXTURE_2D, d->transient_tex);
        sh->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MIN_FILTER, TR_GL_LINEAR);
        sh->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MAG_FILTER, TR_GL_LINEAR);

        if (sh->glGetError() != 0u || !d->dst_tex || !d->dst_fbo ||
            !d->transient_tex || !d->transient_fbo) {
            (void)sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
            tr_nvenc_dmabuf_destroy(d, libs);
            return NULL;
        }

        CUresult cu_rc = libs->cuGraphicsGLRegisterImage(
            &d->cu_res, d->dst_tex, TR_GL_TEXTURE_2D, CU_GRAPHICS_REGISTER_FLAGS_READ_ONLY);
        (void)sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
        if (cu_rc != CUDA_SUCCESS || !d->cu_res) {
            fprintf(stderr, "[nvenc-dmabuf] cuGraphicsGLRegisterImage failed: %d\n", (int)cu_rc);
            tr_nvenc_dmabuf_destroy(d, libs);
            return NULL;
        }

        if (hdr) {
            cu_rc = libs->cuMemAllocPitch(&d->hdr_staging, &d->hdr_staging_pitch,
                                          (size_t)width * 8U, height, 16U);
            if (cu_rc != CUDA_SUCCESS || !d->hdr_staging) {
                fprintf(stderr, "[nvenc-dmabuf] cuMemAllocPitch(hdr_staging) failed: %d\n", (int)cu_rc);
                tr_nvenc_dmabuf_destroy(d, libs);
                return NULL;
            }
            cu_rc = libs->cuModuleLoadData(&d->hdr_pack_mod, k_pack_rgba16_abgr10_ptx);
            if (cu_rc != CUDA_SUCCESS || !d->hdr_pack_mod) {
                fprintf(stderr, "[nvenc-dmabuf] cuModuleLoadData(hdr_pack) failed: %d\n", (int)cu_rc);
                tr_nvenc_dmabuf_destroy(d, libs);
                return NULL;
            }
            cu_rc = libs->cuModuleGetFunction(&d->hdr_pack_fn, d->hdr_pack_mod, "pack_rgba16_to_abgr10");
            if (cu_rc != CUDA_SUCCESS || !d->hdr_pack_fn) {
                fprintf(stderr, "[nvenc-dmabuf] cuModuleGetFunction(hdr_pack) failed: %d\n", (int)cu_rc);
                tr_nvenc_dmabuf_destroy(d, libs);
                return NULL;
            }
        }
    }

    return d;
}

void tr_nvenc_dmabuf_destroy(tr_nvenc_dmabuf_t *d, const nvenc_libs_t *libs) {
    if (!d) return;
    tr_nvenc_egl_shared_t *sh = d->sh;
    bool made_current = false;
    if (sh && sh->dpy != TR_EGL_NO_DISPLAY && d->ctx != TR_EGL_NO_CONTEXT && sh->eglMakeCurrent) {
        made_current = (sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, d->ctx) != 0);
    }
    if (d->cu_res && libs && libs->cuGraphicsUnregisterResource) {
        (void)libs->cuGraphicsUnregisterResource(d->cu_res);
        d->cu_res = NULL;
    }
    if (d->hdr_staging && libs && libs->cuMemFree) {
        (void)libs->cuMemFree(d->hdr_staging);
        d->hdr_staging = 0;
        d->hdr_staging_pitch = 0;
    }
    if (d->hdr_pack_mod && libs && libs->cuModuleUnload) {
        (void)libs->cuModuleUnload(d->hdr_pack_mod);
        d->hdr_pack_mod = NULL;
        d->hdr_pack_fn = NULL;
    }
    if (made_current) {
        for (int i = 0; i < TR_NVENC_DMABUF_CACHE_SIZE; ++i) {
            evict_cache_slot(d, &d->cache[i]);
        }
        if (d->dst_fbo) {
            sh->glDeleteFramebuffers(1, &d->dst_fbo);
            d->dst_fbo = 0;
        }
        if (d->transient_fbo) {
            sh->glDeleteFramebuffers(1, &d->transient_fbo);
            d->transient_fbo = 0;
        }
        if (d->dst_tex) {
            sh->glDeleteTextures(1, &d->dst_tex);
            d->dst_tex = 0;
        }
        if (d->transient_tex) {
            sh->glDeleteTextures(1, &d->transient_tex);
            d->transient_tex = 0;
        }
        (void)sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
    }
    if (sh && sh->dpy != TR_EGL_NO_DISPLAY && d->ctx != TR_EGL_NO_CONTEXT && sh->eglDestroyContext) {
        pthread_mutex_lock(&g_egl_mu);
        sh->eglDestroyContext(sh->dpy, d->ctx);
        pthread_mutex_unlock(&g_egl_mu);
        d->ctx = TR_EGL_NO_CONTEXT;
    }
    free(d);
}

static bool is_supported_sdr_dmabuf_format(uint32_t fmt) {
    return fmt == TR_DRM_FORMAT_XRGB8888 ||
           fmt == TR_DRM_FORMAT_ARGB8888 ||
           fmt == TR_DRM_FORMAT_XBGR8888 ||
           fmt == TR_DRM_FORMAT_ABGR8888;
}

static bool is_supported_hdr_dmabuf_format(uint32_t fmt) {
    return fmt == TR_DRM_FORMAT_ABGR2101010 ||
           fmt == TR_DRM_FORMAT_XBGR2101010;
}

static EGLImageKHR import_dmabuf_image(tr_nvenc_egl_shared_t *sh, const tr_frame_t *frame,
                                       int fd, uint32_t offset, uint32_t pitch) {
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
    if (sh->has_modifiers && frame->drm_modifier != TR_DRM_FORMAT_MOD_INVALID) {
        attrs[a++] = TR_EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
        attrs[a++] = (EGLint)(frame->drm_modifier & 0xffffffffu);
        attrs[a++] = TR_EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
        attrs[a++] = (EGLint)(frame->drm_modifier >> 32);
    }
    attrs[a++] = TR_EGL_NONE;

    return sh->eglCreateImageKHR(sh->dpy, TR_EGL_NO_CONTEXT,
                                 TR_EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
}

static void sync_dmabuf_read(tr_nvenc_egl_shared_t *sh, int fd) {
    struct tr_dma_buf_export_sync_file esf;
    memset(&esf, 0, sizeof(esf));
    esf.flags = TR_DMA_BUF_SYNC_READ;
    esf.fd = -1;
    if (ioctl(fd, TR_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &esf) != 0 || esf.fd < 0) {
        return;
    }
    if (sh->has_native_fence_sync) {
        EGLint sync_attrs[] = {
            TR_EGL_SYNC_NATIVE_FENCE_FD_ANDROID, esf.fd,
            TR_EGL_NONE
        };
        EGLSyncKHR sync = sh->eglCreateSyncKHR(sh->dpy, TR_EGL_SYNC_NATIVE_FENCE_ANDROID, sync_attrs);
        if (sync != TR_EGL_NO_SYNC_KHR) {
            /* EGL takes ownership of esf.fd on success. */
            (void)sh->eglWaitSyncKHR(sh->dpy, sync, 0);
            (void)sh->eglDestroySyncKHR(sh->dpy, sync);
            return;
        }
    }
    struct pollfd pfd = { .fd = esf.fd, .events = POLLIN, .revents = 0 };
    (void)poll(&pfd, 1, 16);
    close(esf.fd);
}

int tr_nvenc_dmabuf_upload(tr_nvenc_ctx_t *enc, const tr_frame_t *frame) {
    if (!enc || !enc->dmabuf || !enc->dmabuf->cu_res || !frame || !frame->is_dmabuf) {
        return -1;
    }
    if (enc->hdr) {
        if (!enc->dmabuf->hdr || !is_supported_hdr_dmabuf_format(frame->drm_format)) return -1;
    } else {
        if (enc->dmabuf->hdr || !is_supported_sdr_dmabuf_format(frame->drm_format)) return -1;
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
    tr_nvenc_egl_shared_t *sh = d->sh;
    if (!sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, d->ctx)) {
        fprintf(stderr, "[nvenc-dmabuf] eglMakeCurrent failed\n");
        return -1;
    }

    int rc = -1;
    EGLImageKHR transient_img = TR_EGL_NO_IMAGE_KHR;
    unsigned int read_fbo = 0;
    bool cu_mapped = false;

    if (frame->dmabuf_id != 0) {
        int hit = -1;
        int lru = 0;
        for (int i = 0; i < TR_NVENC_DMABUF_CACHE_SIZE; ++i) {
            const tr_nvenc_egl_cache_entry_t *e = &d->cache[i];
            if (e->used &&
                e->dmabuf_id == frame->dmabuf_id &&
                e->fd == fd &&
                e->width == frame->width &&
                e->height == frame->height &&
                e->stride == pitch &&
                e->offset == offset &&
                e->drm_format == frame->drm_format &&
                e->drm_modifier == frame->drm_modifier) {
                hit = i;
                break;
            }
            if (!d->cache[i].used) {
                lru = i;
            } else if (d->cache[lru].used && e->last_used < d->cache[lru].last_used) {
                lru = i;
            }
        }
        if (hit >= 0) {
            d->cache[hit].last_used = ++d->use_seq;
            read_fbo = d->cache[hit].fbo;
        } else {
            tr_nvenc_egl_cache_entry_t *slot = &d->cache[lru];
            evict_cache_slot(d, slot);

            EGLImageKHR img = import_dmabuf_image(sh, frame, fd, offset, pitch);
            if (img == TR_EGL_NO_IMAGE_KHR) {
                fprintf(stderr, "[nvenc-dmabuf] eglCreateImageKHR failed\n");
                goto done;
            }
            while (sh->glGetError() != 0u) {}
            unsigned int tex = 0, fbo = 0;
            sh->glGenTextures(1, &tex);
            sh->glGenFramebuffers(1, &fbo);
            sh->glBindTexture(TR_GL_TEXTURE_2D, tex);
            sh->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MIN_FILTER, TR_GL_LINEAR);
            sh->glTexParameteri(TR_GL_TEXTURE_2D, TR_GL_TEXTURE_MAG_FILTER, TR_GL_LINEAR);
            sh->glEGLImageTargetTexture2DOES(TR_GL_TEXTURE_2D, img);
            sh->glBindFramebuffer(TR_GL_READ_FRAMEBUFFER, fbo);
            sh->glFramebufferTexture2D(TR_GL_READ_FRAMEBUFFER, TR_GL_COLOR_ATTACHMENT0,
                                       TR_GL_TEXTURE_2D, tex, 0);
            unsigned int gl_err = sh->glGetError();
            if (gl_err != 0u || !tex || !fbo) {
                fprintf(stderr, "[nvenc-dmabuf] EGLImage cache import failed: 0x%x\n", gl_err);
                if (fbo) sh->glDeleteFramebuffers(1, &fbo);
                if (tex) sh->glDeleteTextures(1, &tex);
                sh->eglDestroyImageKHR(sh->dpy, img);
                goto done;
            }
            slot->used = true;
            slot->dmabuf_id = frame->dmabuf_id;
            slot->fd = fd;
            slot->width = frame->width;
            slot->height = frame->height;
            slot->stride = pitch;
            slot->offset = offset;
            slot->drm_format = frame->drm_format;
            slot->drm_modifier = frame->drm_modifier;
            slot->img = img;
            slot->tex = tex;
            slot->fbo = fbo;
            slot->last_used = ++d->use_seq;
            read_fbo = fbo;
        }
    } else {
        transient_img = import_dmabuf_image(sh, frame, fd, offset, pitch);
        if (transient_img == TR_EGL_NO_IMAGE_KHR) {
            fprintf(stderr, "[nvenc-dmabuf] eglCreateImageKHR failed\n");
            goto done;
        }
        while (sh->glGetError() != 0u) {}
        sh->glBindTexture(TR_GL_TEXTURE_2D, d->transient_tex);
        sh->glEGLImageTargetTexture2DOES(TR_GL_TEXTURE_2D, transient_img);
        unsigned int gl_err = sh->glGetError();
        if (gl_err != 0u) {
            fprintf(stderr, "[nvenc-dmabuf] glEGLImageTargetTexture2DOES failed: 0x%x\n", gl_err);
            goto done;
        }
        sh->glBindFramebuffer(TR_GL_READ_FRAMEBUFFER, d->transient_fbo);
        sh->glFramebufferTexture2D(TR_GL_READ_FRAMEBUFFER, TR_GL_COLOR_ATTACHMENT0,
                                   TR_GL_TEXTURE_2D, d->transient_tex, 0);
        read_fbo = d->transient_fbo;
    }

    sync_dmabuf_read(sh, fd);

    sh->glBindFramebuffer(TR_GL_READ_FRAMEBUFFER, read_fbo);
    sh->glBindFramebuffer(TR_GL_DRAW_FRAMEBUFFER, d->dst_fbo);

    int sy0 = frame->y_invert ? (int)frame->height : 0;
    int sy1 = frame->y_invert ? 0 : (int)frame->height;
    unsigned int filter = (frame->width == enc->width && frame->height == enc->height)
        ? TR_GL_NEAREST
        : TR_GL_LINEAR;
    sh->glBlitFramebuffer(0, sy0, (int)frame->width, sy1,
                          0, 0, (int)enc->width, (int)enc->height,
                          TR_GL_COLOR_BUFFER_BIT, filter);
    sh->glFlush();

    CUresult cu_rc = enc->libs.cuGraphicsMapResources(1u, &d->cu_res, enc->cu_stream);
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
    if (d->hdr) {
        cp.dstDevice = d->hdr_staging;
        cp.dstPitch = d->hdr_staging_pitch;
        cp.WidthInBytes = (size_t)enc->width * 8U;
        cp.Height = enc->height;
    } else {
        cp.dstDevice = enc->cu_buf;
        cp.dstPitch = enc->cu_pitch;
        cp.WidthInBytes = (size_t)enc->width * 4U;
        cp.Height = enc->height;
    }

    cu_rc = enc->libs.cuMemcpy2DAsync
        ? enc->libs.cuMemcpy2DAsync(&cp, enc->cu_stream)
        : enc->libs.cuMemcpy2D(&cp);
    if (cu_rc != CUDA_SUCCESS) {
        fprintf(stderr, "[nvenc-dmabuf] cuMemcpy2D failed: %d\n", (int)cu_rc);
        goto done;
    }

    if (d->hdr) {
        uint64_t src_ptr = (uint64_t)d->hdr_staging;
        uint32_t src_pitch = (uint32_t)d->hdr_staging_pitch;
        uint64_t dst_ptr = (uint64_t)enc->cu_buf;
        uint32_t dst_pitch = (uint32_t)enc->cu_pitch;
        uint32_t w = enc->width;
        uint32_t h = enc->height;
        void *params[] = { &src_ptr, &src_pitch, &dst_ptr, &dst_pitch, &w, &h };
        unsigned int gx = (w + 15U) / 16U;
        unsigned int gy = (h + 15U) / 16U;
        cu_rc = enc->libs.cuLaunchKernel(d->hdr_pack_fn, gx, gy, 1U, 16U, 16U, 1U,
                                         0U, enc->cu_stream, params, NULL);
        if (cu_rc != CUDA_SUCCESS) {
            fprintf(stderr, "[nvenc-dmabuf] cuLaunchKernel(hdr_pack) failed: %d\n", (int)cu_rc);
            goto done;
        }
    }

    rc = 0;

done:
    if (cu_mapped) {
        (void)enc->libs.cuGraphicsUnmapResources(1u, &d->cu_res, enc->cu_stream);
    }
    if (transient_img != TR_EGL_NO_IMAGE_KHR) {
        sh->eglDestroyImageKHR(sh->dpy, transient_img);
    }
    (void)sh->eglMakeCurrent(sh->dpy, TR_EGL_NO_SURFACE, TR_EGL_NO_SURFACE, TR_EGL_NO_CONTEXT);
    return rc;
}

bool tr_nvenc_supports_dmabuf(tr_codec_t codec, bool hdr) {
    if (hdr && codec != TR_CODEC_HEVC) return false;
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
            tr_nvenc_dmabuf_t *d = tr_nvenc_dmabuf_create(&libs, 0u, 0u, false);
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
