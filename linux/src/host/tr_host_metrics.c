#include "tr_host_internal.h"
#include "util/tr_diag.h"
#include "util/tr_telemetry.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void buf_appendf(char *buf, size_t cap, size_t *pos, const char *fmt, ...) {
    if (!buf || cap == 0 || *pos >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t avail = cap - 1 - *pos;
        *pos += ((size_t)n < avail) ? (size_t)n : avail;
    }
}

static void write_label_escaped(char *buf, size_t cap, size_t *pos, const char *s) {
    if (!s) return;
    for (; *s && *pos + 2 < cap; ++s) {
        if (*s == '\\' || *s == '"' || *s == '\n') {
            buf[(*pos)++] = '\\';
            buf[(*pos)++] = (*s == '\n') ? 'n' : *s;
        } else {
            buf[(*pos)++] = *s;
        }
    }
    buf[*pos] = '\0';
}

void tr_host_handle_metrics(tr_host_t *host, tailhttp_conn_t *conn) {
    tr_display_t displays[TR_MAX_DISPLAYS];
    int disp_count = tr_capture_list_displays_cached(displays, TR_MAX_DISPLAYS);
    if (disp_count < 0) disp_count = 0;

    char buf[16384];
    size_t pos = 0;
    buf[0] = '\0';

    buf_appendf(buf, sizeof(buf), &pos,
                "# HELP tailremote_up Whether the TailRemote host HTTP server is up.\n"
                "# TYPE tailremote_up gauge\n"
                "tailremote_up 1\n"
                "# HELP tailremote_info TailRemote host build information.\n"
                "# TYPE tailremote_info gauge\n"
                "tailremote_info{version=\"");
    write_label_escaped(buf, sizeof(buf), &pos, TAILREMOTE_VERSION);
    buf_appendf(buf, sizeof(buf), &pos, "\",pkg=\"");
    write_label_escaped(buf, sizeof(buf), &pos, tr_diag_detect_pkg_source());
    buf_appendf(buf, sizeof(buf), &pos, "\"} 1\n"
                "# HELP tailremote_displays_total Number of displays exposed by the host.\n"
                "# TYPE tailremote_displays_total gauge\n"
                "tailremote_displays_total %d\n"
                "# HELP tailremote_portal_timeouts_total Total xdg-desktop-portal Start timeouts.\n"
                "# TYPE tailremote_portal_timeouts_total counter\n"
                "tailremote_portal_timeouts_total %llu\n",
                disp_count,
                (unsigned long long)tr_telemetry_portal_timeouts());

    typedef struct {
        char codec[16];
        char encoder[64];
        char capture[16];
        bool direct;
        uint64_t frames;
        double encode_sec;
        uint32_t bitrate_bps;
        int fps;
        uint32_t width;
        uint32_t height;
    } sess_snap_t;
    sess_snap_t snaps[TR_MAX_SESSIONS];
    int active = 0;

    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s) continue;
        sess_snap_t *sn = &snaps[active++];
        memset(sn, 0, sizeof(*sn));
        pthread_mutex_lock(&s->media_mu);
        snprintf(sn->codec, sizeof(sn->codec), "%s",
                 s->codec == TR_CODEC_AV1 ? "AV1" :
                 (s->codec == TR_CODEC_HEVC ? "H265" : "H264"));
        snprintf(sn->encoder, sizeof(sn->encoder), "%s",
                 s->backend[0] ? s->backend : "unknown");
        snprintf(sn->capture, sizeof(sn->capture), "%s",
                 atomic_load(&s->capture_dmabuf) ? "dmabuf" : "shm");
        sn->direct = s->direct;
        sn->frames = atomic_load(&s->frames_encoded);
        sn->encode_sec = s->total_encode_sec;
        sn->bitrate_bps = s->target_bitrate_bps;
        sn->fps = s->fps;
        sn->width = s->frame_width;
        sn->height = s->frame_height;
        pthread_mutex_unlock(&s->media_mu);
    }
    pthread_mutex_unlock(&host->mu);

    buf_appendf(buf, sizeof(buf), &pos,
                "# HELP tailremote_sessions_active Number of active streaming sessions.\n"
                "# TYPE tailremote_sessions_active gauge\n"
                "tailremote_sessions_active %d\n",
                active);

    if (active > 0) {
        buf_appendf(buf, sizeof(buf), &pos,
                    "# HELP tailremote_session_frames_encoded Total frames encoded per active session.\n"
                    "# TYPE tailremote_session_frames_encoded gauge\n"
                    "# HELP tailremote_session_encode_seconds Total encode CPU/GPU seconds per active session.\n"
                    "# TYPE tailremote_session_encode_seconds gauge\n"
                    "# HELP tailremote_session_target_bitrate_bps Target video bitrate per active session.\n"
                    "# TYPE tailremote_session_target_bitrate_bps gauge\n"
                    "# HELP tailremote_session_fps Configured FPS per active session.\n"
                    "# TYPE tailremote_session_fps gauge\n"
                    "# HELP tailremote_session_pixels Output pixel count per active session.\n"
                    "# TYPE tailremote_session_pixels gauge\n");
        for (int i = 0; i < active; ++i) {
            const sess_snap_t *sn = &snaps[i];
            char labels[256];
            size_t lpos = 0;
            labels[0] = '\0';
            buf_appendf(labels, sizeof(labels), &lpos, "codec=\"");
            write_label_escaped(labels, sizeof(labels), &lpos, sn->codec);
            buf_appendf(labels, sizeof(labels), &lpos, "\",encoder=\"");
            write_label_escaped(labels, sizeof(labels), &lpos, sn->encoder);
            buf_appendf(labels, sizeof(labels), &lpos, "\",capture=\"");
            write_label_escaped(labels, sizeof(labels), &lpos, sn->capture);
            buf_appendf(labels, sizeof(labels), &lpos, "\",direct=\"%s\"", sn->direct ? "true" : "false");

            buf_appendf(buf, sizeof(buf), &pos,
                        "tailremote_session_frames_encoded{%s} %llu\n"
                        "tailremote_session_encode_seconds{%s} %.6f\n"
                        "tailremote_session_target_bitrate_bps{%s} %u\n"
                        "tailremote_session_fps{%s} %d\n"
                        "tailremote_session_pixels{%s} %llu\n",
                        labels, (unsigned long long)sn->frames,
                        labels, sn->encode_sec,
                        labels, sn->bitrate_bps,
                        labels, sn->fps,
                        labels, (unsigned long long)sn->width * (unsigned long long)sn->height);
        }
    }

    tailhttp_send_bytes(conn, 200, "text/plain; version=0.0.4; charset=utf-8",
                        buf, pos, "Cache-Control: no-store\r\n");
}
