#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "capture/portal/tr_portal_kde.h"
#include "capture/tr_portal_internal.h"
#include "tr_proc.h"

#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static bool env_contains_ci(const char *name, const char *needle) {
    const char *val = getenv(name);
    if (!val || !val[0] || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = val; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool tr_portal_is_kde_desktop(void) {
    return env_contains_ci("XDG_CURRENT_DESKTOP", "KDE") ||
           env_contains_ci("XDG_SESSION_DESKTOP", "KDE");
}

static void run_kscreen_dpms_on(void) {
    if (!tr_proc_find_in_path("kscreen-doctor")) return;
    const char *argv[] = { "kscreen-doctor", "--dpms", "on", NULL };
    char *out = NULL;
    size_t out_len = 0;
    int exit_code = -1;
    (void)tr_proc_capture(argv, 2000, 16 * 1024, false, &out, &out_len, &exit_code);
    free(out);
}

#ifdef TAILREMOTE_HAS_SDBUS

#define LOGIN_DEST "org.freedesktop.login1"
#define SAVER_DEST "org.freedesktop.ScreenSaver"
#define SAVER_PATH "/ScreenSaver"
#define KDE_PORTAL_DEST "org.freedesktop.impl.portal.desktop.kde"
#define KDE_TIMEOUT_US 1000000ULL

bool tr_portal_session_is_locked(void) {
    sd_bus *system = NULL;
    sd_bus_message *display = NULL;
    char user[64];
    snprintf(user, sizeof(user), "/org/freedesktop/login1/user/_%u", (unsigned)getuid());
    const char *id = NULL, *path = NULL;
    int locked = 0;
    bool result = false;

    if (sd_bus_open_system(&system) < 0 || !system) return false;
    (void)sd_bus_set_method_call_timeout(system, KDE_TIMEOUT_US);
    if (sd_bus_get_property(system, LOGIN_DEST, user, LOGIN_DEST ".User",
                            "Display", NULL, &display, "(so)") >= 0 &&
        sd_bus_message_read(display, "(so)", &id, &path) > 0 &&
        id && id[0] && path && path[0] &&
        sd_bus_get_property_trivial(system, LOGIN_DEST, path, LOGIN_DEST ".Session",
                                    "LockedHint", NULL, 'b', &locked) >= 0) {
        result = (locked != 0);
    }
    sd_bus_message_unref(display);
    sd_bus_unref(system);
    return result;
}

bool tr_portal_wake_kde(sd_bus *bus, const atomic_bool *cancel) {
    if (!bus) return false;
    if (cancel && atomic_load(cancel)) return false;
    if (!tr_portal_is_kde_desktop() &&
        !tr_portal_name_has_owner(bus, KDE_PORTAL_DEST, KDE_TIMEOUT_US)) {
        return false;
    }
    if (tr_portal_session_is_locked()) return false;

    bool woke = false;
    sd_bus_message *call = NULL;
    if (sd_bus_message_new_method_call(bus, &call, SAVER_DEST, SAVER_PATH,
                                       SAVER_DEST, "SimulateUserActivity") >= 0) {
        (void)sd_bus_message_set_auto_start(call, 0);
        if (sd_bus_call(bus, call, KDE_TIMEOUT_US, NULL, NULL) >= 0) {
            woke = true;
        }
        sd_bus_message_unref(call);
    }
    if (cancel && atomic_load(cancel)) return woke;
    if (tr_proc_find_in_path("kscreen-doctor")) {
        run_kscreen_dpms_on();
        woke = true;
    }
    return woke;
}

void tr_portal_wake_kde_dpms(void) {
    if (!tr_portal_is_kde_desktop()) return;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) >= 0 && bus) {
        (void)tr_portal_wake_kde(bus, NULL);
        sd_bus_flush_close_unref(bus);
        return;
    }
    run_kscreen_dpms_on();
}

bool tr_kde_window_pull_available(void) {
    if (!tr_portal_is_kde_desktop()) return false;
    const char *wl = getenv("WAYLAND_DISPLAY");
    if (!wl || !wl[0]) return false;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) return false;
    bool ok = tr_portal_name_has_owner(bus, "org.kde.KWin", KDE_TIMEOUT_US);
    sd_bus_flush_close_unref(bus);
    return ok;
}

static bool write_kwin_script(const char *display_id, const char *mode,
                              char *path_out, size_t path_cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) rt = "/tmp";
    int pn = snprintf(path_out, path_cap, "%s/tailremote-kwin-XXXXXX.js", rt);
    if (pn <= 0 || (size_t)pn >= path_cap) return false;

    int fd = mkstemps(path_out, 3);
    if (fd < 0) return false;

    char safe_id[64];
    size_t w = 0;
    for (const char *p = display_id ? display_id : ""; *p && w + 1 < sizeof(safe_id); ++p) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') safe_id[w++] = (char)c;
    }
    safe_id[w] = '\0';

    const char *norm_mode = "active";
    if (mode && strcasecmp(mode, "all") == 0) norm_mode = "all";
    else if (mode && strcasecmp(mode, "restore") == 0) norm_mode = "restore";

    char script[2048];
    int n = snprintf(script, sizeof(script),
        "(function() {\n"
        "  var screens = workspace.screens || [];\n"
        "  if (screens.length < 2) return;\n"
        "  var targetId = '%s';\n"
        "  var mode = '%s';\n"
        "  var virt = null;\n"
        "  var primary = screens[0];\n"
        "  for (var i = 0; i < screens.length; ++i) {\n"
        "    var s = screens[i];\n"
        "    var n = String(s.name || '');\n"
        "    if ((targetId && n === targetId) || n.indexOf('VIRTUAL') >= 0 || n.indexOf('Virtual') >= 0) {\n"
        "      virt = s;\n"
        "    } else if (!primary || primary === virt) {\n"
        "      primary = s;\n"
        "    }\n"
        "  }\n"
        "  if (!virt) virt = screens[screens.length - 1];\n"
        "  if (!primary || primary === virt) primary = screens[0];\n"
        "  function moveWin(win, dst) {\n"
        "    if (!win || !win.normalWindow || win.specialWindow || win.minimized) return;\n"
        "    if (win.output === dst) return;\n"
        "    workspace.sendClientToScreen(win, dst);\n"
        "  }\n"
        "  if (mode === 'restore') {\n"
        "    var list = workspace.windowList ? workspace.windowList() : [];\n"
        "    for (var j = 0; j < list.length; ++j) {\n"
        "      if (list[j].output === virt) moveWin(list[j], primary);\n"
        "    }\n"
        "  } else if (mode === 'all') {\n"
        "    var all = workspace.windowList ? workspace.windowList() : [];\n"
        "    for (var k = 0; k < all.length; ++k) moveWin(all[k], virt);\n"
        "  } else {\n"
        "    moveWin(workspace.activeWindow, virt);\n"
        "  }\n"
        "})();\n",
        safe_id, norm_mode);
    bool ok = (n > 0 && (size_t)n < sizeof(script) &&
               write(fd, script, (size_t)n) == (ssize_t)n);
    close(fd);
    if (!ok) (void)unlink(path_out);
    return ok;
}

bool tr_kde_pull_windows_to_display(const char *display_id, const char *mode) {
    if (!tr_kde_window_pull_available()) return false;
    char script_path[PATH_MAX];
    if (!write_kwin_script(display_id, mode, script_path, sizeof(script_path))) {
        return false;
    }

    sd_bus *bus = NULL;
    bool ok = false;
    if (sd_bus_open_user(&bus) >= 0 && bus) {
        /* Clear any stale registration left by an earlier crash/timeout. */
        (void)sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                                 "org.kde.kwin.Scripting", "unloadScript",
                                 NULL, NULL, "s", "tailremote_pull");
        sd_bus_message *reply = NULL;
        int script_id = -1;
        int r = sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                                   "org.kde.kwin.Scripting", "loadScript",
                                   NULL, &reply, "ss", script_path, "tailremote_pull");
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
                ok = true;
                usleep(50000);
            }
            (void)sd_bus_call_method(bus, "org.kde.KWin", "/Scripting",
                                     "org.kde.kwin.Scripting", "unloadScript",
                                     NULL, NULL, "s", "tailremote_pull");
        }
        sd_bus_flush_close_unref(bus);
    }
    (void)unlink(script_path);
    return ok;
}

#else

bool tr_portal_session_is_locked(void) { return false; }

void tr_portal_wake_kde_dpms(void) {
    if (tr_portal_is_kde_desktop()) run_kscreen_dpms_on();
}

bool tr_kde_window_pull_available(void) { return false; }

bool tr_kde_pull_windows_to_display(const char *display_id, const char *mode) {
    (void)display_id;
    (void)mode;
    return false;
}

#endif
