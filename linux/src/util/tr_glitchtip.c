#include "util/tr_glitchtip.h"
#include "util/tr_curl.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static bool is_safe_dsn_token(const char *s, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

static bool is_all_digits_str(const char *s, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

bool tr_glitchtip_parse_dsn(const char *raw, tr_glitchtip_dsn_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!raw || !raw[0]) return false;

    const char *scheme = NULL;
    const char *rest = NULL;
    if (strncmp(raw, "https://", 8) == 0) {
        scheme = "https";
        rest = raw + 8;
    } else if (strncmp(raw, "http://", 7) == 0) {
        scheme = "http";
        rest = raw + 7;
    } else {
        return false;
    }

    for (const char *p = raw; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7F) return false;
    }

    const char *at = strchr(rest, '@');
    if (!at || at == rest) return false;

    const char *key_start = rest;
    size_t key_len = (size_t)(at - key_start);
    const char *colon_secret = memchr(key_start, ':', key_len);
    if (colon_secret) {
        key_len = (size_t)(colon_secret - key_start);
    }
    if (key_len == 0 || key_len >= sizeof(out->public_key) ||
        !is_safe_dsn_token(key_start, key_len)) {
        return false;
    }

    const char *host_start = at + 1;
    const char *slash = strchr(host_start, '/');
    if (!slash || slash == host_start) return false;
    size_t host_len = (size_t)(slash - host_start);
    if (host_len > 200) return false;

    const char *path_start = slash + 1;
    const char *path_end = path_start;
    while (*path_end && *path_end != '?' && *path_end != '#') {
        path_end++;
    }
    while (path_end > path_start && *(path_end - 1) == '/') {
        path_end--;
    }
    if (path_end == path_start) return false;

    /* Support optional prefix path by extracting the final segment as project ID. */
    const char *proj_start = path_end;
    while (proj_start > path_start && *(proj_start - 1) != '/') {
        proj_start--;
    }
    size_t proj_len = (size_t)(path_end - proj_start);
    if (proj_len == 0 || proj_len >= sizeof(out->project_id) ||
        !is_all_digits_str(proj_start, proj_len)) {
        return false;
    }

    char host[208];
    memcpy(host, host_start, host_len);
    host[host_len] = '\0';
    memcpy(out->public_key, key_start, key_len);
    out->public_key[key_len] = '\0';
    memcpy(out->project_id, proj_start, proj_len);
    out->project_id[proj_len] = '\0';

    int n = snprintf(out->store_url, sizeof(out->store_url),
                     "%s://%s/api/%s/store/", scheme, host, out->project_id);
    if (n <= 0 || (size_t)n >= sizeof(out->store_url)) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

static size_t append_raw(char *dst, size_t cap, size_t pos, const char *s, size_t len) {
    if (!dst || cap == 0 || pos >= cap - 1) return pos;
    size_t avail = cap - 1 - pos;
    size_t copy = len < avail ? len : avail;
    memcpy(dst + pos, s, copy);
    pos += copy;
    dst[pos] = '\0';
    return pos;
}

size_t tr_json_escape_append(char *dst, size_t cap, size_t pos, const char *src) {
    if (!dst || cap == 0 || !src) return pos;
    for (const unsigned char *p = (const unsigned char *)src; *p && pos + 6 < cap; ++p) {
        unsigned char c = *p;
        if (c == '"') {
            pos = append_raw(dst, cap, pos, "\\\"", 2);
        } else if (c == '\\') {
            pos = append_raw(dst, cap, pos, "\\\\", 2);
        } else if (c == '\b') {
            pos = append_raw(dst, cap, pos, "\\b", 2);
        } else if (c == '\f') {
            pos = append_raw(dst, cap, pos, "\\f", 2);
        } else if (c == '\n') {
            pos = append_raw(dst, cap, pos, "\\n", 2);
        } else if (c == '\r') {
            pos = append_raw(dst, cap, pos, "\\r", 2);
        } else if (c == '\t') {
            pos = append_raw(dst, cap, pos, "\\t", 2);
        } else if (c < 0x20) {
            char esc[8];
            int en = snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
            if (en > 0) pos = append_raw(dst, cap, pos, esc, (size_t)en);
        } else {
            char ch = (char)c;
            pos = append_raw(dst, cap, pos, &ch, 1);
        }
    }
    return pos;
}

static void gen_event_id(char out[33]) {
    unsigned char buf[16];
    memset(buf, 0, sizeof(buf));
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    bool ok = false;
    if (fd >= 0) {
        ssize_t r = read(fd, buf, sizeof(buf));
        ok = (r == (ssize_t)sizeof(buf));
        close(fd);
    }
    if (!ok) {
        struct timespec ts = {0};
        clock_gettime(CLOCK_REALTIME, &ts);
        unsigned long long x = (unsigned long long)ts.tv_sec ^
                               ((unsigned long long)ts.tv_nsec << 16) ^
                               (unsigned long long)getpid();
        for (size_t i = 0; i < sizeof(buf); ++i) {
            x = x * 6364136223846793005ULL + 1442695040888963407ULL;
            buf[i] = (unsigned char)(x >> 56);
        }
    }
    static const char k_hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(buf); ++i) {
        out[i * 2] = k_hex[buf[i] >> 4];
        out[i * 2 + 1] = k_hex[buf[i] & 0x0f];
    }
    out[32] = '\0';
}

static void format_utc_now(char out[32]) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_utc;
    gmtime_r(&ts.tv_sec, &tm_utc);
    snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02dZ",
             tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
             tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
}

bool tr_glitchtip_format_event(const tr_glitchtip_event_t *ev,
                               const char *event_id,
                               const char *timestamp_iso,
                               char *out, size_t cap) {
    if (!ev || !ev->message || !out || cap < 256) return false;

    const char *level = (ev->level && ev->level[0]) ? ev->level : "error";
    const char *logger = (ev->logger && ev->logger[0]) ? ev->logger : "tailremote";
    const char *release = (ev->release && ev->release[0]) ? ev->release : "tailremote";
    const char *env = (ev->environment && ev->environment[0]) ? ev->environment : "production";
    const char *server = (ev->server_name && ev->server_name[0]) ? ev->server_name : "linux";
    const char *pkg = (ev->pkg_source && ev->pkg_source[0]) ? ev->pkg_source : "manual";
    const char *mode = (ev->extra_mode && ev->extra_mode[0]) ? ev->extra_mode : "host";

    size_t pos = 0;
    out[0] = '\0';
    pos = append_raw(out, cap, pos, "{\"event_id\":\"", 13);
    pos = tr_json_escape_append(out, cap, pos, event_id ? event_id : "");
    pos = append_raw(out, cap, pos, "\",\"timestamp\":\"", 15);
    pos = tr_json_escape_append(out, cap, pos, timestamp_iso ? timestamp_iso : "");
    pos = append_raw(out, cap, pos, "\",\"level\":\"", 11);
    pos = tr_json_escape_append(out, cap, pos, level);
    pos = append_raw(out, cap, pos, "\",\"platform\":\"native\",\"logger\":\"", 32);
    pos = tr_json_escape_append(out, cap, pos, logger);
    pos = append_raw(out, cap, pos, "\",\"release\":\"", 13);
    pos = tr_json_escape_append(out, cap, pos, release);
    pos = append_raw(out, cap, pos, "\",\"environment\":\"", 17);
    pos = tr_json_escape_append(out, cap, pos, env);
    pos = append_raw(out, cap, pos, "\",\"server_name\":\"", 17);
    pos = tr_json_escape_append(out, cap, pos, server);
    pos = append_raw(out, cap, pos, "\",\"message\":\"", 13);
    pos = tr_json_escape_append(out, cap, pos, ev->message);
    pos = append_raw(out, cap, pos, "\",\"tags\":{\"app\":\"tailremote\",\"device\":\"", 39);
    pos = tr_json_escape_append(out, cap, pos, server);
    pos = append_raw(out, cap, pos, "\",\"pkg\":\"", 9);
    pos = tr_json_escape_append(out, cap, pos, pkg);
    pos = append_raw(out, cap, pos, "\"},\"extra\":{\"mode\":\"", 19);
    pos = tr_json_escape_append(out, cap, pos, mode);
    pos = append_raw(out, cap, pos, "\"}}", 3);
    return pos > 0 && pos < cap - 1 && out[pos - 1] == '}';
}

bool tr_glitchtip_send_event(const tr_glitchtip_dsn_t *dsn,
                             const tr_glitchtip_event_t *ev) {
    if (!dsn || !dsn->store_url[0] || !dsn->public_key[0] || !ev) return false;

    const tr_curl_api_t *curl = tr_curl_get();
    if (!curl) return false;

    char event_id[33];
    char ts_iso[32];
    gen_event_id(event_id);
    format_utc_now(ts_iso);

    char payload[8192];
    if (!tr_glitchtip_format_event(ev, event_id, ts_iso, payload, sizeof(payload))) {
        return false;
    }

    char auth_hdr[256];
    snprintf(auth_hdr, sizeof(auth_hdr),
             "X-Sentry-Auth: Sentry sentry_version=7, sentry_key=%s, sentry_client=tailremote-c/1.0",
             dsn->public_key);

    void *easy = curl->easy_init();
    if (!easy) return false;

    char resp[512];
    tr_curl_buf_t rbuf = { .buf = resp, .cap = sizeof(resp), .len = 0 };
    resp[0] = '\0';

    void *headers = NULL;
    headers = curl->slist_append(headers, "Content-Type: application/json");
    headers = curl->slist_append(headers, auth_hdr);

    size_t body_len = strlen(payload);
    (void)curl->easy_setopt(easy, TR_CURLOPT_URL, dsn->store_url);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POST, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDS, payload);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDSIZE, (long)body_len);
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
