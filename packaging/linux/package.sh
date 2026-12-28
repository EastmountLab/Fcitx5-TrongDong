#!/bin/sh
# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu

format=$1
stage=$(realpath "$2")
out=$(realpath -m "$3")
version=$4
addon_dir=$5
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

case "$version" in
    ''|*[!0-9A-Za-z.-]*) echo "invalid package version: $version" >&2; exit 1 ;;
esac
base=${version%%-*}
if [ "$base" != "$version" ]; then
    prerelease=${version#*-}
else
    prerelease=
fi

test -x "$stage/usr/bin/trongdongd"
test -s "$stage/$addon_dir/libtrongdong.so"
test -s "$stage/$addon_dir/qt6/libtrongdong-dictionary.so"
test -s "$stage/usr/share/licenses/fcitx5-trongdong/LICENSE"
mkdir -p "$(dirname "$out")"

case "$format" in
    deb)
        cd "$tmp"
        mkdir -p debian package/DEBIAN
        printf 'Source: fcitx5-trongdong\nSection: utils\nPriority: optional\nMaintainer: EastmountLab <k4zoku@disr.it>\n\nPackage: fcitx5-trongdong\nArchitecture: any\nDescription: Vietnamese input method for Fcitx5\n' > debian/control
        deps=$(dpkg-shlibdeps -O -e"$stage/usr/bin/trongdongd" \
            -e"$stage/$addon_dir/libtrongdong.so" \
            -e"$stage/$addon_dir/qt6/libtrongdong-dictionary.so")
        version=$base${prerelease:+~$prerelease}
        cp -a "$stage/usr" package/
        cat > package/DEBIAN/control <<CONTROL
Package: fcitx5-trongdong
Version: $version-1
Architecture: $(dpkg --print-architecture)
Maintainer: EastmountLab <k4zoku@disr.it>
Section: utils
Priority: optional
Depends: libcap2-bin, fcitx5 (>= 5.1.2), ${deps#shlibs:Depends=}
Description: Vietnamese input method for Fcitx5
 Includes the native Linux eBPF backend.
CONTROL
        cat > package/DEBIAN/postinst <<'POSTINST'
#!/bin/sh
set -eu
if [ "$1" = configure ]; then
    PATH=/usr/sbin:/usr/bin:/sbin:/bin
    setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep /usr/bin/trongdongd
fi
POSTINST
        chmod 0755 package/DEBIAN/postinst
        dpkg-deb --root-owner-group --build package "$out"
        ;;
    rpm)
        release=1
        if [ -n "$prerelease" ]; then
            release=0.$(printf '%s' "$prerelease" | tr '-' '.')
        fi
        {
            cat <<SPEC
%global debug_package %{nil}
%global _build_id_links none
Name: fcitx5-trongdong
Version: $base
Release: $release%{?dist}
Summary: Vietnamese input method for Fcitx5
License: GPL-3.0-or-later AND (MIT OR Apache-2.0)
URL: https://github.com/EastmountLab/Fcitx5-TrongDong
Requires: fcitx5 >= 5.1.2
Requires(post): libcap

%description
Vietnamese input method for Fcitx5, with the native Linux eBPF backend.

%install
mkdir -p %{buildroot}
cp -a "$stage/." %{buildroot}/

%post
PATH=/usr/sbin:/usr/bin:/sbin:/bin
setcap cap_sys_ptrace,cap_bpf,cap_perfmon,cap_net_admin+ep /usr/bin/trongdongd

%files
SPEC
            (cd "$stage" && find usr \( -type f -o -type l \) -printf '/%p\n' | LC_ALL=C sort) |
                sed 's|^/usr/share/licenses/|%license /usr/share/licenses/|'
        } > "$tmp/trongdong.spec"
        rpmbuild -bb --define "_topdir $tmp/rpm" "$tmp/trongdong.spec"
        set -- "$tmp/rpm/RPMS/"*/fcitx5-trongdong-*.rpm
        test "$#" -eq 1
        mv "$1" "$out"
        ;;
    *) echo "unsupported package format: $format" >&2; exit 1 ;;
esac
