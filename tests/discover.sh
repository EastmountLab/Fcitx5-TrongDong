#!/bin/sh
set -eu
dir=$(mktemp -d "${TMPDIR:-/tmp}/td-discover.XXXXXXXX")
trap 'rm -rf -- "$dir"' EXIT HUP INT TERM
mkdir -p "$dir/fcitx5/addon" "$dir/fcitx5/inputmethod" "$dir/modules"
ln -s "$2" "$dir/modules/libtrongdong.so"
cp "$3" "$dir/fcitx5/addon/trongdong.conf"
cp "$4" "$dir/fcitx5/inputmethod/trongdong.conf"
export FCITX_ADDON_DIRS="$dir/modules" FCITX_DATA_DIRS="$dir/fcitx5"
"$(dirname "$0")/run-smoke.sh" "$1" --discover
