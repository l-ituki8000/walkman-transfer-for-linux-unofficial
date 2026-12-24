Name:           walkman-transfer
Version:        %{?ver}%{!?ver:0.7.0}
Release:        1%{?dist}
Summary:        Lightweight Walkman transfer tool (MTP / USB mass storage)
License:        MIT
BuildArch:      noarch
Source0:        walkman-transfer-%{version}.tar.gz
Requires:       python3, python3-gobject, gtk4
Recommends:     libadwaita, gvfs-mtp, gvfs-fuse
# 「変換」ページ (動画から音声を取り出す) はシステムの ffmpeg / ffprobe を使う (RPM Fusion の ffmpeg でも可)
Recommends:     ffmpeg-free
Suggests:       python3-tkinter

%description
Copies audio (and video/images on supported models) to a Sony Walkman.
Can also extract the audio track from video files with the system ffmpeg.

%prep
%setup -q

%install
install -Dm755 walkman_transfer.py %{buildroot}%{_prefix}/lib/walkman-transfer/walkman_transfer.py
install -Dm644 gtk_ui.py %{buildroot}%{_prefix}/lib/walkman-transfer/gtk_ui.py
install -Dm644 icons/sun.svg %{buildroot}%{_prefix}/lib/walkman-transfer/icons/sun.svg
install -Dm644 icons/moon.svg %{buildroot}%{_prefix}/lib/walkman-transfer/icons/moon.svg
install -Dm755 AppRun %{buildroot}%{_prefix}/lib/walkman-transfer/AppRun
install -d %{buildroot}%{_bindir}
printf '#!/bin/sh\nexec %{_prefix}/lib/walkman-transfer/AppRun "$@"\n' > %{buildroot}%{_bindir}/walkman-transfer
chmod 755 %{buildroot}%{_bindir}/walkman-transfer
install -Dm644 walkman-transfer.desktop %{buildroot}%{_datadir}/applications/walkman-transfer.desktop
install -Dm644 walkman-transfer.svg %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/walkman-transfer.svg

%files
%{_prefix}/lib/walkman-transfer/
%{_bindir}/walkman-transfer
%{_datadir}/applications/walkman-transfer.desktop
%{_datadir}/icons/hicolor/scalable/apps/walkman-transfer.svg
