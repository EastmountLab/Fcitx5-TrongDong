#!/bin/sh
set -eu
symbols=$("$1" --dynamic --defined-only "$2" | awk '$2 ~ /^[TDBR]$/ {print $3}' | sort | tr '\n' ' ')
test "$symbols" = "connect recvmsg "
