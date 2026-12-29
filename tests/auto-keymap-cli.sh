set -eu
cli=$1
case "$cli" in
    /*) ;;
    *) cli="$PWD/$cli" ;;
esac
fixture=$2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$fixture" --stock de neo > "$tmp/host.xkb"
"$fixture" --dump de neo "$tmp/expected" > "$tmp/expected.routes"
"$cli" transform "$tmp/host.xkb" -o "$tmp/actual.xkb" --report "$tmp/actual.tsv"
cmp "$tmp/expected.xkb" "$tmp/actual.xkb"
"$cli" transform - < "$tmp/host.xkb" > "$tmp/stdout.xkb"
cmp "$tmp/actual.xkb" "$tmp/stdout.xkb"
head -n 1 "$tmp/actual.tsv" | grep -q "$(printf '^codepoint\tevdev\txkb_mods$')"
tail -n +2 "$tmp/actual.tsv" | tr '\t' ' ' > "$tmp/actual.routes"
LC_ALL=C sort -n -k1,1 "$tmp/expected.routes" > "$tmp/sorted.routes"
cmp "$tmp/sorted.routes" "$tmp/actual.routes"
if printf '%s\n' 'not xkb' | "$cli" transform - -o "$tmp/invalid.xkb" 2>/dev/null; then
    exit 1
fi
test ! -e "$tmp/invalid.xkb"

"$cli" transform 'de(neo)' -o "$tmp/named.xkb" --report "$tmp/named.tsv"
cmp "$tmp/actual.xkb" "$tmp/named.xkb"
cmp "$tmp/actual.tsv" "$tmp/named.tsv"
"$fixture" --stock us '' > "$tmp/us.xkb"
"$cli" transform "$tmp/us.xkb" > "$tmp/us-file.xkb"
"$cli" transform us > "$tmp/us-named.xkb"
cmp "$tmp/us-file.xkb" "$tmp/us-named.xkb"
(
    cd "$tmp"
    cp host.xkb us
    "$cli" transform us > existing-file.xkb
    cmp actual.xkb existing-file.xkb
)
if "$cli" transform 'trongdong-nonexistent-layout' -o "$tmp/unknown.xkb" 2>"$tmp/unknown.err"; then
    exit 1
fi
grep -q 'cannot compile XKB layout' "$tmp/unknown.err"
test ! -e "$tmp/unknown.xkb"
mkdir -p "$tmp/local/xkb/rules" "$tmp/home"
printf '// keep this rule comment\n! include %%S/evdev\n' > "$tmp/local/xkb/rules/evdev"
cat > "$tmp/local/xkb/rules/evdev.xml" <<'XML'
<?xml version="1.0" encoding="UTF-8"?>
<xkbConfigRegistry version="1.1">
  <layoutList>
    <layout><configItem><name>my-existing-layout</name><description>Keep me</description></configItem></layout>
  </layoutList>
</xkbConfigRegistry>
XML
export XDG_CONFIG_HOME="$tmp/local" HOME="$tmp/home"
"$cli" install 'de(neo)' --name trongdong_neo --report "$tmp/installed.tsv"
cmp "$tmp/actual.tsv" "$tmp/installed.tsv"
"$cli" install "$tmp/us.xkb" --name trongdong_us
for component in symbols keycodes types compat; do
    test -f "$tmp/local/xkb/$component/trongdong_neo"
    test -f "$tmp/local/xkb/$component/trongdong_us"
done
grep -q '// keep this rule comment' "$tmp/local/xkb/rules/evdev"
grep -q '<name>my-existing-layout</name>' "$tmp/local/xkb/rules/evdev.xml"
grep -Eq '<name>trongdong_neo</name>.*<iso639Id>vie</iso639Id>.*<iso639Id>(ger|deu)</iso639Id>' "$tmp/local/xkb/rules/evdev.xml"
grep -Eq '<name>trongdong_us</name>.*<iso639Id>vie</iso639Id>.*<iso639Id>eng</iso639Id>' "$tmp/local/xkb/rules/evdev.xml"
"$cli" install "$tmp/us.xkb" --name trongdong_explicit --source-layout us
grep -Eq '<name>trongdong_explicit</name>.*<iso639Id>vie</iso639Id>.*<iso639Id>eng</iso639Id>' "$tmp/local/xkb/rules/evdev.xml"
cp "$tmp/local/xkb/rules/evdev" "$tmp/rules.before"
if "$cli" install us --name trongdong_neo 2>/dev/null; then
    exit 1
fi
if "$cli" install us --name ../escape 2>/dev/null; then
    exit 1
fi
cmp "$tmp/rules.before" "$tmp/local/xkb/rules/evdev"
