#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_KDE_MAX_OUTPUTS 16
#define TR_KDE_MAX_PANELS  32

typedef struct {
    char virtual_name[64];
    char phys_names[TR_KDE_MAX_OUTPUTS][64];
    size_t phys_count;
    int virtual_priority;
    bool has_virtual;
    bool needs_reprioritize;
} tr_kde_kscreen_plan_t;

typedef struct {
    char connector[64];
    uint32_t panel_ids[TR_KDE_MAX_PANELS];
    size_t count;
} tr_kde_panel_state_t;

/* Lifecycle hooks called by tr_portal_virtual.c (no-op outside KDE Plasma). */
void tr_kde_plasma_on_virtual_created(const char *mapping_id);
void tr_kde_plasma_on_virtual_removing(const char *mapping_id);

/* Pure, unit-testable helpers. */
bool tr_kde_plasma_is_safe_connector(const char *name);
bool tr_kde_plasma_parse_kscreen_json(const char *json, size_t len,
                                      const char *mapping_id_hint,
                                      tr_kde_kscreen_plan_t *out);
bool tr_kde_plasma_parse_panel_output(const char *out, int *screen_out,
                                      uint32_t *ids_out, size_t cap,
                                      size_t *count_out);
bool tr_kde_plasma_state_path(char *out, size_t cap);
bool tr_kde_plasma_state_load(tr_kde_panel_state_t *out);
bool tr_kde_plasma_state_save(const tr_kde_panel_state_t *st);

#ifdef __cplusplus
}
#endif
