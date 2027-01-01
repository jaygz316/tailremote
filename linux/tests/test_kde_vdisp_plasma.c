#include "capture/portal/tr_portal_kde_plasma.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_checks = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        ++g_checks;                                                         \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

static void test_safe_connector(void) {
    CHECK(tr_kde_plasma_is_safe_connector("Virtual-virtual-xdp-kde-"));
    CHECK(tr_kde_plasma_is_safe_connector("DP-3"));
    CHECK(tr_kde_plasma_is_safe_connector("HDMI-A-5"));
    CHECK(tr_kde_plasma_is_safe_connector("out.1_test-2"));

    CHECK(!tr_kde_plasma_is_safe_connector(NULL));
    CHECK(!tr_kde_plasma_is_safe_connector(""));
    CHECK(!tr_kde_plasma_is_safe_connector("Virtual';alert(1)//"));
    CHECK(!tr_kde_plasma_is_safe_connector("DP-3;rm -rf /"));
    CHECK(!tr_kde_plasma_is_safe_connector("DP 3"));
    CHECK(!tr_kde_plasma_is_safe_connector(
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
}

static void test_parse_kscreen_json(void) {
    static const char k_needs_reprio[] =
        "{"
        "  \"outputs\": ["
        "    {\"name\":\"HDMI-A-5\",\"enabled\":true,\"connected\":true,\"priority\":4},"
        "    {\"name\":\"DP-5\",\"enabled\":true,\"connected\":true,\"priority\":2},"
        "    {\"name\":\"DP-3\",\"enabled\":true,\"connected\":true,\"priority\":1},"
        "    {\"name\":\"Virtual-virtual-xdp-kde-\",\"enabled\":true,\"connected\":true,\"priority\":3},"
        "    {\"name\":\"DP-9\",\"enabled\":false,\"connected\":true,\"priority\":5},"
        "    {\"name\":\"DP-10\",\"enabled\":true,\"connected\":false,\"priority\":6}"
        "  ]"
        "}";

    tr_kde_kscreen_plan_t plan;
    CHECK(tr_kde_plasma_parse_kscreen_json(k_needs_reprio, strlen(k_needs_reprio), NULL, &plan));
    CHECK(plan.has_virtual);
    CHECK(strcmp(plan.virtual_name, "Virtual-virtual-xdp-kde-") == 0);
    CHECK(plan.virtual_priority == 3);
    CHECK(plan.needs_reprioritize);
    CHECK(plan.phys_count == 3);
    CHECK(strcmp(plan.phys_names[0], "DP-3") == 0);
    CHECK(strcmp(plan.phys_names[1], "DP-5") == 0);
    CHECK(strcmp(plan.phys_names[2], "HDMI-A-5") == 0);

    static const char k_already_last[] =
        "{"
        "  \"outputs\": ["
        "    {\"name\":\"DP-3\",\"enabled\":true,\"connected\":true,\"priority\":1},"
        "    {\"name\":\"DP-5\",\"enabled\":true,\"connected\":true,\"priority\":2},"
        "    {\"name\":\"HDMI-A-5\",\"enabled\":true,\"connected\":true,\"priority\":3},"
        "    {\"name\":\"Virtual-virtual-xdp-kde-\",\"enabled\":true,\"connected\":true,\"priority\":4}"
        "  ]"
        "}";

    CHECK(tr_kde_plasma_parse_kscreen_json(k_already_last, strlen(k_already_last), NULL, &plan));
    CHECK(plan.has_virtual);
    CHECK(plan.virtual_priority == 4);
    CHECK(!plan.needs_reprioritize);
    CHECK(plan.phys_count == 3);

    static const char k_hint_match[] =
        "{"
        "  \"outputs\": ["
        "    {\"name\":\"DP-3\",\"enabled\":true,\"connected\":true,\"priority\":1},"
        "    {\"name\":\"custom-remote-0\",\"enabled\":true,\"connected\":true,\"priority\":0}"
        "  ]"
        "}";

    CHECK(tr_kde_plasma_parse_kscreen_json(k_hint_match, strlen(k_hint_match), "custom-remote-0", &plan));
    CHECK(plan.has_virtual);
    CHECK(strcmp(plan.virtual_name, "custom-remote-0") == 0);
    CHECK(plan.needs_reprioritize);
    CHECK(plan.phys_count == 1);

    static const char k_omitted_enabled[] =
        "{"
        "  \"outputs\": ["
        "    {\"name\":\"Virtual-virtual-xdp-kde-\",\"connected\":true,\"priority\":3},"
        "    {\"name\":\"HDMI-A-5\",\"enabled\":true,\"connected\":true,\"priority\":4},"
        "    {\"name\":\"DP-3\",\"enabled\":true,\"connected\":true,\"priority\":1},"
        "    {\"name\":\"DP-5\",\"enabled\":true,\"connected\":true,\"priority\":2},"
        "    {\"name\":\"DP-9\",\"connected\":true,\"priority\":5}"
        "  ]"
        "}";

    CHECK(tr_kde_plasma_parse_kscreen_json(k_omitted_enabled, strlen(k_omitted_enabled), NULL, &plan));
    CHECK(plan.has_virtual);
    CHECK(strcmp(plan.virtual_name, "Virtual-virtual-xdp-kde-") == 0);
    CHECK(plan.virtual_priority == 3);
    CHECK(plan.needs_reprioritize);
    CHECK(plan.phys_count == 3);
    CHECK(strcmp(plan.phys_names[0], "DP-3") == 0);
    CHECK(strcmp(plan.phys_names[1], "DP-5") == 0);
    CHECK(strcmp(plan.phys_names[2], "HDMI-A-5") == 0);

    static const char k_no_virtual[] =
        "{\"outputs\":[{\"name\":\"DP-3\",\"enabled\":true,\"connected\":true,\"priority\":1}]}";

    CHECK(!tr_kde_plasma_parse_kscreen_json(k_no_virtual, strlen(k_no_virtual), NULL, &plan));
    CHECK(!plan.has_virtual);
    CHECK(!plan.needs_reprioritize);
    CHECK(plan.phys_count == 1);

    CHECK(!tr_kde_plasma_parse_kscreen_json("not json", 8, NULL, &plan));
    CHECK(!tr_kde_plasma_parse_kscreen_json(NULL, 0, NULL, &plan));
}

static void test_parse_panel_output(void) {
    int screen = -99;
    uint32_t ids[8];
    size_t count = 99;

    CHECK(tr_kde_plasma_parse_panel_output("panels:3:", &screen, ids, 8, &count));
    CHECK(screen == 3);
    CHECK(count == 0);

    CHECK(tr_kde_plasma_parse_panel_output("panels:3:183\n", &screen, ids, 8, &count));
    CHECK(screen == 3);
    CHECK(count == 1);
    CHECK(ids[0] == 183);

    CHECK(tr_kde_plasma_parse_panel_output("noise panels:3:183,210", &screen, ids, 8, &count));
    CHECK(screen == 3);
    CHECK(count == 2);
    CHECK(ids[0] == 183);
    CHECK(ids[1] == 210);

    CHECK(tr_kde_plasma_parse_panel_output("panels:-1:", &screen, ids, 8, &count));
    CHECK(screen == -1);
    CHECK(count == 0);

    CHECK(!tr_kde_plasma_parse_panel_output("garbage", &screen, ids, 8, &count));
    CHECK(!tr_kde_plasma_parse_panel_output("panels:3:abc", &screen, ids, 8, &count));
    CHECK(!tr_kde_plasma_parse_panel_output("panels:3:0", &screen, ids, 8, &count));
    CHECK(!tr_kde_plasma_parse_panel_output("panels:3:183,", &screen, ids, 8, &count));
}

static void test_parse_vinfo_and_docks(void) {
    int vs = -99, vw = -1, vh = -1;
    tr_kde_panel_info_t panels[8];
    size_t count = 99;

    CHECK(tr_kde_plasma_parse_vinfo_output("vinfo:3:1920x1080|", &vs, &vw, &vh, panels, 8, &count));
    CHECK(vs == 3 && vw == 1920 && vh == 1080 && count == 0);

    CHECK(tr_kde_plasma_parse_vinfo_output(
        "vinfo:3:1920x1080:3440x1440|4:0:top:horizontal,47:1:left:vertical,266:0:bottom:horizontal\n",
        &vs, &vw, &vh, panels, 8, &count));
    CHECK(vs == 3 && vw == 1920 && vh == 1080 && count == 3);
    CHECK(panels[0].id == 4 && panels[0].screen == 0 && panels[0].loc == TR_KDE_LOC_TOP && !panels[0].vertical);
    CHECK(panels[1].id == 47 && panels[1].screen == 1 && panels[1].loc == TR_KDE_LOC_LEFT && panels[1].vertical);
    CHECK(panels[2].id == 266 && panels[2].screen == 0 && panels[2].loc == TR_KDE_LOC_BOTTOM && !panels[2].vertical);

    CHECK(tr_kde_plasma_parse_vinfo_output("vinfo:-1:0x0|", &vs, &vw, &vh, panels, 8, &count));
    CHECK(vs == -1 && vw == 0 && vh == 0 && count == 0);

    CHECK(!tr_kde_plasma_parse_vinfo_output("bad", &vs, &vw, &vh, panels, 8, &count));
    CHECK(!tr_kde_plasma_parse_vinfo_output("vinfo:3:1920x1080|4:0:top:horizontal,", &vs, &vw, &vh, panels, 8, &count));
    CHECK(!tr_kde_plasma_parse_vinfo_output("vinfo:3:1920x1080|4:0:top:diag", &vs, &vw, &vh, panels, 8, &count));

    tr_kde_panel_loc_t locs[8];
    CHECK(tr_kde_plasma_parse_kwin_docks("", locs, 8, &count));
    CHECK(count == 0);
    CHECK(tr_kde_plasma_parse_kwin_docks("bottom", locs, 8, &count));
    CHECK(count == 1 && locs[0] == TR_KDE_LOC_BOTTOM);
    CHECK(tr_kde_plasma_parse_kwin_docks("top,bottom,left,right", locs, 8, &count));
    CHECK(count == 4 && locs[0] == TR_KDE_LOC_TOP && locs[1] == TR_KDE_LOC_BOTTOM &&
          locs[2] == TR_KDE_LOC_LEFT && locs[3] == TR_KDE_LOC_RIGHT);
    CHECK(!tr_kde_plasma_parse_kwin_docks("bottom,", locs, 8, &count));
    CHECK(!tr_kde_plasma_parse_kwin_docks("center", locs, 8, &count));
}

static void test_plasmashellrc_and_select(void) {
    static const char k_rc[] =
        "[PlasmaViews][Panel 4][Horizontal3440]\n"
        "maxLength=3360\n"
        "[PlasmaViews][Panel 239][Horizontal3072]\n"
        "maxLength=3360\n"
        "[PlasmaViews][Panel 266][Horizontal1920]\n"
        "maxLength=3360\n";

    CHECK(tr_kde_plasma_plasmashellrc_matches_dim(k_rc, 266, false, 1920, 3440));
    CHECK(!tr_kde_plasma_plasmashellrc_matches_dim(k_rc, 239, false, 1920, 3440));
    CHECK(!tr_kde_plasma_plasmashellrc_matches_dim(k_rc, 4, false, 3440, 3440));
    CHECK(!tr_kde_plasma_plasmashellrc_matches_dim(k_rc, 266, true, 1920, 3440));

    /* Case 1: Direct p.screen == vs match */
    tr_kde_panel_info_t p_direct[] = {
        {4, 0, TR_KDE_LOC_TOP, false},
        {47, 1, TR_KDE_LOC_TOP, false},
        {237, 3, TR_KDE_LOC_BOTTOM, false},
    };
    uint32_t base[] = {4, 47};
    uint32_t out[8];
    size_t n = tr_kde_plasma_select_virtual_panels(
        3, 1920, 1080, 3440, 1440, p_direct, 3, base, 2, NULL, 0, false, NULL, out, 8);
    CHECK(n == 1 && out[0] == 237);

    /* Case 2: Exact Panel 266 Plasma 6.8 bug (p.screen==0 while KWin dock is on virtual bottom) */
    tr_kde_panel_info_t p_bug[] = {
        {4, 0, TR_KDE_LOC_TOP, false},
        {47, 1, TR_KDE_LOC_TOP, false},
        {239, 0, TR_KDE_LOC_BOTTOM, false},
        {266, 0, TR_KDE_LOC_BOTTOM, false},
    };
    tr_kde_panel_loc_t docks_bottom[] = {TR_KDE_LOC_BOTTOM};
    n = tr_kde_plasma_select_virtual_panels(
        3, 1920, 1080, 3440, 1440, p_bug, 4, base, 2,
        docks_bottom, 1, true, k_rc, out, 8);
    CHECK(n == 1 && out[0] == 266);

    /* Case 3: New panel added on physical DP-3 (KWin reports 0 docks on virtual) */
    tr_kde_panel_info_t p_phys[] = {
        {4, 0, TR_KDE_LOC_TOP, false},
        {47, 1, TR_KDE_LOC_TOP, false},
        {270, 0, TR_KDE_LOC_BOTTOM, false},
    };
    n = tr_kde_plasma_select_virtual_panels(
        3, 1920, 1080, 3440, 1440, p_phys, 3, base, 2,
        NULL, 0, true, k_rc, out, 8);
    CHECK(n == 0);

    /* Case 4: Fallback without KWin docks uses plasmashellrc [Horizontal1920] */
    n = tr_kde_plasma_select_virtual_panels(
        3, 1920, 1080, 3440, 1440, p_bug, 4, base, 2,
        NULL, 0, false, k_rc, out, 8);
    CHECK(n == 1 && out[0] == 266);
}

static void test_state_round_trip(void) {
    char dir[] = "/tmp/tr-kde-state-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);

    char path[256];
    snprintf(path, sizeof(path), "%s/kde_vdisp_panels.json", dir);
    setenv("TAILREMOTE_KDE_VDISP_STATE_PATH", path, 1);

    char resolved[256];
    CHECK(tr_kde_plasma_state_path(resolved, sizeof(resolved)));
    CHECK(strcmp(resolved, path) == 0);

    tr_kde_panel_state_t loaded;
    CHECK(!tr_kde_plasma_state_load(&loaded));

    /* Multiple panel IDs */
    tr_kde_panel_state_t st;
    memset(&st, 0, sizeof(st));
    snprintf(st.connector, sizeof(st.connector), "Virtual-virtual-xdp-kde-");
    st.panel_ids[0] = 183;
    st.panel_ids[1] = 210;
    st.count = 2;
    CHECK(tr_kde_plasma_state_save(&st));
    CHECK(tr_kde_plasma_state_load(&loaded));
    CHECK(strcmp(loaded.connector, "Virtual-virtual-xdp-kde-") == 0);
    CHECK(loaded.count == 2);
    CHECK(loaded.panel_ids[0] == 183);
    CHECK(loaded.panel_ids[1] == 210);

    /* Empty panel list */
    st.count = 0;
    CHECK(tr_kde_plasma_state_save(&st));
    CHECK(tr_kde_plasma_state_load(&loaded));
    CHECK(strcmp(loaded.connector, "Virtual-virtual-xdp-kde-") == 0);
    CHECK(loaded.count == 0);

    /* Corrupt file */
    int fd = open(path, O_WRONLY | O_TRUNC);
    CHECK(fd >= 0);
    CHECK(write(fd, "{broken", 7) == 7);
    close(fd);
    CHECK(!tr_kde_plasma_state_load(&loaded));

    unsetenv("TAILREMOTE_KDE_VDISP_STATE_PATH");
    (void)unlink(path);
    char lock_path[264];
    snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
    (void)unlink(lock_path);
    (void)rmdir(dir);
}

int main(void) {
    test_safe_connector();
    test_parse_kscreen_json();
    test_parse_panel_output();
    test_parse_vinfo_and_docks();
    test_plasmashellrc_and_select();
    test_state_round_trip();
    printf("test_kde_vdisp_plasma: %d checks passed\n", g_checks);
    return 0;
}
