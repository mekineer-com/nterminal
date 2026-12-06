# Invoked by check-compose-cleanup.py in a disposable HOME and X session.
set -eu
test "$PWD" = "$HOME" && test "$PWD" = "${XDG_CONFIG_HOME:?}" || exit 1
ini=qterminal.org/qterminal.ini
test ! -e "$ini"
printf '● A sentence long enough to wrap at the terminal edge\n  continues.' > input
printf '● A sentence long enough to wrap at the terminal edge continues.' > joined

"$1" -e sleep 30 > app.log 2>&1 &
app=$!
trap 'kill "$app" 2>/dev/null || :; wait "$app" 2>/dev/null || :' EXIT
window=$(timeout 8 xdotool search --sync --onlyvisible --pid "$app" | head -1)
test -n "$window" || { cat app.log >&2; exit 1; }
xdotool windowfocus --sync "$window" key ctrl+shift+Down
for expected in input joined; do
    if [ "$expected" = joined ]; then
        # Keep the inode created on first run: test reload without a restart.
        awk '{ print } /^\[General\]$/ { print "CleanIncomingText=true" }' "$ini" > updated
        cat updated > "$ini"
    fi
    { printf '>'; cat "$expected"; } > wanted
    for attempt in 1 2 3 4 5; do
        xclip -selection clipboard -i input
        xdotool key ctrl+a
        # A prefix distinguishes an actual editor copy from a stale clipboard.
        xdotool type '>'
        xdotool key ctrl+v ctrl+a ctrl+c
        xclip -selection clipboard -o > actual
        cmp -s wanted actual && break
        sleep .1
    done
    cmp wanted actual
done
