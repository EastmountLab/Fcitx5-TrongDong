%{!?td_version:%global td_version 0.1.0}
%{!?td_release:%global td_release 0.dev}

# The observer is already compiled with its BTF and line info.
%global debug_package %{nil}
%global _build_id_links none
%global __brp_strip %{nil}
%global __brp_strip_comment_note %{nil}

Name:           fcitx5-trongdong
Version:        %{td_version}
Release:        %{td_release}%{?dist}
Summary:        Vietnamese input method for Fcitx5
License:        GPL-3.0-or-later
URL:            https://github.com/EastmountLab/Fcitx5-TrongDong
Source0:        %{name}.tar.gz
ExclusiveArch:  x86_64 aarch64 riscv64

BuildRequires:  binutils
BuildRequires:  clang
BuildRequires:  cmake
BuildRequires:  fcitx5
BuildRequires:  fcitx5-devel >= 5.1.2
BuildRequires:  fcitx5-qt-devel
BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  git
BuildRequires:  kernel-headers
BuildRequires:  libbpf-devel
BuildRequires:  libxcb-devel
BuildRequires:  libxkbcommon-devel
BuildRequires:  meson >= 1.3
BuildRequires:  ninja-build
BuildRequires:  pkgconf-pkg-config
BuildRequires:  qt6-qtbase-devel
BuildRequires:  utf8proc-devel
BuildRequires:  wayland-devel
Requires:       fcitx5 >= 5.1.2
Requires(post): libcap

%description
Trống Đồng provides Vietnamese input with configurable typing presets,
a Qt dictionary editor and the native Linux eBPF backend.

%prep
%autosetup -n %{name}

%build
%meson -Dfcitx_addon_dir=%{_libdir}/fcitx5 \
    -Dfcitx5=enabled -Ddictionary_gui=enabled -Debpf=enabled
%meson_build

%install
%meson_install
%{__strip} --strip-unneeded \
    %{buildroot}%{_bindir}/trongdongd \
    %{buildroot}%{_libdir}/fcitx5/libtrongdong.so \
    %{buildroot}%{_libdir}/fcitx5/qt6/libtrongdong-dictionary.so

%check
%meson_test

%post
%{_sbindir}/setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep %{_bindir}/trongdongd

%files
%{_bindir}/trongdongd
%{_bindir}/td-keymap
%{_bindir}/td-uinputd
%{_includedir}/trongdong/input_layout.hpp
%{_datadir}/xkeyboard-config.d/trongdong/
%{_libdir}/fcitx5/libtrongdong.so
%{_libdir}/fcitx5/qt6/libtrongdong-dictionary.so
%{_libdir}/trongdong/
%{_datadir}/fcitx5/addon/trongdong.conf
%{_datadir}/fcitx5/inputmethod/trongdong.conf
%{_datadir}/icons/*/*/*/fcitx-trongdong*.svg
%{_datadir}/icons/*/*/*/org.fcitx.Fcitx5.fcitx-trongdong*.svg
%dir %{_datadir}/trongdong
%license %{_datadir}/trongdong/licenses/
%license %{_datadir}/trongdong/CC0-1.0.txt
%{_datadir}/trongdong/vi-common.txt

%changelog
* Mon Dec 28 2026 EastmountLab <k4zoku@disr.it> - 0.1.0-0.dev
- Package Trống Đồng and its Linux eBPF backend.
