Name:           walkman-transfer
Version:        %{?ver}%{!?ver:1.0.0}
Release:        1%{?dist}
Summary:        Lightweight Walkman transfer tool (MTP / USB mass storage)
License:        MIT
Source0:        walkman-transfer-%{version}.tar.gz
BuildRequires:  cmake
BuildRequires:  gcc-c++
BuildRequires:  qt6-qtbase-devel
Requires:       qt6-qtbase-gui
# ライト/ダーク切替アイコンの SVG 表示 (無くても同じ形を描いて表示します)
Recommends:     qt6-qtsvg
Recommends:     gvfs-mtp, gvfs-fuse
# 「変換」ページ (動画から音声を取り出す) はシステムの ffmpeg / ffprobe を使う (RPM Fusion の ffmpeg でも可)
Recommends:     ffmpeg-free
Recommends:     google-noto-sans-cjk-fonts

%description
Copies audio (and video/images on supported models) to a Sony Walkman.
Can also extract the audio track from video files with the system ffmpeg.
C++ / Qt6 Widgets.

%prep
%setup -q

%build
%cmake -DCMAKE_BUILD_TYPE=Release
%cmake_build

%install
%cmake_install

%files
%{_bindir}/walkman-transfer
%{_datadir}/applications/walkman-transfer.desktop
%{_datadir}/icons/hicolor/scalable/apps/walkman-transfer.svg
%{_datadir}/walkman-transfer/icons/sun.svg
%{_datadir}/walkman-transfer/icons/moon.svg
