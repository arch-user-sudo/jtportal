#!/bin/bash
# Folder-chooser smoke test for jtportal.
# Opens FileChooser.OpenFile with directory=true and a multi-word
# accept_label, checks the request is served, optionally captures a
# screenshot (when grim is available), then closes it.
# Needs a Wayland display plus dbus-run-session and gdbus.
# Usage: tests/folder-chooser-smoke.sh [ARTIFACT_DIR]
# ARTIFACT_DIR keeps the screenshot/logs; without it everything is removed.
set -eu

cd "$(dirname "$0")/.."
command -v dbus-run-session >/dev/null || { echo "SKIP: no dbus-run-session"; exit 0; }
command -v gdbus >/dev/null || { echo "SKIP: no gdbus"; exit 0; }
[ -n "${WAYLAND_DISPLAY:-}" ] || { echo "SKIP: no WAYLAND_DISPLAY"; exit 0; }
make -s jtportal

if [ "${1:-}" ]; then
    tmp=$1
    mkdir -p "$tmp"
    cleanup=0
else
    tmp=$(mktemp -d)
    cleanup=1
fi
trap '[ "$cleanup" -eq 1 ] && rm -rf "$tmp" || true' EXIT

dbus-run-session -- bash -c '
set -eu
cd "$1"
./jtportal >"$2/portal.log" 2>&1 &
pid=$!
trap "kill $pid 2>/dev/null || true" EXIT
sleep 2

handle=/org/freedesktop/portal/desktop/request/jt/foldersmoke
gdbus call --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path /org/freedesktop/portal/desktop \
    --method org.freedesktop.impl.portal.FileChooser.OpenFile \
    "$handle" test.app window "Pick a folder" \
    "@a{sv} {\"directory\": <true>, \"accept_label\": <\"Select Folder\">}" \
    >"$2/open.out" 2>"$2/open.err" &
openpid=$!
sleep 2

gdbus introspect --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path "$handle" >/dev/null

if command -v grim >/dev/null 2>&1; then
    grim "$2/shot.png" || true
fi

gdbus call --session --dest org.freedesktop.impl.portal.desktop.jt \
    --object-path "$handle" \
    --method org.freedesktop.impl.portal.Request.Close >/dev/null
wait "$openpid"
grep -q "uint32 1" "$2/open.out" || {
    echo "FAIL: closed folder request did not return response 1"
    cat "$2/open.out"
    exit 1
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
    echo "FAIL: backend did not exit after the folder request"
    kill "$pid" 2>/dev/null || true
    exit 1
fi
wait "$pid"
' bash "$PWD" "$tmp"

[ "$cleanup" -eq 1 ] && echo "folder chooser smoke test: PASS" ||
    echo "folder chooser smoke test: PASS (artifacts in $tmp)"
