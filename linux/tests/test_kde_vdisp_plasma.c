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
    test_state_round_trip();
    printf("test_kde_vdisp_plasma: %d checks passed\n", g_checks);
    return 0;
}
