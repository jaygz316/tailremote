#include "util/tr_curl.h"
#include "util/tr_glitchtip.h"
#include "util/tr_telemetry.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            exit(1);                                                                     \
        }                                                                                \
    } while (0)

static void test_dsn_parsing(void) {
    tr_glitchtip_dsn_t dsn;
    CHECK(tr_glitchtip_parse_dsn("http://abc123def@192.0.2.10:8000/1", &dsn));
    CHECK(strcmp(dsn.store_url, "http://192.0.2.10:8000/api/1/store/") == 0);
    CHECK(strcmp(dsn.public_key, "abc123def") == 0);
    CHECK(strcmp(dsn.project_id, "1") == 0);

    CHECK(tr_glitchtip_parse_dsn("https://pub_key-1:secret@logs.example.com/42/", &dsn));
    CHECK(strcmp(dsn.store_url, "https://logs.example.com/api/42/store/") == 0);
    CHECK(strcmp(dsn.public_key, "pub_key-1") == 0);
    CHECK(strcmp(dsn.project_id, "42") == 0);

    CHECK(!tr_glitchtip_parse_dsn("", &dsn));
    CHECK(!tr_glitchtip_parse_dsn(NULL, &dsn));
    CHECK(!tr_glitchtip_parse_dsn("ftp://abc@192.0.2.10/1", &dsn));
    CHECK(!tr_glitchtip_parse_dsn("http://192.0.2.10:8000/1", &dsn));
    CHECK(!tr_glitchtip_parse_dsn("http://@192.0.2.10:8000/1", &dsn));
    CHECK(!tr_glitchtip_parse_dsn("http://abc@192.0.2.10:8000/", &dsn));
    CHECK(!tr_glitchtip_parse_dsn("http://abc@192.0.2.10:8000/notnum", &dsn));
    CHECK(!tr_glitchtip_parse_dsn("http://abc@192.0.2.10:8000/1 bad", &dsn));
}

static void test_env_loading(void) {
    char path[] = "/tmp/tr-tel-env-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    static const char k_env[] =
        "# comment\n"
        "\n"
        "TR_TEL_TEST_A=\"hello world\"\n"
        "export TR_TEL_TEST_B='single_quoted'\n"
        "TR_TEL_TEST_EXISTING=override_should_not_win\n";
    CHECK(write(fd, k_env, sizeof(k_env) - 1) == (ssize_t)(sizeof(k_env) - 1));
    close(fd);

    unsetenv("TR_TEL_TEST_A");
    unsetenv("TR_TEL_TEST_B");
    setenv("TR_TEL_TEST_EXISTING", "keep_me", 1);

    CHECK(tr_telemetry_load_env_file(path));
    CHECK(strcmp(getenv("TR_TEL_TEST_A"), "hello world") == 0);
    CHECK(strcmp(getenv("TR_TEL_TEST_B"), "single_quoted") == 0);
    CHECK(strcmp(getenv("TR_TEL_TEST_EXISTING"), "keep_me") == 0);

    unsetenv("TR_TEL_TEST_A");
    unsetenv("TR_TEL_TEST_B");
    unsetenv("TR_TEL_TEST_EXISTING");
    (void)unlink(path);
}

static void test_parse_and_scrub(void) {
    tr_telemetry_record_t rec;

    CHECK(!tr_telemetry_parse_line("   \r\n", &rec));

    CHECK(tr_telemetry_parse_line("\x1b[33m[tailscale] serve failed (falling back to local URL)\x1b[0m\n", &rec));
    CHECK(strcmp(rec.level, "WARN") == 0);
    CHECK(strcmp(rec.tag, "tailremote.tailscale") == 0);
    CHECK(strstr(rec.msg, "\x1b") == NULL);

    CHECK(tr_telemetry_parse_line("[portal] Error: failed to open PipeWire stream\n", &rec));
    CHECK(strcmp(rec.level, "ERROR") == 0);
    CHECK(strcmp(rec.tag, "tailremote.portal") == 0);

    CHECK(tr_telemetry_parse_line("FATAL: SIGSEGV in encoder\n", &rec));
    CHECK(strcmp(rec.level, "FATAL") == 0);
    CHECK(strcmp(rec.tag, "tailremote") == 0);

    CHECK(tr_telemetry_parse_line("Startup complete with 0 errors\n", &rec));
    CHECK(strcmp(rec.level, "INFO") == 0);

    CHECK(tr_telemetry_parse_line(
        "Request token=secret123&ok=1 Authorization: Bearer myjwt session=sess99 cookie=abc "
        "Auth Token: directtok https://deadbeef@logs.example.com/1\n", &rec));
    CHECK(strstr(rec.msg, "secret123") == NULL);
    CHECK(strstr(rec.msg, "myjwt") == NULL);
    CHECK(strstr(rec.msg, "sess99") == NULL);
    CHECK(strstr(rec.msg, "directtok") == NULL);
    CHECK(strstr(rec.msg, "deadbeef") == NULL);
    CHECK(strstr(rec.msg, "token=[REDACTED]") != NULL);
    CHECK(strstr(rec.msg, "Authorization: Bearer [REDACTED]") != NULL);
    CHECK(strstr(rec.msg, "session=[REDACTED]") != NULL);
    CHECK(strstr(rec.msg, "cookie=[REDACTED]") != NULL);
    CHECK(strstr(rec.msg, "Auth Token: [REDACTED]") != NULL);
    CHECK(strstr(rec.msg, "https://[REDACTED]@logs.example.com/1") != NULL);

    CHECK(tr_telemetry_parse_line(
        "[logind] Watching LockedHint session=/org/freedesktop/login1/session/_37\n", &rec));
    CHECK(strstr(rec.msg, "session=/org/freedesktop/login1/session/_37") != NULL);
    CHECK(strstr(rec.msg, "[REDACTED]") == NULL);

    uint64_t before = tr_telemetry_portal_timeouts();
    tr_telemetry_inc_portal_timeout();
    CHECK(tr_telemetry_portal_timeouts() == before + 1u);
}

static void test_json_formatting(void) {
    tr_telemetry_record_t rec;
    CHECK(tr_telemetry_parse_line("[encoder] bad \"quote\" \\ slash\n", &rec));
    char line[1024];
    CHECK(tr_telemetry_format_vlogs_jsonline("2026-12-31T00:00:00.000Z", "test-host", "2.6.1",
                                             &rec, line, sizeof(line)));
    CHECK(strstr(line, "\"app\":\"tailremote\"") != NULL);
    CHECK(strstr(line, "\"device\":\"test-host\"") != NULL);
    CHECK(strstr(line, "\"version\":\"2.6.1\"") != NULL);
    CHECK(strstr(line, "\"tag\":\"tailremote.encoder\"") != NULL);
    CHECK(strstr(line, "\\\"quote\\\"") != NULL);
    CHECK(strstr(line, "\\\\ slash") != NULL);
}

typedef struct {
    int srv_fd;
    char req_buf[4096];
    ssize_t req_len;
} srv_ctx_t;

static void *one_shot_server(void *arg) {
    srv_ctx_t *ctx = (srv_ctx_t *)arg;
    int cfd = accept(ctx->srv_fd, NULL, NULL);
    if (cfd < 0) return NULL;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    size_t total = 0;
    while (total + 1 < sizeof(ctx->req_buf)) {
        ssize_t r = recv(cfd, ctx->req_buf + total, sizeof(ctx->req_buf) - 1 - total, 0);
        if (r <= 0) break;
        total += (size_t)r;
        ctx->req_buf[total] = '\0';
        char *sep = strstr(ctx->req_buf, "\r\n\r\n");
        if (sep) {
            const char *cl = strstr(ctx->req_buf, "Content-Length:");
            if (!cl) cl = strstr(ctx->req_buf, "content-length:");
            if (cl) {
                long need = strtol(cl + 15, NULL, 10);
                if ((long)(total - (size_t)(sep + 4 - ctx->req_buf)) >= need) break;
            }
        }
    }
    ctx->req_len = (ssize_t)total;
    static const char k_resp[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
    (void)send(cfd, k_resp, sizeof(k_resp) - 1, 0);
    close(cfd);
    return NULL;
}

static void test_loopback_http_post(void) {
    if (!tr_curl_get()) {
        printf("[test_telemetry] SKIP loopback HTTP POST (libcurl unavailable)\n");
        return;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        .sin_port = 0,
    };
    CHECK(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    CHECK(listen(fd, 2) == 0);
    socklen_t alen = sizeof(addr);
    CHECK(getsockname(fd, (struct sockaddr *)&addr, &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);

    srv_ctx_t ctx = { .srv_fd = fd, .req_len = 0 };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, one_shot_server, &ctx) == 0);

    char raw_dsn[128];
    snprintf(raw_dsn, sizeof(raw_dsn), "http://testpubkey@127.0.0.1:%u/1", (unsigned)port);
    tr_glitchtip_dsn_t dsn;
    CHECK(tr_glitchtip_parse_dsn(raw_dsn, &dsn));

    tr_glitchtip_event_t ev = {
        .level = "error",
        .logger = "tailremote.test",
        .release = "tailremote@2.6.1",
        .environment = "test",
        .server_name = "test-host",
        .pkg_source = "rpm",
        .message = "loopback test event",
        .extra_mode = "test",
    };
    CHECK(tr_glitchtip_send_event(&dsn, &ev));
    CHECK(pthread_join(th, NULL) == 0);
    close(fd);

    CHECK(strstr(ctx.req_buf, "POST /api/1/store/ HTTP/1.1") != NULL);
    CHECK(strstr(ctx.req_buf, "sentry_key=testpubkey") != NULL);
    CHECK(strstr(ctx.req_buf, "\"platform\":\"native\"") != NULL);
    CHECK(strstr(ctx.req_buf, "\"message\":\"loopback test event\"") != NULL);
}

int main(void) {
    test_dsn_parsing();
    test_env_loading();
    test_parse_and_scrub();
    test_json_formatting();
    test_loopback_http_post();
    printf("[test_telemetry] PASS (%d checks)\n", g_checks);
    return 0;
}
