%global debug_package %{nil}
%global _build_id_links none
%define __strip /bin/true

Name:           tailremote
Version:        %{tr_version}
Release:        %{tr_release}%{?dist}
Summary:        Native Wayland remote desktop host over Tailscale
License:        AGPL-3.0-only
URL:            https://tailremote.com

Requires:       curl
Requires:       libcurl
Requires:       libwayland-cursor
Requires:       libxkbcommon
Requires:       cairo
Requires:       pango

Recommends:     libva
Recommends:     xdg-desktop-portal
Recommends:     wl-clipboard
Recommends:     (x264-libs or openh264)
%ifarch x86_64
Recommends:     intel-media-driver
Suggests:       mesa-va-drivers-freeworld
Suggests:       mesa-va-drivers
%endif

Suggests:       tailscale
Suggests:       libnotify

%description
Pure-C11 remote desktop host for Wayland (GNOME, KDE, Hyprland, Sway, Omarchy)
with hardware-accelerated video encoding and WebRTC streaming.

%install
rm -rf %{buildroot}
mkdir -p %{buildroot}
cp -a %{tr_stage_dir}/. %{buildroot}/
install -Dm644 %{tr_license_dir}/LICENSE %{buildroot}%{_defaultlicensedir}/%{name}/LICENSE
if [ -f %{tr_license_dir}/THIRD_PARTY_LICENSES.md ]; then
    install -Dm644 %{tr_license_dir}/THIRD_PARTY_LICENSES.md %{buildroot}%{_defaultlicensedir}/%{name}/THIRD_PARTY_LICENSES.md
fi

%post
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || :
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || :
fi
if [ "$1" -eq 1 ]; then
    printf '==> Enable the user service with: systemctl --user enable --now tailremote-host.service\n'
elif [ "$1" -ge 2 ]; then
    printf '==> Reload and restart the user service with: systemctl --user daemon-reload && systemctl --user restart tailremote-host.service\n'
fi

%postun
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || :
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || :
fi

%files
%license %{_defaultlicensedir}/%{name}/LICENSE
%if %{defined tr_has_third_party_licenses}
%license %{_defaultlicensedir}/%{name}/THIRD_PARTY_LICENSES.md
%endif
%{_bindir}/tailremote
%{_userunitdir}/tailremote-host.service
%{_prefix}/lib/firewalld/services/tailremote.xml
%{_datadir}/tailremote/
%{_datadir}/applications/tailremote.desktop
%{_datadir}/icons/hicolor/scalable/apps/tailremote.svg
