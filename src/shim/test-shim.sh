#!/bin/sh
# SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
#
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
symbols=$("$1" --dynamic --defined-only "$2" | awk '$2 ~ /^[TDBR]$/ {print $3}' | sort | tr '\n' ' ')
test "$symbols" = "connect recvmsg "
