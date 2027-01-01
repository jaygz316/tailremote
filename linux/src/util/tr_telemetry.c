#include "util/tr_telemetry.h"
#include "util/tr_curl.h"
#include "util/tr_diag.h"
#include "util/tr_glitchtip.h"

#include <ctype.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TR_TEL_RING_CAP 256
#define TR_TEL_BATCH_MAX 32
#define TR_TEL_FLUSH_MS 1500
#define TR_TEL_CRASH_MAX 6144

typedef struct {
    char timestamp[32];
    tr_telemetry_record_t rec;
} tel_queued_t;

static struct {
    bool initialized;
    bool vlogs_active;
    bool gt_active;
    char vlogs_url[512];
    char version[64];
    char device[128];
    char env_name[64];
    char pkg_source[32];
    char mode[32];
    tr_glitchtip_dsn_t gt_dsn;

    int saved_stderr_fd;
    int pipe_read_fd;
    int pipe_write_fd;

    pthread_mutex_t mu;
    pthread_cond_t cv;
    tel_queued_t *ring;
    size_t head;
    size_t count;
    bool stopping;
    bool reader_done;

    pthread_t reader_th;
    pthread_t flusher_th;
    bool threads_started;
} g_tel;

static char g_crash_path[PATH_MAX];
static int g_crash_sig_ready = 0;
static _Atomic uint64_t g_portal_timeouts = 0;

static void format_utc_iso_ms(char out[32]) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_utc;
    gmtime_r(&ts.tv_sec, &tm_utc);
    long ms = ts.tv_nsec / 1000000L;
    snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ",
             tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
             tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec, ms);
}

static bool str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool is_secret_delim(unsigned char c) {
    return c == '\0' || isspace(c) || c == '&' || c == ';' || c == ',' ||
           c == '"' || c == '\'' || c == ')' || c == ']' || c == '}';
}

static bool match_ci_prefix(const char *p, const char *lit) {
    size_t len = strlen(lit);
    for (size_t i = 0; i < len; ++i) {
        if (!p[i] || tolower((unsigned char)p[i]) != tolower((unsigned char)lit[i])) {
            return false;
        }
    }
    return true;
}

static void scrub_secrets(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!in) {
        out[0] = '\0';
        return;
    }
    size_t w = 0;
    const char *p = in;
    while (*p && w + 1 < cap) {
        /* Redact DSN/URL userinfo: http(s)://creds@host */
        if (match_ci_prefix(p, "https://") || match_ci_prefix(p, "http://")) {
            size_t plen = match_ci_prefix(p, "https://") ? 8 : 7;
            const char *auth_start = p + plen;
            const char *scan = auth_start;
            const char *at = NULL;
            while (*scan && !isspace((unsigned char)*scan) && *scan != '/' &&
                   *scan != '?' && *scan != '#' && *scan != '"' && *scan != '\'') {
                if (*scan == '@') {
                    at = scan;
                    break;
                }
                scan++;
            }
            if (at && at > auth_start) {
                for (size_t i = 0; i < plen && w + 1 < cap; ++i) out[w++] = p[i];
                const char *red = "[REDACTED]@";
                for (size_t i = 0; red[i] && w + 1 < cap; ++i) out[w++] = red[i];
                p = at + 1;
                continue;
            }
        }

        if (match_ci_prefix(p, "authorization: bearer ")) {
            const char *hdr = "Authorization: Bearer [REDACTED]";
            for (size_t i = 0; hdr[i] && w + 1 < cap; ++i) out[w++] = hdr[i];
            p += strlen("authorization: bearer ");
            while (*p && !is_secret_delim((unsigned char)*p)) p++;
            continue;
        }

        if (match_ci_prefix(p, "auth token: ")) {
            const char *hdr = "Auth Token: [REDACTED]";
            for (size_t i = 0; hdr[i] && w + 1 < cap; ++i) out[w++] = hdr[i];
            p += strlen("auth token: ");
            while (*p && !is_secret_delim((unsigned char)*p)) p++;
            continue;
        }

        static const char *const k_kv_keys[] = {
            "token=", "session=", "cookie=", "tr_sess=", NULL
        };
        bool matched_kv = false;
        for (size_t k = 0; k_kv_keys[k]; ++k) {
            size_t klen = strlen(k_kv_keys[k]);
            bool at_word_start = (p == in) || !(isalnum((unsigned char)*(p - 1)) || *(p - 1) == '_');
            if (at_word_start && match_ci_prefix(p, k_kv_keys[k])) {
                /* Preserve harmless systemd logind D-Bus object paths. */
                if (strcmp(k_kv_keys[k], "session=") == 0 &&
                    strncmp(p + klen, "/org/freedesktop/login1/", 24) == 0) {
                    continue;
                }
                for (size_t i = 0; i < klen && w + 1 < cap; ++i) out[w++] = p[i];
                const char *red = "[REDACTED]";
                for (size_t i = 0; red[i] && w + 1 < cap; ++i) out[w++] = red[i];
                p += klen;
                while (*p && !is_secret_delim((unsigned char)*p)) p++;
                matched_kv = true;
                break;
            }
        }
        if (matched_kv) continue;

        out[w++] = *p++;
    }
    out[w] = '\0';
}

static void strip_ansi_and_trim(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    size_t w = 0;
    const char *p = raw ? raw : "";
    while (*p && w + 1 < cap) {
        if ((unsigned char)*p == 0x1b && p[1] == '[') {
            p += 2;
            while (*p && !((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) {
                p++;
            }
            if (*p) p++;
            continue;
        }
        unsigned char c = (unsigned char)*p;
        if (c == '\r' || c == '\n') {
            p++;
            continue;
        }
        if (c < 0x20 && c != '\t') {
            p++;
            continue;
        }
        out[w++] = (char)(c == '\t' ? ' ' : c);
        p++;
    }
    while (w > 0 && out[w - 1] == ' ') w--;
    size_t lead = 0;
    while (lead < w && out[lead] == ' ') lead++;
    if (lead > 0) {
        memmove(out, out + lead, w - lead);
        w -= lead;
    }
    out[w] = '\0';
}

bool tr_telemetry_load_env_file(const char *path) {
    if (!path || !path[0]) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '\r' || *p == '\n' || *p == '#') continue;
        if (strncmp(p, "export ", 7) == 0 || strncmp(p, "export\t", 7) == 0) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
        }
        char *eq = strchr(p, '=');
        if (!eq || eq == p) continue;

        char *key_end = eq;
        while (key_end > p && (*(key_end - 1) == ' ' || *(key_end - 1) == '\t')) key_end--;
        *key_end = '\0';

        bool valid_key = true;
        for (const char *k = p; *k; ++k) {
            unsigned char c = (unsigned char)*k;
            if (!(isalnum(c) || c == '_')) {
                valid_key = false;
                break;
            }
        }
        if (!valid_key || !*p) continue;

        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') val++;
        size_t vlen = strlen(val);
        while (vlen > 0 && (val[vlen - 1] == '\n' || val[vlen - 1] == '\r' ||
                            val[vlen - 1] == ' ' || val[vlen - 1] == '\t')) {
            val[--vlen] = '\0';
        }
        if (vlen >= 2 && ((val[0] == '"' && val[vlen - 1] == '"') ||
                          (val[0] == '\'' && val[vlen - 1] == '\''))) {
            val[vlen - 1] = '\0';
            val++;
        }
        (void)setenv(p, val, 0);
    }

    fclose(f);
    return true;
}

bool tr_telemetry_load_default_env(void) {
    char path[PATH_MAX];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(path, sizeof(path), "%s/tailremote/telemetry.env", xdg);
        if (n > 0 && (size_t)n < sizeof(path) && tr_telemetry_load_env_file(path)) {
            return true;
        }
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        int n = snprintf(path, sizeof(path), "%s/.config/tailremote/telemetry.env", home);
        if (n > 0 && (size_t)n < sizeof(path)) {
            return tr_telemetry_load_env_file(path);
        }
    }
    return false;
}

bool tr_telemetry_parse_line(const char *line, tr_telemetry_record_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!line) return false;

    char clean[1024];
    strip_ansi_and_trim(line, clean, sizeof(clean));
    if (!clean[0]) return false;

    scrub_secrets(clean, out->msg, sizeof(out->msg));

    /* Extract optional [subtag] prefix. */
    snprintf(out->tag, sizeof(out->tag), "tailremote");
    if (clean[0] == '[') {
        const char *close = strchr(clean + 1, ']');
        if (close && close > clean + 1 && (size_t)(close - (clean + 1)) <= 40) {
            bool valid = true;
            for (const char *t = clean + 1; t < close; ++t) {
                unsigned char c = (unsigned char)*t;
                if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                char sub[48];
                size_t slen = (size_t)(close - (clean + 1));
                memcpy(sub, clean + 1, slen);
                sub[slen] = '\0';
                snprintf(out->tag, sizeof(out->tag), "tailremote.%s", sub);
            }
        }
    }

    if (str_contains_ci(clean, "fatal") || str_contains_ci(clean, "panic") ||
        str_contains_ci(clean, "abort") || str_contains_ci(clean, "sigsegv") ||
        str_contains_ci(clean, "sigabrt") || str_contains_ci(clean, "sigbus") ||
        str_contains_ci(clean, "sigfpe") || str_contains_ci(clean, "segfault") ||
        str_contains_ci(clean, "assertion")) {
        snprintf(out->level, sizeof(out->level), "FATAL");
    } else if (str_contains_ci(clean, "falling back") || str_contains_ci(clean, "fallback") ||
               str_contains_ci(clean, "warn") || str_contains_ci(clean, "retrying") ||
               str_contains_ci(clean, "timeout") || str_contains_ci(clean, "timed out") ||
               str_contains_ci(clean, "deprecated") || str_contains_ci(clean, "unavailable")) {
        snprintf(out->level, sizeof(out->level), "WARN");
    } else if ((str_contains_ci(clean, "error") || str_contains_ci(clean, "failed") ||
                str_contains_ci(clean, "fail:") || str_contains_ci(clean, "cannot ") ||
                str_contains_ci(clean, "unable to") || str_contains_ci(clean, "denied") ||
                str_contains_ci(clean, "broken pipe") || str_contains_ci(clean, "crash")) &&
               !str_contains_ci(clean, "0 errors") &&
               !str_contains_ci(clean, "errors=0") &&
               !str_contains_ci(clean, "no error")) {
        snprintf(out->level, sizeof(out->level), "ERROR");
    } else {
        snprintf(out->level, sizeof(out->level), "INFO");
    }
    return true;
}

static size_t append_lit(char *dst, size_t cap, size_t pos, const char *s) {
    if (!dst || cap == 0 || pos >= cap - 1) return pos;
    size_t len = strlen(s);
    size_t avail = cap - 1 - pos;
    if (len > avail) len = avail;
    memcpy(dst + pos, s, len);
    pos += len;
    dst[pos] = '\0';
    return pos;
}

bool tr_telemetry_format_vlogs_jsonline(const char *timestamp_iso,
                                        const char *device,
                                        const char *version,
                                        const tr_telemetry_record_t *rec,
                                        char *out, size_t cap) {
    if (!rec || !out || cap < 128) return false;
    out[0] = '\0';
    size_t pos = 0;
    pos = append_lit(out, cap, pos, "{\"time\":\"");
    pos = tr_json_escape_append(out, cap, pos, timestamp_iso ? timestamp_iso : "");
    pos = append_lit(out, cap, pos, "\",\"app\":\"tailremote\",\"device\":\"");
    pos = tr_json_escape_append(out, cap, pos, (device && device[0]) ? device : "linux");
    pos = append_lit(out, cap, pos, "\",\"version\":\"");
    pos = tr_json_escape_append(out, cap, pos, (version && version[0]) ? version : "unknown");
    pos = append_lit(out, cap, pos, "\",\"level\":\"");
    pos = tr_json_escape_append(out, cap, pos, rec->level[0] ? rec->level : "INFO");
    pos = append_lit(out, cap, pos, "\",\"tag\":\"");
    pos = tr_json_escape_append(out, cap, pos, rec->tag[0] ? rec->tag : "tailremote");
    pos = append_lit(out, cap, pos, "\",\"msg\":\"");
    pos = tr_json_escape_append(out, cap, pos, rec->msg);
    pos = append_lit(out, cap, pos, "\"}");
    return pos > 0 && pos < cap - 1 && out[pos - 1] == '}';
}

static bool post_ndjson(const char *url, const char *body, size_t len) {
    if (!url || !url[0] || !body || len == 0) return false;
    const tr_curl_api_t *curl = tr_curl_get();
    if (!curl) return false;

    void *easy = curl->easy_init();
    if (!easy) return false;

    char resp[256];
    tr_curl_buf_t rbuf = { .buf = resp, .cap = sizeof(resp), .len = 0 };
    resp[0] = '\0';

    void *headers = NULL;
    headers = curl->slist_append(headers, "Content-Type: application/x-ndjson");

    (void)curl->easy_setopt(easy, TR_CURLOPT_URL, url);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POST, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDS, body);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDSIZE, (long)len);
    (void)curl->easy_setopt(easy, TR_CURLOPT_HTTPHEADER, headers);
    (void)curl->easy_setopt(easy, TR_CURLOPT_NOSIGNAL, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_TIMEOUT_MS, 3000L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEFUNCTION, tr_curl_write_buf_cb);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEDATA, &rbuf);

    int rc = curl->easy_perform(easy);
    long code = 0;
    if (rc == 0) {
        (void)curl->easy_getinfo(easy, TR_CURLINFO_RESPONSE_CODE, &code);
    }
    curl->slist_free_all(headers);
    curl->easy_cleanup(easy);
    return rc == 0 && code >= 200 && code < 300;
}

static void enqueue_record(const tr_telemetry_record_t *rec) {
    if (!rec || !g_tel.vlogs_active || !g_tel.ring) return;
    char ts[32];
    format_utc_iso_ms(ts);

    pthread_mutex_lock(&g_tel.mu);
    if (g_tel.count == TR_TEL_RING_CAP) {
        /* Drop oldest when ring is full so producers never stall. */
        g_tel.head = (g_tel.head + 1) % TR_TEL_RING_CAP;
        g_tel.count--;
    }
    size_t idx = (g_tel.head + g_tel.count) % TR_TEL_RING_CAP;
    memcpy(g_tel.ring[idx].timestamp, ts, sizeof(ts));
    g_tel.ring[idx].rec = *rec;
    g_tel.count++;
    bool urgent = (strcmp(rec->level, "ERROR") == 0 || strcmp(rec->level, "FATAL") == 0);
    if (urgent || g_tel.count >= TR_TEL_BATCH_MAX) {
        pthread_cond_signal(&g_tel.cv);
    }
    pthread_mutex_unlock(&g_tel.mu);
}

static void write_all_fd(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)w;
    }
}

static void *reader_main(void *arg) {
    (void)arg;
    char read_buf[2048];
    char line_buf[1200];
    size_t line_len = 0;

    for (;;) {
        ssize_t n = read(g_tel.pipe_read_fd, read_buf, sizeof(read_buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;

        write_all_fd(g_tel.saved_stderr_fd, read_buf, (size_t)n);

        for (ssize_t i = 0; i < n; ++i) {
            char c = read_buf[i];
            if (c == '\n') {
                line_buf[line_len] = '\0';
                tr_telemetry_record_t rec;
                if (tr_telemetry_parse_line(line_buf, &rec)) {
                    enqueue_record(&rec);
                }
                line_len = 0;
            } else if (line_len + 1 < sizeof(line_buf)) {
                line_buf[line_len++] = c;
            }
        }
    }

    if (line_len > 0) {
        line_buf[line_len] = '\0';
        tr_telemetry_record_t rec;
        if (tr_telemetry_parse_line(line_buf, &rec)) {
            enqueue_record(&rec);
        }
    }

    pthread_mutex_lock(&g_tel.mu);
    g_tel.reader_done = true;
    pthread_cond_signal(&g_tel.cv);
    pthread_mutex_unlock(&g_tel.mu);
    return NULL;
}

static void flush_batch(tel_queued_t *batch, size_t count) {
    if (count == 0) return;
    char ndjson[TR_TEL_BATCH_MAX * 2048];
    size_t pos = 0;
    for (size_t i = 0; i < count; ++i) {
        char line[2048];
        if (!tr_telemetry_format_vlogs_jsonline(batch[i].timestamp, g_tel.device,
                                                g_tel.version, &batch[i].rec,
                                                line, sizeof(line))) {
            continue;
        }
        size_t llen = strlen(line);
        if (pos + llen + 2 >= sizeof(ndjson)) break;
        memcpy(ndjson + pos, line, llen);
        pos += llen;
        ndjson[pos++] = '\n';
    }
    if (pos > 0) {
        (void)post_ndjson(g_tel.vlogs_url, ndjson, pos);
    }
}

static void *flusher_main(void *arg) {
    (void)arg;
    tel_queued_t batch[TR_TEL_BATCH_MAX];
    for (;;) {
        size_t n = 0;
        bool done = false;
        pthread_mutex_lock(&g_tel.mu);
        if (g_tel.count == 0 && !(g_tel.stopping && g_tel.reader_done)) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += (long)TR_TEL_FLUSH_MS * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            (void)pthread_cond_timedwait(&g_tel.cv, &g_tel.mu, &ts);
        }
        while (g_tel.ring && g_tel.count > 0 && n < TR_TEL_BATCH_MAX) {
            batch[n++] = g_tel.ring[g_tel.head];
            g_tel.head = (g_tel.head + 1) % TR_TEL_RING_CAP;
            g_tel.count--;
        }
        if (g_tel.stopping && g_tel.reader_done && (!g_tel.ring || g_tel.count == 0)) {
            done = true;
        }
        pthread_mutex_unlock(&g_tel.mu);

        if (n > 0) flush_batch(batch, n);
        if (done) break;
    }
    return NULL;
}

static void write_sig_decimal(int fd, int sig) {
    char buf[16];
    size_t len = 0;
    if (sig < 0) {
        buf[len++] = '-';
        sig = -sig;
    }
    char rev[16];
    size_t rlen = 0;
    if (sig == 0) {
        rev[rlen++] = '0';
    } else {
        while (sig > 0 && rlen < sizeof(rev)) {
            rev[rlen++] = (char)('0' + (sig % 10));
            sig /= 10;
        }
    }
    while (rlen > 0) buf[len++] = rev[--rlen];
    ssize_t unused = write(fd, buf, len);
    (void)unused;
}

static void crash_signal_handler(int sig) {
    if (g_crash_sig_ready && g_crash_path[0]) {
        int fd = open(g_crash_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            static const char k_hdr[] = "FATAL signal ";
            ssize_t unused = write(fd, k_hdr, sizeof(k_hdr) - 1);
            (void)unused;
            write_sig_decimal(fd, sig);
            unused = write(fd, "\n", 1);
            (void)unused;
            void *frames[48];
            int count = backtrace(frames, 48);
            if (count > 0) backtrace_symbols_fd(frames, count, fd);
            close(fd);
        }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void ensure_dir_exists(const char *dir) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0700);
            *p = '/';
        }
    }
    (void)mkdir(tmp, 0700);
}

static void setup_crash_handler(void) {
    char cache_dir[PATH_MAX];
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(cache_dir, sizeof(cache_dir), "%s/tailremote", xdg);
        if (n <= 0 || (size_t)n >= sizeof(cache_dir)) return;
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return;
        int n = snprintf(cache_dir, sizeof(cache_dir), "%s/.cache/tailremote", home);
        if (n <= 0 || (size_t)n >= sizeof(cache_dir)) return;
    }
    ensure_dir_exists(cache_dir);
    int pn = snprintf(g_crash_path, sizeof(g_crash_path), "%s/last-crash.log", cache_dir);
    if (pn <= 0 || (size_t)pn >= sizeof(g_crash_path)) {
        g_crash_path[0] = '\0';
        return;
    }

    /* Preload libgcc_s unwind support before entering signal context. */
    void *warm[4];
    (void)backtrace(warm, 4);
    g_crash_sig_ready = 1;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = crash_signal_handler;
    sa.sa_flags = SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

static void ship_previous_crash_if_present(void) {
    if (!g_crash_path[0]) return;
    int fd = open(g_crash_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;

    char raw[TR_TEL_CRASH_MAX + 1];
    ssize_t n = read(fd, raw, TR_TEL_CRASH_MAX);
    close(fd);
    (void)unlink(g_crash_path);
    if (n <= 0) return;
    raw[n] = '\0';

    char scrubbed[TR_TEL_CRASH_MAX + 1];
    scrub_secrets(raw, scrubbed, sizeof(scrubbed));

    if (g_tel.gt_active) {
        char rel[96];
        snprintf(rel, sizeof(rel), "tailremote@%s", g_tel.version);
        tr_glitchtip_event_t ev = {
            .level = "fatal",
            .logger = "tailremote.crash",
            .release = rel,
            .environment = g_tel.env_name,
            .server_name = g_tel.device,
            .pkg_source = g_tel.pkg_source,
            .message = scrubbed,
            .extra_mode = "crash",
        };
        (void)tr_glitchtip_send_event(&g_tel.gt_dsn, &ev);
    }

    if (g_tel.vlogs_active) {
        tr_telemetry_record_t rec;
        memset(&rec, 0, sizeof(rec));
        snprintf(rec.level, sizeof(rec.level), "FATAL");
        snprintf(rec.tag, sizeof(rec.tag), "tailremote.crash");
        snprintf(rec.msg, sizeof(rec.msg), "%s", scrubbed);
        enqueue_record(&rec);
    }
}

static const char *first_env(const char *a, const char *b) {
    const char *va = getenv(a);
    if (va && va[0]) return va;
    const char *vb = getenv(b);
    if (vb && vb[0]) return vb;
    return NULL;
}

void tr_telemetry_init(const char *mode, const char *version) {
    if (g_tel.initialized) return;

    const char *disable = getenv("TAILREMOTE_NO_TELEMETRY");
    if (disable && strcmp(disable, "1") == 0) return;

    (void)tr_telemetry_load_default_env();

    const char *vlogs_url = first_env("VLOGS_URL", "TAILREMOTE_VLOGS_URL");
    const char *gt_dsn_raw = first_env("GLITCHTIP_DSN", "TAILREMOTE_GLITCHTIP_DSN");

    bool have_vlogs = (vlogs_url && vlogs_url[0]);
    bool have_gt = (gt_dsn_raw && tr_glitchtip_parse_dsn(gt_dsn_raw, &g_tel.gt_dsn));
    if (!have_vlogs && !have_gt) return;

    memset(&g_tel, 0, sizeof(g_tel));
    g_tel.initialized = true;
    g_tel.saved_stderr_fd = -1;
    g_tel.pipe_read_fd = -1;
    g_tel.pipe_write_fd = -1;
    g_tel.vlogs_active = have_vlogs;
    g_tel.gt_active = have_gt;
    if (have_gt && gt_dsn_raw) {
        (void)tr_glitchtip_parse_dsn(gt_dsn_raw, &g_tel.gt_dsn);
    }
    if (have_vlogs) {
        snprintf(g_tel.vlogs_url, sizeof(g_tel.vlogs_url), "%s", vlogs_url);
    }
    snprintf(g_tel.version, sizeof(g_tel.version), "%s",
             (version && version[0]) ? version : "unknown");
    snprintf(g_tel.mode, sizeof(g_tel.mode), "%s",
             (mode && mode[0]) ? mode : "host");
    const char *env_name = getenv("APP_ENV");
    snprintf(g_tel.env_name, sizeof(g_tel.env_name), "%s",
             (env_name && env_name[0]) ? env_name : "production");
    if (gethostname(g_tel.device, sizeof(g_tel.device) - 1) != 0 || !g_tel.device[0]) {
        snprintf(g_tel.device, sizeof(g_tel.device), "linux");
    }
    snprintf(g_tel.pkg_source, sizeof(g_tel.pkg_source), "%s", tr_diag_detect_pkg_source());

    pthread_mutex_init(&g_tel.mu, NULL);
    pthread_cond_init(&g_tel.cv, NULL);

    if (g_tel.vlogs_active) {
        g_tel.ring = (tel_queued_t *)calloc(TR_TEL_RING_CAP, sizeof(*g_tel.ring));
        if (!g_tel.ring) {
            g_tel.vlogs_active = false;
        }
    }

    setup_crash_handler();
    ship_previous_crash_if_present();

    if (g_tel.vlogs_active) {
        int fds[2] = { -1, -1 };
        int saved = dup(STDERR_FILENO);
        if (saved >= 0 && pipe2(fds, O_CLOEXEC) == 0) {
            fflush(stderr);
            if (dup2(fds[1], STDERR_FILENO) >= 0) {
                g_tel.saved_stderr_fd = saved;
                g_tel.pipe_read_fd = fds[0];
                g_tel.pipe_write_fd = fds[1];
                if (pthread_create(&g_tel.reader_th, NULL, reader_main, NULL) == 0) {
                    if (pthread_create(&g_tel.flusher_th, NULL, flusher_main, NULL) == 0) {
                        g_tel.threads_started = true;
                    } else {
                        dup2(saved, STDERR_FILENO);
                        close(fds[1]);
                        g_tel.pipe_write_fd = -1;
                        pthread_join(g_tel.reader_th, NULL);
                        close(fds[0]);
                        close(saved);
                        g_tel.pipe_read_fd = -1;
                        g_tel.saved_stderr_fd = -1;
                    }
                } else {
                    dup2(saved, STDERR_FILENO);
                    close(fds[0]);
                    close(fds[1]);
                    close(saved);
                }
            } else {
                close(fds[0]);
                close(fds[1]);
                close(saved);
            }
        } else if (saved >= 0) {
            close(saved);
        }

        if (g_tel.threads_started) {
            tr_telemetry_record_t start_rec;
            memset(&start_rec, 0, sizeof(start_rec));
            snprintf(start_rec.level, sizeof(start_rec.level), "INFO");
            snprintf(start_rec.tag, sizeof(start_rec.tag), "tailremote");
            snprintf(start_rec.msg, sizeof(start_rec.msg),
                     "tailremote %s started (version=%s, pkg=%s)",
                     g_tel.mode, g_tel.version, g_tel.pkg_source);
            enqueue_record(&start_rec);
        }
    }
}

void tr_telemetry_inc_portal_timeout(void) {
    atomic_fetch_add_explicit(&g_portal_timeouts, 1u, memory_order_relaxed);
}

uint64_t tr_telemetry_portal_timeouts(void) {
    return atomic_load_explicit(&g_portal_timeouts, memory_order_relaxed);
}

void tr_telemetry_emit_usage_metric(const tr_usage_metric_t *m) {
    if (!m || !g_tel.initialized || !g_tel.vlogs_active) return;
    tr_telemetry_record_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.level, sizeof(rec.level), "INFO");
    snprintf(rec.tag, sizeof(rec.tag), "tailremote.UsageMetric");
    snprintf(rec.msg, sizeof(rec.msg),
             "event=%s codec=%s encoder=%s capture=%s direct=%s res=%ux%u fps=%d "
             "duration_ms=%llu frames=%llu avg_encode_ms=%.2f target_bps=%u",
             (m->event && m->event[0]) ? m->event : "session_heartbeat",
             (m->codec && m->codec[0]) ? m->codec : "unknown",
             (m->encoder && m->encoder[0]) ? m->encoder : "unknown",
             (m->capture && m->capture[0]) ? m->capture : "shm",
             m->direct ? "true" : "false",
             m->width, m->height, m->fps,
             (unsigned long long)m->duration_ms,
             (unsigned long long)m->frames_encoded,
             m->avg_encode_ms,
             m->target_bitrate_bps);
    enqueue_record(&rec);
}

void tr_telemetry_shutdown(void) {
    if (!g_tel.initialized) return;

    if (g_tel.threads_started) {
        fflush(stderr);
        pthread_mutex_lock(&g_tel.mu);
        g_tel.stopping = true;
        pthread_cond_signal(&g_tel.cv);
        pthread_mutex_unlock(&g_tel.mu);

        if (g_tel.saved_stderr_fd >= 0) {
            (void)dup2(g_tel.saved_stderr_fd, STDERR_FILENO);
        }
        if (g_tel.pipe_write_fd >= 0) {
            close(g_tel.pipe_write_fd);
            g_tel.pipe_write_fd = -1;
        }
        pthread_join(g_tel.reader_th, NULL);
        pthread_join(g_tel.flusher_th, NULL);
        if (g_tel.pipe_read_fd >= 0) {
            close(g_tel.pipe_read_fd);
            g_tel.pipe_read_fd = -1;
        }
        if (g_tel.saved_stderr_fd >= 0) {
            close(g_tel.saved_stderr_fd);
            g_tel.saved_stderr_fd = -1;
        }
        g_tel.threads_started = false;
    }

    pthread_cond_destroy(&g_tel.cv);
    pthread_mutex_destroy(&g_tel.mu);
    free(g_tel.ring);
    g_tel.ring = NULL;
    g_tel.initialized = false;
}
