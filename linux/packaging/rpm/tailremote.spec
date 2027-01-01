%global debug_package %{nil}
%global _build_id_links none
%define __strip /bin/true
%{!?_userunitdir:%global _userunitdir /usr/lib/systemd/user}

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
Recommends:     mesa-libgbm
Recommends:     libglvnd-egl
Recommends:     (libglvnd-opengl or libglvnd-glx)
Recommends:     pam-libs
%ifarch x86_64
Recommends:     (intel-media-driver or libva-intel-media-driver)
Suggests:       mesa-va-drivers-freeworld
Suggests:       mesa-va-drivers
%endif

Suggests:       tailscale
Suggests:       libnotify
Suggests:       libkscreen
Suggests:       xorg-x11-drv-nvidia-cuda-libs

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
if [ -x /usr/bin/firewall-cmd ]; then
    firewall-cmd --reload --quiet || :
fi
if [ -x /usr/lib/systemd/systemd-update-helper ]; then
    /usr/lib/systemd/systemd-update-helper install-user-units tailremote-host.service || :
fi
if [ "$1" -eq 1 ]; then
    printf '==> Enable the user service with: systemctl --user enable --now tailremote-host.service\n'
elif [ "$1" -ge 2 ]; then
    printf '==> Reload and restart the user service with: systemctl --user daemon-reload && systemctl --user restart tailremote-host.service\n'
fi

%preun
if [ "$1" -eq 0 ] && [ -x /usr/lib/systemd/systemd-update-helper ]; then
    /usr/lib/systemd/systemd-update-helper remove-user-units tailremote-host.service || :
fi

%postun
if [ -x /usr/bin/firewall-cmd ]; then
    firewall-cmd --reload --quiet || :
fi
if [ "$1" -ge 1 ] && [ -x /usr/lib/systemd/systemd-update-helper ]; then
    /usr/lib/systemd/systemd-update-helper mark-restart-user-units tailremote-host.service || :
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
