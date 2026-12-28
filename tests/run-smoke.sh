#!/bin/sh
# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
# Fcitx config from this headless test must not leak into the real user profile.
set -eu
dir=$(mktemp -d "${TMPDIR:-/tmp}/td-smoke.XXXXXXXX")
trap 'rm -rf -- "$dir"' EXIT HUP INT TERM
export XDG_CONFIG_HOME="$dir/config" XDG_DATA_HOME="$dir/data" XDG_CACHE_HOME="$dir/cache"
export XDG_RUNTIME_DIR="$dir/runtime"
# Never launch the real daemon from this test.
export TRONGDONG_EBPF_DAEMON_PATH="$dir/no-daemon"
export TRONGDONG_EBPF_SOCKET_NAME="trongdong-ebpf-test-$$"
export TRONGDONG_EBPF_KEYMAP_CACHE="$dir/ebpf-keymap"
mkdir -m 700 -p "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME"
mkdir -p "$XDG_DATA_HOME/trongdong" "$XDG_DATA_HOME/icons/hicolor/scalable/status"
for icon in my-trongdong my-second-icon; do
    printf '%s\n' '<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"/>' \
        > "$XDG_DATA_HOME/icons/hicolor/scalable/status/$icon.svg"
done
printf '%s\n' 'đắk' > "$XDG_DATA_HOME/trongdong/vi-common.txt"
if [ "${3:-}" = "--check-logging" ]; then
    log="$dir/trongdong.log"
    if ! "$@" >"$log" 2>&1; then
        cat "$log" >&2
        exit 1
    fi
    grep -Eq '\[trongdong\] config: (settings rejected: Invalid custom rule|Android editor settings rejected:)' "$log"
    grep -Fq 'addon activate' "$log"
    if grep -Eq 'BAD_RULE_PAYLOAD|PRIVATE_SURROUNDING_PAYLOAD|PRIVATE_PASSWORD_PREEDIT|PRIVATE_SURROUNDING_TEXT|key=' "$log"; then
        echo 'Sensitive data in diagnostic log' >&2
        exit 1
    fi
else
    "$@"
fi
