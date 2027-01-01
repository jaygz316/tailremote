#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "capture/portal/tr_portal_kde_plasma.h"
#include "capture/portal/tr_portal_kde.h"
#include "tr_json.h"
#include "tr_proc.h"
#include "tr_settings.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include <systemd/sd-bus.h>
#endif

#define TR_KDE_DEFAULT_VIRTUAL_CONNECTOR "Virtual-virtual-xdp-kde-"
#define TR_KDE_DBUS_TIMEOUT_US           1500000ULL
#define TR_KDE_KSCREEN_MAX_BYTES         (512 * 1024)
#define TR_KDE_STATE_MAX_BYTES           (64 * 1024)

bool tr_kde_plasma_is_safe_connector(const char *name) {
    if (!name || !name[0]) return false;
    size_t len = strlen(name);
    if (len >= 64) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

typedef struct {
    char name[64];
    int prio;
    size_t orig_idx;
} kde_phys_sort_item_t;

static int cmp_phys_sort_item(const void *a, const void *b) {
    const kde_phys_sort_item_t *pa = (const kde_phys_sort_item_t *)a;
    const kde_phys_sort_item_t *pb = (const kde_phys_sort_item_t *)b;
    if (pa->prio != pb->prio) {
        return (pa->prio < pb->prio) ? -1 : 1;
    }
    if (pa->orig_idx != pb->orig_idx) {
        return (pa->orig_idx < pb->orig_idx) ? -1 : 1;
    }
    return 0;
}

static bool is_virtual_connector(const char *name, const char *mapping_id_hint) {
    if (mapping_id_hint && mapping_id_hint[0] && strcmp(name, mapping_id_hint) == 0) {
        return true;
    }
    if (strncmp(name, "Virtual-", 8) == 0) {
        return true;
    }
    if (strstr(name, "xdp-kde") != NULL) {
        return true;
    }
    return false;
}

bool tr_kde_plasma_parse_kscreen_json(const char *json, size_t len,
                                      const char *mapping_id_hint,
                                      tr_kde_kscreen_plan_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!json || len == 0) return false;

    tr_jv_t *root = tr_json_parse(json, len);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }
    const tr_jv_t *outputs = tr_jv_get(root, "outputs");
    if (!tr_jv_is_arr(outputs)) {
        tr_json_free(root);
        return false;
    }

    kde_phys_sort_item_t phys[TR_KDE_MAX_OUTPUTS];
    size_t phys_count = 0;
    int max_phys_prio = 0;
    size_t n = tr_jv_len(outputs);

    for (size_t i = 0; i < n; ++i) {
        const tr_jv_t *o = tr_jv_at(outputs, i);
        if (!tr_jv_is_obj(o)) continue;
        const char *name = tr_jv_str(tr_jv_get(o, "name"), "");
        if (!tr_kde_plasma_is_safe_connector(name)) continue;

        if (!tr_jv_bool(tr_jv_get(o, "connected"), false)) continue;

        bool is_virt = is_virtual_connector(name, mapping_id_hint);
        const tr_jv_t *enabled_v = tr_jv_get(o, "enabled");
        bool enabled = enabled_v ? tr_jv_bool(enabled_v, false) : is_virt;
        if (!enabled) continue;

        int raw_prio = (int)tr_jv_i64(tr_jv_get(o, "priority"), 0);
        if (is_virt) {
            if (!out->has_virtual) {
                snprintf(out->virtual_name, sizeof(out->virtual_name), "%s", name);
                out->virtual_priority = raw_prio;
                out->has_virtual = true;
            }
            continue;
        }

        if (phys_count < TR_KDE_MAX_OUTPUTS) {
            int sort_prio = (raw_prio > 0) ? raw_prio : INT_MAX;
            snprintf(phys[phys_count].name, sizeof(phys[phys_count].name), "%s", name);
            phys[phys_count].prio = sort_prio;
            phys[phys_count].orig_idx = phys_count;
            if (sort_prio > max_phys_prio) {
                max_phys_prio = sort_prio;
            }
            phys_count++;
        }
    }

    tr_json_free(root);

    if (phys_count > 1) {
        qsort(phys, phys_count, sizeof(phys[0]), cmp_phys_sort_item);
    }
    out->phys_count = phys_count;
    for (size_t i = 0; i < phys_count; ++i) {
        snprintf(out->phys_names[i], sizeof(out->phys_names[i]), "%s", phys[i].name);
    }

    if (out->has_virtual && out->phys_count > 0 &&
        (out->virtual_priority <= 0 || out->virtual_priority <= max_phys_prio)) {
        out->needs_reprioritize = true;
    }
    return out->has_virtual;
}

bool tr_kde_plasma_parse_panel_output(const char *out, int *screen_out,
                                      uint32_t *ids_out, size_t cap,
                                      size_t *count_out) {
    if (screen_out) *screen_out = -1;
    if (count_out) *count_out = 0;
    if (!out) return false;

    const char *p = strstr(out, "panels:");
    if (!p) return false;
    p += 7;

    char *end = NULL;
    long scr = strtol(p, &end, 10);
    if (!end || end == p || *end != ':') return false;
    if (scr < -1 || scr > 1000) return false;
    if (screen_out) *screen_out = (int)scr;

    p = end + 1;
    size_t count = 0;
    bool expect_id = false;
    while (*p && *p != '\n' && *p != '\r') {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n' || *p == '\r') {
            if (expect_id) return false;
            break;
        }
        if (!isdigit((unsigned char)*p)) return false;
        errno = 0;
        unsigned long id = strtoul(p, &end, 10);
        if (errno != 0 || !end || end == p || id == 0 || id > UINT32_MAX) {
            return false;
        }
        if (ids_out && count < cap) {
            ids_out[count] = (uint32_t)id;
        }
        count++;
        expect_id = false;
        p = end;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            p++;
            expect_id = true;
            continue;
        }
        if (*p == '\0' || *p == '\n' || *p == '\r') break;
        return false;
    }
    if (expect_id) return false;
    if (count_out) *count_out = (ids_out && count > cap) ? cap : count;
    return true;
}

bool tr_kde_plasma_state_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("TAILREMOTE_KDE_VDISP_STATE_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/kde_vdisp_panels.json", dir);
    return n > 0 && (size_t)n < cap;
}

bool tr_kde_plasma_state_load(tr_kde_panel_state_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    char path[PATH_MAX];
    if (!tr_kde_plasma_state_path(path, sizeof(path))) return false;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        st.st_size <= 0 || st.st_size >= (off_t)TR_KDE_STATE_MAX_BYTES) {
        close(fd);
        return false;
    }

    char *buf = (char *)malloc((size_t)st.st_size + 1);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + got, (size_t)st.st_size - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return false;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = '\0';

    tr_jv_t *root = tr_json_parse(buf, got);
    free(buf);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    const char *conn = tr_jv_str(tr_jv_get(root, "connector"), "");
    if (tr_kde_plasma_is_safe_connector(conn)) {
        snprintf(out->connector, sizeof(out->connector), "%s", conn);
    }

    const tr_jv_t *arr = tr_jv_get(root, "panelIds");
    if (!tr_jv_is_arr(arr)) {
        tr_json_free(root);
        memset(out, 0, sizeof(*out));
        return false;
    }

    size_t n = tr_jv_len(arr);
    for (size_t i = 0; i < n && out->count < TR_KDE_MAX_PANELS; ++i) {
        const tr_jv_t *item = tr_jv_at(arr, i);
        if (!tr_jv_is_int(item)) continue;
        int64_t id = tr_jv_i64(item, 0);
        if (id > 0 && id <= (int64_t)UINT32_MAX) {
            out->panel_ids[out->count++] = (uint32_t)id;
        }
    }

    tr_json_free(root);
    return true;
}

bool tr_kde_plasma_state_save(const tr_kde_panel_state_t *st) {
    if (!st) return false;
    char path[PATH_MAX];
    if (!tr_kde_plasma_state_path(path, sizeof(path))) return false;

    tr_jb_t jb;
    tr_jb_init(&jb, 256);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "connector", st->connector);
    tr_jb_kv_arr_begin(&jb, "panelIds");
    size_t n = st->count <= TR_KDE_MAX_PANELS ? st->count : TR_KDE_MAX_PANELS;
    for (size_t i = 0; i < n; ++i) {
        tr_jb_uint(&jb, st->panel_ids[i]);
    }
    tr_jb_arr_end(&jb);
    tr_jb_obj_end(&jb);

    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    if (!json) return false;

    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) {
        free(json);
        return false;
    }
    bool ok = tr_settings_write_atomic_0600(path, json, jlen);
    tr_settings_lock_release(lock_fd);
    free(json);
    return ok;
}

#ifdef TAILREMOTE_HAS_SDBUS
static pthread_mutex_t g_kde_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_worker_done_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_kde_gen = 0;
static int g_worker_count = 0;
static bool g_restore_completed = false;
static char g_active_connector[64] = {0};

typedef struct {
    uint64_t gen;
    char mapping_id[64];
} kde_worker_arg_t;

static bool gen_is_current(uint64_t gen) {
    pthread_mutex_lock(&g_kde_mu);
    bool cur = (g_kde_gen == gen);
    pthread_mutex_unlock(&g_kde_mu);
    return cur;
}

static void sleep_ms_guarded(uint64_t gen, int total_ms) {
    int left = total_ms;
    while (left > 0 && gen_is_current(gen)) {
        int step = left > 50 ? 50 : left;
        usleep((useconds_t)step * 1000u);
        left -= step;
    }
}

static bool plasmashell_eval_script(const char *script, char *out, size_t out_cap) {
    if (out && out_cap > 0) out[0] = '\0';
    if (!script || !script[0]) return false;

    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) return false;
    (void)sd_bus_set_method_call_timeout(bus, TR_KDE_DBUS_TIMEOUT_US);

    sd_bus_message *reply = NULL;
    int r = sd_bus_call_method(bus, "org.kde.plasmashell", "/PlasmaShell",
                               "org.kde.PlasmaShell", "evaluateScript",
                               NULL, &reply, "s", script);
    bool ok = false;
    if (r >= 0 && reply) {
        const char *res = NULL;
        if (sd_bus_message_read(reply, "s", &res) >= 0) {
            if (out && out_cap > 0 && res) {
                snprintf(out, out_cap, "%s", res);
            }
            ok = true;
        }
    }
    sd_bus_message_unref(reply);
    sd_bus_flush_close_unref(bus);
    return ok;
}

static bool query_kscreen_plan(const char *mapping_id_hint, tr_kde_kscreen_plan_t *plan) {
    if (!tr_proc_find_in_path("kscreen-doctor")) return false;
    const char *argv[] = { "kscreen-doctor", "-j", NULL };
    char *buf = NULL;
    size_t len = 0;
    int ec = -1;
    int rc = tr_proc_capture(argv, 2000, TR_KDE_KSCREEN_MAX_BYTES, false, &buf, &len, &ec);
    bool ok = (rc == 0 && ec == 0 && buf &&
               tr_kde_plasma_parse_kscreen_json(buf, len, mapping_id_hint, plan));
    free(buf);
    return ok;
}

static void apply_kscreen_priorities(const tr_kde_kscreen_plan_t *plan) {
    if (!plan || !plan->has_virtual || !plan->needs_reprioritize) return;
    if (!tr_proc_find_in_path("kscreen-doctor")) return;

    char args_buf[TR_KDE_MAX_OUTPUTS + 1][96];
    const char *argv[TR_KDE_MAX_OUTPUTS + 3];
    size_t argc = 0;
    argv[argc++] = "kscreen-doctor";

    for (size_t i = 0; i < plan->phys_count; ++i) {
        int n = snprintf(args_buf[i], sizeof(args_buf[i]), "output.%s.priority.%zu",
                         plan->phys_names[i], i + 1);
        if (n <= 0 || (size_t)n >= sizeof(args_buf[i])) return;
        argv[argc++] = args_buf[i];
    }
    size_t vi = plan->phys_count;
    int vn = snprintf(args_buf[vi], sizeof(args_buf[vi]), "output.%s.priority.%zu",
                      plan->virtual_name, plan->phys_count + 1);
    if (vn <= 0 || (size_t)vn >= sizeof(args_buf[vi])) return;
    argv[argc++] = args_buf[vi];
    argv[argc] = NULL;

    char *out = NULL;
    size_t out_len = 0;
    int ec = -1;
    (void)tr_proc_capture(argv, 2000, 16 * 1024, false, &out, &out_len, &ec);
    free(out);
}

static int query_virtual_screen_index(const char *connector) {
    char script[256];
    int n = snprintf(script, sizeof(script), "print(screenForConnector('%s'));", connector);
    if (n <= 0 || (size_t)n >= sizeof(script)) return -1;

    char res[128];
    if (!plasmashell_eval_script(script, res, sizeof(res))) return -1;
    char *end = NULL;
    long idx = strtol(res, &end, 10);
    if (!end || end == res || idx < -1 || idx > 1000) return -1;
    return (int)idx;
}

static void restore_saved_panels(const char *connector, const tr_kde_panel_state_t *st) {
    if (!st || st->count == 0) return;

    char want[TR_KDE_MAX_PANELS * 16 + 16];
    size_t pos = 0;
    want[0] = '\0';
    size_t n = st->count <= TR_KDE_MAX_PANELS ? st->count : TR_KDE_MAX_PANELS;
    for (size_t i = 0; i < n; ++i) {
        int w = snprintf(want + pos, sizeof(want) - pos, "%s%u:true",
                         i > 0 ? "," : "", st->panel_ids[i]);
        if (w <= 0 || (size_t)w >= sizeof(want) - pos) break;
        pos += (size_t)w;
    }

    char script[1536];
    int sn = snprintf(script, sizeof(script),
        "(function(){"
        "var vs=screenForConnector('%s');"
        "if(vs<0)return;"
        "var want={%s};"
        "var g=screenGeometry(vs);"
        "var ps=panels();"
        "for(var i=0;i<ps.length;i++){"
        "var p=ps[i];"
        "if(!want[p.id])continue;"
        "if(p.screen!==vs)p.screen=vs;"
        "p.currentConfigGroup=[];"
        "p.writeConfig('lastScreen',vs);"
        "if(g&&g.width>0&&p.formFactor==='horizontal'){"
        "if(p.minimumLength>g.width)p.minimumLength=g.width;"
        "if(p.maximumLength>g.width)p.maximumLength=g.width;"
        "}"
        "}"
        "})();",
        connector, want);
    if (sn > 0 && (size_t)sn < sizeof(script)) {
        (void)plasmashell_eval_script(script, NULL, 0);
    }
}

static void *kde_on_created_worker(void *raw_arg) {
    kde_worker_arg_t *arg = (kde_worker_arg_t *)raw_arg;
    uint64_t my_gen = arg->gen;
    char mapping_id[64];
    snprintf(mapping_id, sizeof(mapping_id), "%s", arg->mapping_id);
    free(arg);

    tr_kde_kscreen_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    bool found = false;
    for (int attempt = 0; attempt < 15 && gen_is_current(my_gen); ++attempt) {
        if (query_kscreen_plan(mapping_id, &plan) && plan.has_virtual) {
            found = true;
            break;
        }
        sleep_ms_guarded(my_gen, 100);
    }

    if (found && gen_is_current(my_gen)) {
        pthread_mutex_lock(&g_kde_mu);
        if (g_kde_gen == my_gen) {
            snprintf(g_active_connector, sizeof(g_active_connector), "%s", plan.virtual_name);
        }
        pthread_mutex_unlock(&g_kde_mu);

        if (plan.needs_reprioritize) {
            apply_kscreen_priorities(&plan);
            sleep_ms_guarded(my_gen, 150);
        }

        int vs = -1;
        int wait_low_tries = 0;
        for (int attempt = 0; attempt < 20 && gen_is_current(my_gen); ++attempt) {
            vs = query_virtual_screen_index(plan.virtual_name);
            if (vs >= 0) {
                if (plan.phys_count == 0 || vs >= (int)plan.phys_count || wait_low_tries >= 5) {
                    break;
                }
                wait_low_tries++;
            }
            sleep_ms_guarded(my_gen, 100);
        }

        if (vs >= 0 && gen_is_current(my_gen)) {
            tr_kde_panel_state_t st;
            if (tr_kde_plasma_state_load(&st) && st.count > 0 && gen_is_current(my_gen)) {
                restore_saved_panels(plan.virtual_name, &st);
            }
            pthread_mutex_lock(&g_kde_mu);
            if (g_kde_gen == my_gen) {
                g_restore_completed = true;
            }
            pthread_mutex_unlock(&g_kde_mu);
        }
    }

    pthread_mutex_lock(&g_kde_mu);
    if (g_worker_count > 0) g_worker_count--;
    if (g_worker_count == 0) {
        pthread_cond_broadcast(&g_worker_done_cv);
    }
    pthread_mutex_unlock(&g_kde_mu);
    return NULL;
}
#endif

void tr_kde_plasma_on_virtual_created(const char *mapping_id) {
    if (!tr_portal_is_kde_desktop()) return;
#ifndef TAILREMOTE_HAS_SDBUS
    (void)mapping_id;
#else
    kde_worker_arg_t *arg = (kde_worker_arg_t *)calloc(1, sizeof(*arg));
    if (!arg) return;
    if (mapping_id && mapping_id[0]) {
        snprintf(arg->mapping_id, sizeof(arg->mapping_id), "%s", mapping_id);
    }

    pthread_mutex_lock(&g_kde_mu);
    uint64_t next_gen = ++g_kde_gen;
    g_restore_completed = false;
    g_active_connector[0] = '\0';
    arg->gen = next_gen;
    g_worker_count++;
    pthread_mutex_unlock(&g_kde_mu);

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, kde_on_created_worker, arg) != 0) {
        pthread_mutex_lock(&g_kde_mu);
        if (g_worker_count > 0) g_worker_count--;
        if (g_worker_count == 0) {
            pthread_cond_broadcast(&g_worker_done_cv);
        }
        pthread_mutex_unlock(&g_kde_mu);
        free(arg);
    }
    pthread_attr_destroy(&attr);
#endif
}

void tr_kde_plasma_on_virtual_removing(const char *mapping_id) {
    if (!tr_portal_is_kde_desktop()) return;
#ifndef TAILREMOTE_HAS_SDBUS
    (void)mapping_id;
#else
    char connector[64] = {0};
    bool can_snapshot = false;

    pthread_mutex_lock(&g_kde_mu);
    ++g_kde_gen;
    can_snapshot = g_restore_completed;
    g_restore_completed = false;
    if (g_active_connector[0]) {
        snprintf(connector, sizeof(connector), "%s", g_active_connector);
    } else if (mapping_id && mapping_id[0]) {
        snprintf(connector, sizeof(connector), "%s", mapping_id);
    } else {
        snprintf(connector, sizeof(connector), "%s", TR_KDE_DEFAULT_VIRTUAL_CONNECTOR);
    }
    g_active_connector[0] = '\0';

    if (g_worker_count > 0) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 500000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        while (g_worker_count > 0) {
            if (pthread_cond_timedwait(&g_worker_done_cv, &g_kde_mu, &ts) == ETIMEDOUT) {
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_kde_mu);

    if (!can_snapshot) return;
    if (!tr_kde_plasma_is_safe_connector(connector)) return;

    char script[512];
    int sn = snprintf(script, sizeof(script),
        "(function(){"
        "var vs=screenForConnector('%s');"
        "if(vs<0){print('panels:-1:');return;}"
        "var ps=panels();"
        "var ids=[];"
        "for(var i=0;i<ps.length;i++){"
        "var p=ps[i];"
        "if(p.screen===vs){"
        "p.currentConfigGroup=[];"
        "p.writeConfig('lastScreen',vs);"
        "ids.push(p.id);"
        "}"
        "}"
        "print('panels:'+vs+':'+ids.join(','));"
        "})();",
        connector);
    if (sn <= 0 || (size_t)sn >= sizeof(script)) return;

    char res[1024];
    if (!plasmashell_eval_script(script, res, sizeof(res))) return;

    tr_kde_panel_state_t st;
    memset(&st, 0, sizeof(st));
    snprintf(st.connector, sizeof(st.connector), "%s", connector);
    int vs = -1;
    if (tr_kde_plasma_parse_panel_output(res, &vs, st.panel_ids, TR_KDE_MAX_PANELS, &st.count) &&
        vs >= 0) {
        (void)tr_kde_plasma_state_save(&st);
    }
#endif
}
