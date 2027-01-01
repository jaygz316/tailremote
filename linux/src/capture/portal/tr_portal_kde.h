#pragma once

#include <stdatomic.h>
#include <stdbool.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include <systemd/sd-bus.h>
bool tr_portal_wake_kde(sd_bus *bus, const atomic_bool *cancel);
#endif

/* True when XDG_CURRENT_DESKTOP or XDG_SESSION_DESKTOP indicates KDE Plasma. */
bool tr_portal_is_kde_desktop(void);

/* True when logind reports LockedHint=true for the current user's display session. */
bool tr_portal_session_is_locked(void);

/* Standalone KDE DPMS wake helper for tr_capture_wake_dpms(). */
void tr_portal_wake_kde_dpms(void);

/* True on KDE Wayland when org.kde.KWin /Scripting is reachable on the user bus. */
bool tr_kde_window_pull_available(void);

/* Pull active/all windows to display_id, or restore windows to the primary screen. */
bool tr_kde_pull_windows_to_display(const char *display_id, const char *mode);
