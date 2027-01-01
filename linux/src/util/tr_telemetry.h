#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char level[16];  /* "FATAL", "ERROR", "WARN", "INFO" */
    char tag[64];    /* e.g. "tailremote.tailscale" */
    char msg[1024];  /* scrubbed, ANSI-stripped message */
} tr_telemetry_record_t;

/* Parse KEY=VALUE / export KEY="VALUE" lines, setting only unset env vars. */
bool tr_telemetry_load_env_file(const char *path);

/* Load default telemetry.env ($XDG_CONFIG_HOME/tailremote/telemetry.env or ~/.config/...). */
bool tr_telemetry_load_default_env(void);

/* Parse, classify, and scrub a single stderr log line. Returns false if blank after stripping. */
bool tr_telemetry_parse_line(const char *line, tr_telemetry_record_t *out);

/* Format one VictoriaLogs JSONLine record into out (without trailing newline). */
bool tr_telemetry_format_vlogs_jsonline(const char *timestamp_iso,
                                        const char *device,
                                        const char *version,
                                        const tr_telemetry_record_t *rec,
                                        char *out, size_t cap);

/*
 * Initialize optional VictoriaLogs + GlitchTip telemetry for long-running modes ("up", "panel").
 * No-op if TAILREMOTE_NO_TELEMETRY=1 or neither VLOGS_URL nor GLITCHTIP_DSN is configured.
 */
void tr_telemetry_init(const char *mode, const char *version);

/* Restore stderr, drain queued records within a short deadline, and stop worker threads. */
void tr_telemetry_shutdown(void);

#ifdef __cplusplus
}
#endif
