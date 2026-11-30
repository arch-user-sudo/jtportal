#!/bin/bash
# Small D-Bus smoke test for jtportal.
# Needs a Wayland display (the backend draws its own chooser) plus
# dbus-run-session and gdbus. Nothing is installed and no config is touched.
set -eu

cd "$(dirname "$0")/.."
command -v dbus-run-session >/dev/null || { echo "SKIP: no dbus-run-session"; exit 0; }
command -v gdbus >/dev/null || { echo "SKIP: no gdbus"; exit 0; }
[ -n "${WAYLAND_DISPLAY:-}" ] || { echo "SKIP: no WAYLAND_DISPLAY"; exit 0; }
make -s jtportal jtportalctl

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

dbus-run-session -- bash -c '
set -eu
cd "$1"
./jtportal >"$2/portal.log" 2>&1 &
pid=$!
trap "kill $pid 2>/dev/null || true" EXIT
sleep 2

name=$(gdbus call --session --dest org.freedesktop.DBus \
    --object-path /org/freedesktop/DBus --method org.freedesktop.DBus.ListNames)
case "$name" in
    *org.freedesktop.impl.portal.desktop.jt*) ;;
    *) echo "FAIL: backend name not owned"; exit 1;;
esac

settings=$(gdbus call --session \
    --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path /org/freedesktop/portal/desktop \
    --method org.freedesktop.impl.portal.Settings.Read \
    org.freedesktop.appearance color-scheme)
case "$settings" in
    "(<uint32 0>,)") ;;
    *) echo "FAIL: unexpected Settings.Read: $settings"; exit 1;;
esac

handle=/org/freedesktop/portal/desktop/request/jt/smoke
gdbus call --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path /org/freedesktop/portal/desktop \
    --method org.freedesktop.impl.portal.FileChooser.OpenFile \
    "$handle" test.app window "Pick a file" "@a{sv} {}" \
    >"$2/open.out" 2>"$2/open.err" &
openpid=$!
sleep 1
gdbus introspect --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path "$handle" >/dev/null

# Exercise the parsed FileChooser options too: current_file, filters,
# current_filter and choices must not break request creation. Queue this
# before closing the first dialog so both requests are served by one process.
opts="@a{sv} {
  \"current_name\": <\"report.txt\">,
  \"current_file\": <@ay b\"/tmp/report.txt\">,
  \"filters\": <@a(sa(us)) [(\"Text\", @a(us) [(uint32 0, \"*.txt\")])]>,
  \"current_filter\": <@(sa(us)) (\"Text\", @a(us) [(uint32 0, \"*.txt\")])>,
  \"choices\": <@a(ssa(ss)s) [
    (\"encoding\", \"Encoding\", @a(ss) [(\"utf8\", \"Unicode\")], \"utf8\"),
    (\"reencode\", \"Reencode\", @a(ss) [], \"false\")
  ]>
}"
opthandle=/org/freedesktop/portal/desktop/request/jt/options
gdbus call --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path /org/freedesktop/portal/desktop \
    --method org.freedesktop.impl.portal.FileChooser.SaveFile \
    "$opthandle" test.app window "Save report" "$opts" \
    >"$2/save.out" 2>"$2/save.err" &
savepid=$!
sleep 1
gdbus introspect --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path "$opthandle" >/dev/null

sock="${XDG_RUNTIME_DIR:-/tmp}/xdg-desktop-portal-jt-ctl.sock"
[ -S "$sock" ] || { echo "FAIL: portal ctl socket missing"; exit 1; }

gdbus call --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path "$handle" --method org.freedesktop.impl.portal.Request.Close \
    >/dev/null
wait "$openpid"
grep -q "uint32 1" "$2/open.out" || {
    echo "FAIL: cancelled request did not return response 1"; cat "$2/open.out"; exit 1;
}

gdbus call --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path "$opthandle" --method org.freedesktop.impl.portal.Request.Close \
    >/dev/null
wait "$savepid"
grep -q "uint32 1" "$2/save.out" || {
    echo "FAIL: options request did not return response 1"; cat "$2/save.out"; exit 1;
}

# A portal-only backend must leave once no requests remain.
exited=0
for _ in $(seq 1 50); do
    state=$(ps -o stat= -p "$pid" 2>/dev/null || true)
    if [ -z "$state" ]; then exited=1; break; fi
    case "$state" in
        Z*) exited=1; break ;;
    esac
    sleep 0.1
done
if [ "$exited" -eq 0 ]; then
    echo "FAIL: backend did not exit after the last request"
    kill "$pid" 2>/dev/null || true
    exit 1
fi
wait "$pid"
echo "portal smoke test: PASS"
' bash "$PWD" "$tmp"
