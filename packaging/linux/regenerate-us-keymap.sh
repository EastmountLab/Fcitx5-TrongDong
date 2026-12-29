#!/bin/sh
set -eu

cli=${1:?pass the path to the built td-keymap executable}
output=${2:-data/xkb/trongdong}
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
export XDG_CONFIG_HOME="$temp" HOME="$temp"
"$cli" install us --name trongdong_us --report "$temp/routes.tsv"

mkdir -p "$output/rules"
for component in keycodes types compat symbols; do
    mkdir -p "$output/$component"
    cp "$temp/xkb/$component/trongdong_us" "$output/$component/"
done
sed -n '1,2p' "$temp/xkb/rules/evdev" > "$output/rules/evdev.pre"
tail -n 2 "$temp/xkb/rules/evdev" > "$output/rules/evdev.post"
cp "$temp/xkb/rules/evdev.xml" "$output/rules/"
cp "$temp/routes.tsv" "$output/"
