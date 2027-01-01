#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char store_url[320];
    char public_key[128];
    char project_id[32];
} tr_glitchtip_dsn_t;

typedef struct {
    const char *level;       /* "fatal", "error", "warning", "info" */
    const char *logger;      /* e.g. "tailremote.crash" */
    const char *release;     /* e.g. "tailremote@2.6.1" */
    const char *environment; /* e.g. "production" */
    const char *server_name; /* hostname */
    const char *pkg_source;  /* "rpm", "deb", "arch", "manual" */
    const char *message;     /* scrubbed message or crash dump */
    const char *extra_mode;  /* e.g. "up", "panel", "crash" */
} tr_glitchtip_event_t;

/* Parse http(s)://<public_key>@<host[:port]>/<project_id> into store URL and metadata. */
bool tr_glitchtip_parse_dsn(const char *raw, tr_glitchtip_dsn_t *out);

/* Append JSON-escaped string contents (without surrounding quotes) into dst. */
size_t tr_json_escape_append(char *dst, size_t cap, size_t pos, const char *src);

/* Format a Sentry Store API v7 JSON event body into out. */
bool tr_glitchtip_format_event(const tr_glitchtip_event_t *ev,
                               const char *event_id,
                               const char *timestamp_iso,
                               char *out, size_t cap);

/* Build and POST a Sentry Store API v7 event via libcurl (fail-open, 3s timeout). */
bool tr_glitchtip_send_event(const tr_glitchtip_dsn_t *dsn,
                             const tr_glitchtip_event_t *ev);

#ifdef __cplusplus
}
#endif
