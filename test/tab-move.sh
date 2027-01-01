#!/bin/sh
# Run with sh test/tab-move.sh [binary]. Only the private Xvfb sees keystrokes.
set -eu
binary=$(realpath "${1:-$(dirname "$0")/../build/qterminal}")
tmp=$(mktemp -d /tmp/nterminal-tab-move.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
cat > "$tmp/record" <<'SH'
#!/bin/sh
stty raw -echo
for tab in a b c; do
    if ! test -e "$HOME/$tab"; then
        exec cat > "$HOME/$tab"
    fi
done
SH
chmod +x "$tmp/record"
cd "$tmp"
env -i HOME="$tmp" PATH="$PATH" SHELL="$tmp/record" XDG_RUNTIME_DIR="$tmp" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=$tmp/no-bus" QT_QPA_PLATFORM=xcb NTERMINAL_COMPOSE=1 \
    xvfb-run -a sh -eu -s "$binary" <<'SH'
"$1" >app.log 2>&1 &
app=$!
trap 'kill "$app" 2>/dev/null || :; wait "$app" 2>/dev/null || :' EXIT
wait_for() {
    for i in $(seq 1 50); do
        if test -f "$1" && test "$(cat "$1")" = "$2"; then return; fi
        sleep .1
    done
    cat app.log >&2
    echo "FAIL: tab $1 expected '$2', got '$(cat "$1")'" >&2
    exit 1
}
wait_for a ''
window=$(xdotool search --onlyvisible --pid "$app" | head -1)
xdotool windowfocus "$window" key ctrl+shift+t
wait_for b ''
xdotool key ctrl+shift+t
wait_for c ''

# ABC -> ACB. C keeps terminal focus, and its left neighbor must now be A.
xdotool key x ctrl+shift+Prior y ctrl+Prior z
wait_for c xy
wait_for a z

# ACB -> ABC. Edit the draft after moving, transfer to C, then wrap to A.
xdotool key ctrl+Next ctrl+shift+Down d shift+alt+Right Home e ctrl+a ctrl+shift+Up
wait_for c xyed
xdotool key ctrl+Next f
wait_for a zf
wait_for b ''
echo 'PASS: keyboard tab moves preserve order and terminal and draft focus'
SH
