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
#include <strings.h>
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
#define TR_KDE_PLASMASHELLRC_MAX_BYTES   (128 * 1024)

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

static int cmp_u32_asc(const void *a, const void *b) {
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    if (va < vb) return -1;
    if (va > vb) return 1;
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

static tr_kde_panel_loc_t parse_loc_token(const char *tok, size_t len) {
    if (len == 3 && strncasecmp(tok, "top", 3) == 0) return TR_KDE_LOC_TOP;
    if (len == 6 && strncasecmp(tok, "bottom", 6) == 0) return TR_KDE_LOC_BOTTOM;
    if (len == 4 && strncasecmp(tok, "left", 4) == 0) return TR_KDE_LOC_LEFT;
    if (len == 5 && strncasecmp(tok, "right", 5) == 0) return TR_KDE_LOC_RIGHT;
    return TR_KDE_LOC_UNKNOWN;
}

static bool parse_vinfo_full(const char *out, int *vs_out,
                             int *vw_out, int *vh_out,
                             int *pw_out, int *ph_out,
                             tr_kde_panel_info_t *panels_out,
                             size_t cap, size_t *count_out) {
    if (vs_out) *vs_out = -1;
    if (vw_out) *vw_out = 0;
    if (vh_out) *vh_out = 0;
    if (pw_out) *pw_out = 0;
    if (ph_out) *ph_out = 0;
    if (count_out) *count_out = 0;
    if (!out) return false;

    const char *p = strstr(out, "vinfo:");
    if (!p) return false;
    p += 6;

    char *end = NULL;
    long vs = strtol(p, &end, 10);
    if (!end || end == p || *end != ':' || vs < -1 || vs > 1000) return false;
    p = end + 1;

    long vw = strtol(p, &end, 10);
    if (!end || end == p || *end != 'x' || vw < 0 || vw > 32768) return false;
    p = end + 1;

    long vh = strtol(p, &end, 10);
    if (!end || end == p || vh < 0 || vh > 32768) return false;
    p = end;

    long pw = 0, ph = 0;
    if (*p == ':') {
        p++;
        pw = strtol(p, &end, 10);
        if (!end || end == p || *end != 'x' || pw < 0 || pw > 32768) return false;
        p = end + 1;
        ph = strtol(p, &end, 10);
        if (!end || end == p || ph < 0 || ph > 32768) return false;
        p = end;
    }

    if (*p != '|') return false;
    p++;

    if (vs_out) *vs_out = (int)vs;
    if (vw_out) *vw_out = (int)vw;
    if (vh_out) *vh_out = (int)vh;
    if (pw_out) *pw_out = (int)pw;
    if (ph_out) *ph_out = (int)ph;

    size_t count = 0;
    bool expect_entry = false;
    while (*p && *p != '\n' && *p != '\r') {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n' || *p == '\r') {
            if (expect_entry) return false;
            break;
        }
        if (!isdigit((unsigned char)*p)) return false;
        errno = 0;
        unsigned long id = strtoul(p, &end, 10);
        if (errno != 0 || !end || end == p || id == 0 || id > UINT32_MAX || *end != ':') {
            return false;
        }
        p = end + 1;

        long scr = strtol(p, &end, 10);
        if (!end || end == p || *end != ':' || scr < -1 || scr > 1000) return false;
        p = end + 1;

        const char *loc_start = p;
        while (*p && *p != ':' && *p != ',' && *p != '\n' && *p != '\r') p++;
        if (*p != ':') return false;
        tr_kde_panel_loc_t loc = parse_loc_token(loc_start, (size_t)(p - loc_start));
        p++;

        const char *ff_start = p;
        while (*p && *p != ',' && *p != '\n' && *p != '\r' && *p != ' ' && *p != '\t') p++;
        size_t ff_len = (size_t)(p - ff_start);
        bool vertical = false;
        if (ff_len == 8 && strncasecmp(ff_start, "vertical", 8) == 0) {
            vertical = true;
        } else if (ff_len == 10 && strncasecmp(ff_start, "horizontal", 10) == 0) {
            vertical = false;
        } else {
            return false;
        }

        if (panels_out && count < cap) {
            panels_out[count].id = (uint32_t)id;
            panels_out[count].screen = (int)scr;
            panels_out[count].loc = loc;
            panels_out[count].vertical = vertical;
        }
        count++;
        expect_entry = false;

        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            p++;
            expect_entry = true;
            continue;
        }
        if (*p == '\0' || *p == '\n' || *p == '\r') break;
        return false;
    }
    if (expect_entry) return false;
    if (count_out) *count_out = (panels_out && count > cap) ? cap : count;
    return true;
}

bool tr_kde_plasma_parse_vinfo_output(const char *out, int *vs_out,
                                      int *vw_out, int *vh_out,
                                      tr_kde_panel_info_t *panels_out,
                                      size_t cap, size_t *count_out) {
    return parse_vinfo_full(out, vs_out, vw_out, vh_out, NULL, NULL,
                            panels_out, cap, count_out);
}

bool tr_kde_plasma_parse_kwin_docks(const char *csv,
                                    tr_kde_panel_loc_t *locs_out,
                                    size_t cap, size_t *count_out) {
    if (count_out) *count_out = 0;
    if (!csv) return false;

    const char *p = csv;
    size_t count = 0;
    bool expect_tok = false;
    while (*p && *p != '\n' && *p != '\r') {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\n' || *p == '\r') {
            if (expect_tok) return false;
            break;
        }
        const char *start = p;
        while (*p && *p != ',' && *p != '\n' && *p != '\r' && *p != ' ' && *p != '\t') p++;
        tr_kde_panel_loc_t loc = parse_loc_token(start, (size_t)(p - start));
        if (loc == TR_KDE_LOC_UNKNOWN) return false;
        if (locs_out && count < cap) {
            locs_out[count] = loc;
        }
        count++;
        expect_tok = false;

        while (*p == ' ' || *p == '\t') p++;
        if (*p == ',') {
            p++;
            expect_tok = true;
            continue;
        }
        if (*p == '\0' || *p == '\n' || *p == '\r') break;
        return false;
    }
    if (expect_tok) return false;
    if (count_out) *count_out = (locs_out && count > cap) ? cap : count;
    return true;
}

bool tr_kde_plasma_plasmashellrc_matches_dim(const char *rc_text,
                                             uint32_t panel_id,
                                             bool vertical,
                                             int target_dim,
                                             int primary_dim) {
    if (!rc_text || panel_id == 0 || target_dim <= 0 || target_dim == primary_dim) {
        return false;
    }
    char needle[96];
    int n = snprintf(needle, sizeof(needle), "[PlasmaViews][Panel %u][%s%d]",
                     panel_id, vertical ? "Vertical" : "Horizontal", target_dim);
    if (n <= 0 || (size_t)n >= sizeof(needle)) return false;
    size_t nlen = (size_t)n;

    const char *p = rc_text;
    while (*p) {
        if (strncmp(p, needle, nlen) == 0) {
            char after = p[nlen];
            if (after == '\0' || after == '\n' || after == '\r') {
                return true;
            }
        }
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    return false;
}

static bool u32_in_list(uint32_t val, const uint32_t *list, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (list[i] == val) return true;
    }
    return false;
}

size_t tr_kde_plasma_select_virtual_panels(
    int vs, int virt_w, int virt_h, int primary_w, int primary_h,
    const tr_kde_panel_info_t *panels, size_t panel_count,
    const uint32_t *baseline_ids, size_t baseline_count,
    const tr_kde_panel_loc_t *kwin_dock_locs, size_t kwin_dock_count,
    bool have_kwin_docks, const char *plasmashellrc_text,
    uint32_t *out_ids, size_t out_cap) {
    if (!panels || panel_count == 0 || !out_ids || out_cap == 0 || vs < 0) {
        return 0;
    }

    size_t n = panel_count <= TR_KDE_MAX_PANELS ? panel_count : TR_KDE_MAX_PANELS;
    bool selected[TR_KDE_MAX_PANELS] = {false};
    bool dock_used[TR_KDE_MAX_PANELS] = {false};
    size_t dn = (kwin_dock_locs && kwin_dock_count > 0)
        ? (kwin_dock_count <= TR_KDE_MAX_PANELS ? kwin_dock_count : TR_KDE_MAX_PANELS)
        : 0;
    size_t out_n = 0;

    /* Rule 1: Direct screen match. */
    for (size_t i = 0; i < n; ++i) {
        if (panels[i].id == 0 || panels[i].screen != vs) continue;
        selected[i] = true;
        if (!u32_in_list(panels[i].id, out_ids, out_n) && out_n < out_cap) {
            out_ids[out_n++] = panels[i].id;
        }
        if (have_kwin_docks && panels[i].loc != TR_KDE_LOC_UNKNOWN) {
            for (size_t d = 0; d < dn; ++d) {
                if (!dock_used[d] && kwin_dock_locs[d] == panels[i].loc) {
                    dock_used[d] = true;
                    break;
                }
            }
        }
    }

    /* Rule 2: KWin-verified catch for Plasma 6.8 p.screen===0 bug (newest ID first). */
    if (have_kwin_docks) {
        bool visited[TR_KDE_MAX_PANELS] = {false};
        for (;;) {
            size_t best_idx = n;
            uint32_t best_id = 0;
            for (size_t i = 0; i < n; ++i) {
                if (visited[i] || selected[i]) continue;
                if (panels[i].id == 0 || panels[i].screen != 0) continue;
                if (baseline_ids && u32_in_list(panels[i].id, baseline_ids, baseline_count)) continue;
                if (panels[i].id >= best_id) {
                    best_id = panels[i].id;
                    best_idx = i;
                }
            }
            if (best_idx == n) break;
            visited[best_idx] = true;

            if (panels[best_idx].loc == TR_KDE_LOC_UNKNOWN) continue;
            for (size_t d = 0; d < dn; ++d) {
                if (!dock_used[d] && kwin_dock_locs[d] == panels[best_idx].loc) {
                    dock_used[d] = true;
                    selected[best_idx] = true;
                    if (!u32_in_list(panels[best_idx].id, out_ids, out_n) && out_n < out_cap) {
                        out_ids[out_n++] = panels[best_idx].id;
                    }
                    break;
                }
            }
        }
    } else if (plasmashellrc_text && plasmashellrc_text[0]) {
        /* Rule 3: Fallback using plasmashellrc [Horizontal<N>]/[Vertical<N>] hint. */
        for (size_t i = 0; i < n; ++i) {
            if (selected[i] || panels[i].id == 0 || panels[i].screen != 0) continue;
            if (baseline_ids && u32_in_list(panels[i].id, baseline_ids, baseline_count)) continue;
            int target_dim = panels[i].vertical ? virt_h : virt_w;
            int primary_dim = panels[i].vertical ? primary_h : primary_w;
            if (tr_kde_plasma_plasmashellrc_matches_dim(plasmashellrc_text, panels[i].id,
                                                        panels[i].vertical, target_dim, primary_dim)) {
                selected[i] = true;
                if (!u32_in_list(panels[i].id, out_ids, out_n) && out_n < out_cap) {
                    out_ids[out_n++] = panels[i].id;
                }
            }
        }
    }

    if (out_n > 1) {
        qsort(out_ids, out_n, sizeof(out_ids[0]), cmp_u32_asc);
    }
    return out_n;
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
static uint32_t g_baseline_ids[TR_KDE_MAX_PANELS];
static size_t g_baseline_count = 0;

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

static uint64_t now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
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

static bool query_plasmashell_vinfo(const char *connector,
                                    int *vs_out, int *vw_out, int *vh_out,
                                    int *pw_out, int *ph_out,
                                    tr_kde_panel_info_t *panels_out,
                                    size_t cap, size_t *count_out) {
    if (!tr_kde_plasma_is_safe_connector(connector)) return false;

    char script[768];
    int sn = snprintf(script, sizeof(script),
        "(function(){"
        "var vs=screenForConnector('%s');"
        "var g=(vs>=0)?screenGeometry(vs):null;"
        "var pg=screenGeometry(0);"
        "var vw=(g&&g.width>0)?Math.round(g.width):0;"
        "var vh=(g&&g.height>0)?Math.round(g.height):0;"
        "var pw=(pg&&pg.width>0)?Math.round(pg.width):0;"
        "var ph=(pg&&pg.height>0)?Math.round(pg.height):0;"
        "var ps=panels();"
        "var arr=[];"
        "for(var i=0;i<ps.length;i++){"
        "var p=ps[i];"
        "var ff=(p.formFactor==='vertical')?'vertical':'horizontal';"
        "arr.push(p.id+':'+p.screen+':'+p.location+':'+ff);"
        "}"
        "print('vinfo:'+vs+':'+vw+'x'+vh+':'+pw+'x'+ph+'|'+arr.join(','));"
        "})();",
        connector);
    if (sn <= 0 || (size_t)sn >= sizeof(script)) return false;

    char res[2048];
    if (!plasmashell_eval_script(script, res, sizeof(res))) return false;
    return parse_vinfo_full(res, vs_out, vw_out, vh_out, pw_out, ph_out,
                            panels_out, cap, count_out);
}

static char *read_plasmashellrc_alloc(void) {
    char path[PATH_MAX];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    int n = 0;
    if (xdg && xdg[0]) {
        n = snprintf(path, sizeof(path), "%s/plasmashellrc", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return NULL;
        n = snprintf(path, sizeof(path), "%s/.config/plasmashellrc", home);
    }
    if (n <= 0 || (size_t)n >= sizeof(path)) return NULL;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        close(fd);
        return NULL;
    }
    size_t to_read = (size_t)st.st_size;
    if (to_read > TR_KDE_PLASMASHELLRC_MAX_BYTES) {
        to_read = TR_KDE_PLASMASHELLRC_MAX_BYTES;
    }
    char *buf = (char *)malloc(to_read + 1);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t got = 0;
    while (got < to_read) {
        ssize_t r = read(fd, buf + got, to_read - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = '\0';
    return buf;
}

typedef struct {
    bool received;
    char csv[512];
} kwin_probe_ctx_t;

static int on_kwin_probe_report(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    kwin_probe_ctx_t *ctx = (kwin_probe_ctx_t *)userdata;
    const char *csv = NULL;
    if (sd_bus_message_read(m, "s", &csv) >= 0 && ctx) {
        snprintf(ctx->csv, sizeof(ctx->csv), "%s", csv ? csv : "");
        ctx->received = true;
    }
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable k_kwin_probe_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Report", "s", "", on_kwin_probe_report, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static bool query_kwin_virtual_docks(const char *connector,
                                     tr_kde_panel_loc_t *locs_out,
                                     size_t cap, size_t *count_out) {
    if (count_out) *count_out = 0;
    if (!tr_kde_plasma_is_safe_connector(connector)) return false;

    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) return false;
    (void)sd_bus_set_method_call_timeout(bus, 1000000ULL);

    const char *unique_name = NULL;
    if (sd_bus_get_unique_name(bus, &unique_name) < 0 || !unique_name || !unique_name[0]) {
        sd_bus_flush_close_unref(bus);
        return false;
    }

    kwin_probe_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    sd_bus_slot *vtable_slot = NULL;
    if (sd_bus_add_object_vtable(bus, &vtable_slot, "/TailRemoteKdeProbe",
                                 "org.tailremote.KdeProbe", k_kwin_probe_vtable, &ctx) < 0) {
        sd_bus_flush_close_unref(bus);
        return false;
    }

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) rt = "/tmp";
    char script_path[PATH_MAX];
    int pn = snprintf(script_path, sizeof(script_path), "%s/tailremote-kwin-probe-XXXXXX.js", rt);
    if (pn <= 0 || (size_t)pn >= sizeof(script_path)) {
        sd_bus_slot_unref(vtable_slot);
        sd_bus_flush_close_unref(bus);
        return false;
    }

    int fd = mkstemps(script_path, 3);
    if (fd < 0) {
        sd_bus_slot_unref(vtable_slot);
        sd_bus_flush_close_unref(bus);
        return false;
    }

    char script[1536];
    int sn = snprintf(script, sizeof(script),
        "(function(){"
        "var target='%s';"
        "var list=workspace.windowList?workspace.windowList():[];"
        "var edges=[];"
        "for(var i=0;i<list.length;++i){"
        "var w=list[i];"
        "if(!w||!w.dock||!w.output)continue;"
        "if(String(w.output.name||'')!==target)continue;"
        "var fg=w.frameGeometry;"
        "var og=w.output.geometry;"
        "var edge='bottom';"
        "if(fg&&og){"
        "if(fg.width>=fg.height){"
        "edge=((fg.y-og.y)<((og.y+og.height)-(fg.y+fg.height)))?'top':'bottom';"
        "}else{"
        "edge=((fg.x-og.x)<((og.x+og.width)-(fg.x+fg.width)))?'left':'right';"
        "}"
        "}"
        "edges.push(edge);"
        "}"
        "callDBus('%s','/TailRemoteKdeProbe','org.tailremote.KdeProbe','Report',edges.join(','));"
        "})();",
        connector, unique_name);
    bool wrote = (sn > 0 && (size_t)sn < sizeof(script) &&
                  write(fd, script, (size_t)sn) == (ssize_t)sn);
    close(fd);
    if (!wrote) {
        (void)unlink(script_path);
        sd_bus_slot_unref(vtable_slot);
        sd_bus_flush_close_unref(bus);
        return false;
    }

    (void)sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                             "org.kde.kwin.Scripting", "unloadScript",
                             NULL, NULL, "s", "tailremote_vdisp_probe");
    sd_bus_message *reply = NULL;
    int script_id = -1;
    int r = sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                               "org.kde.kwin.Scripting", "loadScript",
                               NULL, &reply, "ss", script_path, "tailremote_vdisp_probe");
    if (r >= 0 && reply) {
        (void)sd_bus_message_read(reply, "i", &script_id);
    }
    sd_bus_message_unref(reply);

    if (r >= 0 && script_id >= 0) {
        char obj_path[64];
        snprintf(obj_path, sizeof(obj_path), "/Scripting/Script%d", script_id);
        if (sd_bus_call_method(bus, "org.kde.KWin", obj_path,
                               "org.kde.kwin.Script", "run",
                               NULL, NULL, "") >= 0 ||
            sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                               "org.kde.kwin.Scripting", "start",
                               NULL, NULL, "") >= 0) {
            uint64_t deadline = now_mono_ms() + 500ULL;
            while (!ctx.received) {
                int pr = sd_bus_process(bus, NULL);
                if (pr > 0) continue;
                if (pr < 0) break;
                uint64_t now = now_mono_ms();
                if (now >= deadline) break;
                uint64_t rem_us = (deadline - now) * 1000ULL;
                (void)sd_bus_wait(bus, rem_us);
            }
        }
        (void)sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                                 "org.kde.kwin.Scripting", "unloadScript",
                                 NULL, NULL, "s", "tailremote_vdisp_probe");
    }

    (void)unlink(script_path);
    sd_bus_slot_unref(vtable_slot);
    sd_bus_flush_close_unref(bus);

    if (!ctx.received) return false;
    return tr_kde_plasma_parse_kwin_docks(ctx.csv, locs_out, cap, count_out);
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
            memset(&st, 0, sizeof(st));
            if (tr_kde_plasma_state_load(&st) && st.count > 0 && gen_is_current(my_gen)) {
                restore_saved_panels(plan.virtual_name, &st);
            }

            tr_kde_panel_info_t cur_panels[TR_KDE_MAX_PANELS];
            size_t cur_count = 0;
            int cur_vs = -1, cur_vw = 0, cur_vh = 0, cur_pw = 0, cur_ph = 0;
            if (gen_is_current(my_gen) &&
                query_plasmashell_vinfo(plan.virtual_name, &cur_vs, &cur_vw, &cur_vh,
                                        &cur_pw, &cur_ph, cur_panels, TR_KDE_MAX_PANELS,
                                        &cur_count)) {
                pthread_mutex_lock(&g_kde_mu);
                if (g_kde_gen == my_gen) {
                    g_baseline_count = 0;
                    for (size_t i = 0; i < cur_count && g_baseline_count < TR_KDE_MAX_PANELS; ++i) {
                        if (cur_panels[i].screen != cur_vs &&
                            !u32_in_list(cur_panels[i].id, st.panel_ids, st.count)) {
                            g_baseline_ids[g_baseline_count++] = cur_panels[i].id;
                        }
                    }
                    g_restore_completed = true;
                }
                pthread_mutex_unlock(&g_kde_mu);
            } else {
                pthread_mutex_lock(&g_kde_mu);
                if (g_kde_gen == my_gen) {
                    g_restore_completed = true;
                }
                pthread_mutex_unlock(&g_kde_mu);
            }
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
    g_baseline_count = 0;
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
    uint32_t baseline_ids[TR_KDE_MAX_PANELS];
    size_t baseline_count = 0;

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
    baseline_count = g_baseline_count;
    if (baseline_count > 0) {
        memcpy(baseline_ids, g_baseline_ids, baseline_count * sizeof(baseline_ids[0]));
    }
    g_baseline_count = 0;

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

    int vs = -1, vw = 0, vh = 0, pw = 0, ph = 0;
    tr_kde_panel_info_t panels[TR_KDE_MAX_PANELS];
    size_t panel_count = 0;
    if (!query_plasmashell_vinfo(connector, &vs, &vw, &vh, &pw, &ph,
                                 panels, TR_KDE_MAX_PANELS, &panel_count) ||
        vs < 0) {
        return;
    }

    tr_kde_panel_loc_t kwin_docks[TR_KDE_MAX_PANELS];
    size_t kwin_dock_count = 0;
    bool have_kwin_docks = query_kwin_virtual_docks(connector, kwin_docks,
                                                    TR_KDE_MAX_PANELS, &kwin_dock_count);
    char *rc_text = have_kwin_docks ? NULL : read_plasmashellrc_alloc();

    tr_kde_panel_state_t st;
    memset(&st, 0, sizeof(st));
    snprintf(st.connector, sizeof(st.connector), "%s", connector);
    st.count = tr_kde_plasma_select_virtual_panels(
        vs, vw, vh, pw, ph, panels, panel_count,
        baseline_ids, baseline_count,
        kwin_docks, kwin_dock_count, have_kwin_docks,
        rc_text, st.panel_ids, TR_KDE_MAX_PANELS);
    free(rc_text);

    if (st.count > 0) {
        /* Commit screen=vs and lastScreen=vs BEFORE KWin closes the virtual output. */
        restore_saved_panels(connector, &st);
        usleep(150000);
    }
    (void)tr_kde_plasma_state_save(&st);
#endif
}
