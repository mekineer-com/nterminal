#!/bin/sh
# Isolated PTYs; needs Xvfb, xdotool, xclip, Python 3 and util-linux unshare.
set -eu
binary=$(realpath "${1:-$(dirname "$0")/../build/qterminal}")
tmp=$(mktemp -d /tmp/nterminal-compose.XXXXXX)
app=''
xvfb=''
stop_app() {
    if test -n "$app"; then
        kill "$app" 2>/dev/null || :
        wait "$app" 2>/dev/null || :
        app=''
    fi
}
cleanup() {
    stop_app
    test -z "$xvfb" || kill "$xvfb" 2>/dev/null || :
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
cat > "$tmp/record.py" <<'PY'
import base64, os, sys, time, tty
from pathlib import Path
root = Path(sys.argv[1])
tty.setraw(0)
if 'wrapper' in sys.argv[3:]:
    assert os.tcgetpgrp(0) == os.getppid(), 'shell wrapper must own the foreground process group'
if sys.argv[2] == 'on':
    os.write(1, b'\x1b[?2004h')
if 'mouse' in sys.argv[3:]:
    os.write(1, b'\x1b[?1049h\x1b[?1002h\x1b[?1006h')
if 'rows' in sys.argv[3:]:
    os.write(1, (b'alpha beta gamma ' * 3 + b'\r\n') * 40)
if 'x11' in sys.argv[3:]:
    import subprocess
    owner = root / 'bin/codex'
    clip = subprocess.Popen([owner, '-quiet', '-selection', 'clipboard'], stdin=subprocess.PIPE,
                            stderr=subprocess.DEVNULL)
    owner.unlink()  # Simulate an upgrade after the client starts but before it copies.
selected = False
with (root / 'received').open('ab', buffering=0) as log:
    (root / 'ready').write_text('ready')
    while chunk := os.read(0, 65536):
        if 'exit-early' in sys.argv[3:]:
            time.sleep(.06)
            break
        log.write(chunk)
        if 'x11' in sys.argv[3:] and b'\x1b[2;5~' in chunk:
            clip.stdin.write(b'old binary')
            clip.stdin.close()
        copy_key = b'\x1b[2;5~' if sys.argv[0].endswith('/codex') else b'\x1b[99;6u'
        auto = 'autocopy' in sys.argv[3:] and chunk.endswith(b'm')
        selected |= auto
        if auto or (copy_key in chunk and ('blue' in sys.argv[3:] or selected or (root / 'blue').exists())):
            while (root / 'delay').exists():
                time.sleep(.01)
            payload = base64.b64encode((root / 'quote').read_bytes())
            os.write(1, b'\x1b]52;c;' + payload[:100])
            time.sleep(.02)
            os.write(1, payload[100:] + b'\x07')
PY
ln -s "$tmp/record.py" "$tmp/codex"
ln -s "$(command -v python3)" "$tmp/claude.exe"
# Stay alive like the account launcher, which records the exit status after Codex exits.
printf '%s\n' 'python3 "$1/record.py" "$@"' 'exit $?' > "$tmp/codex-multi-auth-codex"
ln -s "$tmp/codex-multi-auth-codex" "$tmp/plain-wrapper"
# Neither the script directory nor later literal arguments identify the CLI.
mkdir "$tmp/apps-codex" "$tmp/home" "$tmp/runtime"
chmod 700 "$tmp/runtime"
ln -s "$tmp/record.py" "$tmp/apps-codex/record.py"
Xvfb -displayfd 3 -screen 0 1024x768x24 -nolisten tcp 3> "$tmp/display" > "$tmp/xvfb.log" 2>&1 &
xvfb=$!
wait_file() {
    for attempt in $(seq 1 50); do
        test ! -s "$1" || return 0
        sleep 0.1
    done
    cat "$tmp"/*.log >&2
    echo "Timed out waiting for $1" >&2
    exit 1
}
wait_file "$tmp/display"
export DISPLAY=":$(cat "$tmp/display")" HOME="$tmp/home" XDG_CONFIG_HOME="$tmp/config" XDG_RUNTIME_DIR="$tmp/runtime"
export DBUS_SESSION_BUS_ADDRESS="unix:path=$tmp/no-bus" QT_QPA_PLATFORM=xcb
unset SESSION_MANAGER
start() {
    stop_app
    rm -f "$tmp/ready" "$tmp/received"
    "$binary" -e "$@" > "$tmp/app.log" 2>&1 &
    app=$!
    wait_file "$tmp/ready"
    sleep 0.5
    window=$(xdotool search --onlyvisible --pid "$app" | head -1)
    xdotool windowfocus "$window"
}
paste_file() {
    xclip -selection clipboard -i "$1" 2>"$tmp/xclip.log"
    xdotool key ctrl+v
}
# Compare the whole PTY stream, including every clear key and any stray Enter.
check() {
    sleep 0.2
    python3 - "$tmp" "$1" <<'PY'
from pathlib import Path
import sys
root, case = Path(sys.argv[1]), sys.argv[2]
clear = b'\x0b\x15' * 8
def paste(text):
    return b'\x1b[200~' + text + b'\x1b[201~'
if case == 'long Codex submit':
    want = clear + paste((root / 'payload').read_bytes()) + b'\r'
elif case == 'multiline Claude submit':
    want = clear + b'first\\\x1b[106;5umiddle\x1b[106;5ulast\r'
elif case == 'compose disabled':
    want = b'raw'
elif case in ('drag', 'edge-drag', 'transfer', 'scroll-transfer', 'scroll-reselect'):
    got = (root / 'received').read_bytes()
    reports, sep, tail = got.partition(b'\x1b[99;6u')
    assert reports.startswith(b'\x1b[<0;'), reports
    if case.startswith('scroll-'):
        assert b'\x1b[<64;' in reports, reports
    if case == 'scroll-reselect':
        assert reports.count(b'\x1b[<0;') == 4, reports  # Two press/release pairs
    if case != 'scroll-transfer':
        assert reports.endswith(b'm'), reports
    assert sep and tail == paste((root / 'quote').read_bytes()), repr(tail)
    print('PASS', case)
    sys.exit()
elif case == 'no reply':
    got = (root / 'received').read_bytes()
    assert got.endswith(b'\x1b[99;6u'), repr(got)
    print('PASS', case)
    sys.exit()
elif case == 'empty transfer':
    want = b'\x1b[99;6u' + paste(b'draft')
elif case == 'Codex editing keys':
    want = b'\x1b[18~\x1b[18;2~\x19' + paste(b'hellohello')
elif case == 'Claude editing keys':
    want = b'\x1f\x19\x1b'
elif case == 'terminal keys':
    want = b'\x1a\x18\x03'
elif case == 'other raw program':
    want = b'\x18\x1a'
elif case == 'one transfer':
    want = paste(b'once')
elif case == 'upgraded Codex':
    want = b'\x1b[2;5~' + paste(b'old binary')
elif case == 'image paste':
    want = b'\x16\x16'
elif case in ('Ctrl-drag', 'fullscreen drag'):
    copied = (root / 'primary').read_bytes()
    assert b'alpha beta' in copied and b'\n' not in copied, repr(copied)
    want = paste(copied)
elif case == 'blank selection':
    copied = (root / 'primary').read_bytes()
    assert b'\n' in copied and not copied.strip(), repr(copied)
    want = b'raw' + paste(b'keep')
else:
    cli, mode = case.split()
    supported = cli in ('Claude', 'Sandbox') or mode == 'on'
    transfer = paste if supported else lambda s: s
    want = b'x'
    want += transfer(b'one\ntwo\n') + transfer(b'one\n') if supported else b'one'
    want += clear + (paste(b'one') if cli in ('Codex', 'Wrapper') else b'one') + b'\r'
    want += transfer(b'two')
got = (root / 'received').read_bytes()
if got != want:
    i = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), min(len(got), len(want)))
    sys.exit(f'FAIL {case} at {i}: expected {want[i:i+50]!r} ({len(want)} total), got {got[i:i+50]!r} ({len(got)} total)')
print(f'PASS {case}: {len(got)} PTY bytes')
PY
}

export NTERMINAL_COMPOSE=1
editor_menu() {
    height=$(xdotool getwindowgeometry --shell "$window" | sed -n 's/^HEIGHT=//p')
    xdotool mousemove --window "$window" 55 "$((height-13))" click 3 sleep .15
}

# Close the last terminal while a popup is still open.
ulimit -c 0
for popup in editor help terminal tab preferences paste; do
    if test "$popup" = paste; then
        printf '[General]\nConfirmMultilinePaste=true\n' > "$XDG_CONFIG_HOME/qterminal.org/qterminal.ini"
    fi
    start /bin/sh -c 'echo ready > "$1/ready"; while ! test -f "$1/finish"; do sleep .05; done' sh "$tmp"
    case "$popup" in
        editor) editor_menu ;;
        help) editor_menu; xdotool key Down Return sleep .2 ;;
        terminal) xdotool mousemove --window "$window" 45 144 click 3 sleep .12 ;;
        tab) xdotool mousemove --window "$window" 60 40 click 3 sleep .2 ;;
        preferences) xdotool mousemove --window "$window" 45 144 click 3 sleep .2 key Up Return sleep .4
            xdotool search --onlyvisible --name 'Terminal settings' >/dev/null ;;
        paste) printf 'one\ntwo' | xclip -selection clipboard -i 2>"$tmp/xclip.log"
            xdotool key ctrl+shift+Up ctrl+shift+v sleep .2
            xdotool search --onlyvisible --name 'Paste multiline text' >/dev/null ;;
    esac
    touch "$tmp/finish"
    for attempt in $(seq 1 40); do kill -0 "$app" 2>/dev/null || break; sleep .1; done
    if kill -0 "$app" 2>/dev/null || ! wait "$app"; then echo "FAIL $popup exit"; exit 1; fi
    app=
    rm "$tmp/finish"
    echo "PASS exit with $popup open"
done

# Split A after opening B. Moving B past A must keep A's left pane active.
printf '[Shortcuts]\nSplit%%20View%%20Left-Right=F9\n' > "$XDG_CONFIG_HOME/qterminal.org/qterminal.ini"
start python3 "$tmp/record.py" "$tmp" off
xdotool key ctrl+shift+t sleep .4 key ctrl+Prior F9 sleep .4 key r alt+Left x
xdotool key ctrl+Next ctrl+shift+Prior ctrl+Next y
sleep .2
printf xy | cmp - "$tmp/received" || { echo 'FAIL: tab move changed the neighboring pane'; exit 1; }
echo 'PASS keyboard tab moves preserve the neighboring pane'
stop_app
rm -f "$XDG_CONFIG_HOME/qterminal.org/qterminal.ini"

# A background tab ending must not route subsequent draft keystrokes to a program.
start python3 "$tmp/record.py" "$tmp" off
xdotool key ctrl+shift+t sleep .5 mousemove --window "$window" 200 200 click 1
xdotool type "while ! test -f $tmp/finish; do sleep .05; done; echo done >$tmp/closing; exit"
xdotool key Return sleep .2 key ctrl+Prior sleep .2 key ctrl+shift+Down type draft
touch "$tmp/finish"
wait_file "$tmp/closing"
xdotool sleep .5 type text
xdotool key ctrl+a ctrl+c
test ! -s "$tmp/received" && test "$(xclip -selection clipboard -o)" = drafttext || exit 1
rm "$tmp/finish"
echo 'PASS background tab exit keeps editor focus'

# Move C left (ABC -> ACB), then switch left to the recorder in A.
start python3 "$tmp/record.py" "$tmp" off
xdotool key ctrl+shift+t sleep .4 key ctrl+shift+t sleep .4 key ctrl+shift+Prior ctrl+Prior
# Move A while typing first in the terminal, then in the editor.
xdotool key x alt+shift+Right y ctrl+shift+Down d ctrl+shift+Prior Home e ctrl+a ctrl+shift+Up
sleep .2
printf xyed | cmp - "$tmp/received" || { echo 'FAIL: keyboard tab move lost input'; exit 1; }
echo 'PASS keyboard tab moves keep order and input focus'

# The first command can still be running when the last line needs Enter.
start /bin/sh -c 'cd "$1"; echo ready >ready; exec /bin/sh -i' sh "$tmp"
for mode in original nested; do
    if test "$mode" = nested; then
        xdotool key ctrl+shift+Up type 'sh -i'
        xdotool key Return sleep .3
    fi
    printf 'sleep 1\necho done >%s\n' "$mode" > "$tmp/payload"
    xdotool key ctrl+shift+Down
    paste_file "$tmp/payload"
    xdotool key ctrl+Return
    wait_file "$tmp/$mode"
    echo "PASS multiline $mode shell submit"
done

# A program launched with -e can give the terminal to a different job.
cat > "$tmp/handoff.py" <<'PY'
import os, signal, time, tty
from pathlib import Path
tty.setraw(0)
Path('ready').write_text('ready')
data = b''
while not data.endswith(b'last'):
    data += os.read(0, 4096)
if os.fork():
    os.wait()
else:
    os.setpgrp()
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    os.tcsetpgrp(0, os.getpid())
    Path('replacement').write_text('ready')
    Path('stray').write_bytes(os.read(0, 1))
    time.sleep(1)
PY
start /bin/sh -c 'cd "$1"; exec python3 handoff.py' sh "$tmp"
printf 'first\nlast' > "$tmp/payload"
xdotool key ctrl+shift+Down
paste_file "$tmp/payload"
xdotool key ctrl+Return
wait_file "$tmp/replacement"
sleep .25
test ! -s "$tmp/stray" || { echo 'FAIL: Enter reached a different program'; exit 1; }
echo 'PASS multiline program handoff'

# An agent may return to the shell during the delayed clear/paste/Enter sequence.
# Another recorder takes its place, so even a regression cannot execute a draft.
start /bin/sh -ic '"$1/claude.exe" "$1/record.py" "$1" off exit-early; exec python3 "$1/record.py" "$1" off' sh "$tmp"
xdotool key ctrl+shift+Down type unsent
xdotool key ctrl+Return x sleep .6
test ! -s "$tmp/received" || { echo 'FAIL: input reached the next job'; exit 1; }
xdotool key ctrl+a ctrl+c
test "$(xclip -selection clipboard -o)" = unsentx || { echo 'FAIL: draft lost on exit'; exit 1; }
echo 'PASS agent exit during submit'

# An unread draft must not leave literal line terminators for the next shell.
start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on
printf '%s\n' 'first\' middle last > "$tmp/payload"
xdotool key ctrl+shift+Down
paste_file "$tmp/payload"
xdotool key ctrl+Return sleep .4
check 'multiline Claude submit'

start python3 "$tmp/record.py" "$tmp" on
printf 'first\nrest' > "$tmp/payload"
xdotool key ctrl+shift+Down
paste_file "$tmp/payload"
xdotool key ctrl+Home shift+Down keydown ctrl keydown Return sleep 1.2 keyup Return keyup ctrl sleep .2
xdotool key ctrl+a ctrl+c
test "$(xclip -selection clipboard -o)" = rest && ! grep -q rest "$tmp/received" || exit 1
grep -q first "$tmp/received"
echo 'PASS holding Submit leaves the unselected draft alone'

start python3 "$tmp/record.py" "$tmp" on
xdotool key ctrl+shift+Down type once
xdotool key ctrl+a ctrl+shift+Up ctrl+shift+Down ctrl+shift+Up
check 'one transfer'

start python3 "$tmp/record.py" "$tmp" off
printf 'primary\n' | xclip -selection primary -i 2>"$tmp/xclip.log"
xdotool key ctrl+shift+Down shift+Insert ctrl+a ctrl+c
test ! -s "$tmp/received" && test "$(xclip -selection clipboard -o)" = primary || exit 1
echo 'PASS Shift+Insert stays in editor'

mkdir "$tmp/bin"
cp "$(command -v xclip)" "$tmp/bin/codex"
start /bin/sh "$tmp/codex-multi-auth-codex" "$tmp" on wrapper mouse x11
xdotool key ctrl+shift+Up ctrl+shift+Down sleep .25 key ctrl+a ctrl+shift+Up
check 'upgraded Codex'

for case in 'Wrapper off' 'shell off' 'Codex off' 'Claude off' 'plain off' 'plain on' \
    'unshare off' 'Sandbox off'; do
    set -- $case
    case $1 in
        Wrapper) start /bin/sh "$tmp/codex-multi-auth-codex" "$tmp" "$2" wrapper;;
        shell) start /bin/sh "$tmp/plain-wrapper" "$tmp" "$2" wrapper "$tmp/codex-multi-auth-codex";;
        Codex) start python3 "$tmp/codex" "$tmp" "$2";;
        Claude) start "$tmp/claude.exe" "$tmp/record.py" "$tmp" "$2";;
        plain) start python3 "$tmp/apps-codex/record.py" "$tmp" "$2" claude codex;;
        unshare) start unshare --fork --kill-child=SIGTERM -- python3 "$tmp/record.py" "$tmp" "$2" "$tmp/claude.exe";;
        Sandbox) start unshare --fork --kill-child=SIGTERM -- "$tmp/claude.exe" "$tmp/record.py" "$tmp" "$2";;
    esac
    xdotool key ctrl+shift+Down
    if test "$1" = Codex; then
        awk 'BEGIN {for(i=0;i<4000;i++) printf "long message line %d\n",i; printf "final text"}' > "$tmp/payload"
        paste_file "$tmp/payload"
        sleep 0.5
        xdotool key ctrl+Return
        sleep 0.5
        check 'long Codex submit'
        start python3 "$tmp/codex" "$tmp" "$2"
        xdotool key ctrl+shift+Down
    fi
    printf 'one\ntwo\n' > "$tmp/payload"
    paste_file "$tmp/payload"
    # Without a selection only the following keystroke should reach the terminal.
    xdotool key ctrl+shift+Up x ctrl+shift+Down ctrl+a
    xdotool key ctrl+shift+Up ctrl+shift+Down ctrl+Home shift+Down
    xdotool key ctrl+shift+Up ctrl+shift+Down ctrl+Home shift+Down
    # Select the remaining single line so even a mode-off child could receive it.
    xdotool key --delay 1 ctrl+Return ctrl+Home shift+End ctrl+shift+Up
    sleep 0.5
    xdotool key ctrl+Home shift+End ctrl+shift+Up
    check "$case"
done

drag_rows() {
    xdotool mousemove --window "$window" 15 130 mousedown 1 sleep 0.1 \
        mousemove --window "$window" 145 195 sleep 0.1 mouseup 1
    xclip -selection primary -o > "$tmp/primary"
}
start python3 "$tmp/record.py" "$tmp" on rows
xdotool mousemove --window "$window" 15 130 mousedown 1 sleep .1 mousemove --window "$window" 240 130 sleep .1 mouseup 1
xclip -selection primary -o > "$tmp/primary"
height=$(xdotool getwindowgeometry --shell "$window" | sed -n 's/^HEIGHT=//p')
xdotool mousemove --window "$window" 65 "$((height-12))" click 1 key ctrl+shift+c
xclip -selection clipboard -o > "$tmp/copied"
cmp "$tmp/primary" "$tmp/copied"
xdotool key ctrl+shift+v ctrl+a
printf stale | xclip -selection clipboard -i 2>"$tmp/xclip.log"
xdotool key ctrl+shift+c
xclip -selection clipboard -o > "$tmp/copied"
cmp "$tmp/primary" "$tmp/copied"
test ! -s "$tmp/received"
echo 'PASS Copy falls back to the terminal, Paste follows editor focus'

start python3 "$tmp/record.py" "$tmp" on rows
xdotool keydown ctrl
drag_rows
xdotool keyup ctrl key ctrl+shift+Down ctrl+shift+Up ctrl+shift+Down ctrl+a ctrl+shift+Up
check 'Ctrl-drag'

# Shift selects terminal text. Dragging it to the editor should need no modifier.
start python3 "$tmp/record.py" "$tmp" on mouse rows
xdotool keydown shift mousemove --window "$window" 15 130 mousedown 1 sleep 0.1 \
    mousemove --window "$window" 280 130 sleep 0.1 mouseup 1 keyup shift
xclip -selection primary -o > "$tmp/primary"
echo unrelated | xclip -selection primary -i 2>"$tmp/xclip.log"
height=$(xdotool getwindowgeometry --shell "$window" | sed -n 's/^HEIGHT=//p')
xdotool mousemove --window "$window" 75 130 mousedown 1 sleep 0.1 \
    mousemove --window "$window" 110 130 sleep 0.1 \
    mousemove --window "$window" 120 "$((height-15))" sleep 0.1 \
    mousemove --window "$window" 135 "$((height-15))" sleep 0.1 mouseup 1 sleep .1 click 1
xdotool key ctrl+a ctrl+shift+Up
check 'fullscreen drag'

stop_app
printf '[Shortcuts]\nCopy%%20Selection=Ctrl+C\n' > "$XDG_CONFIG_HOME/qterminal.org/qterminal.ini"
start python3 "$tmp/codex" "$tmp" on mouse rows blue
xdotool keydown shift mousemove --window "$window" 15 130 mousedown 1 sleep .1 \
    mousemove --window "$window" 280 130 sleep .1 mouseup 1 keyup shift
xclip -selection primary -o > "$tmp/primary"
xdotool click 3 sleep .2 key Down Return sleep .1
test ! -s "$tmp/received" || { echo 'FAIL: Shift selection reached the app'; exit 1; }
xclip -selection clipboard -o > "$tmp/copied"
cmp "$tmp/primary" "$tmp/copied"
echo 'PASS Shift selection right-click'

highlight() {
    xdotool mousemove --window "$window" 15 "$1" mousedown 1 sleep 0.06 \
        mousemove --window "$window" 245 "$(($1+60))" sleep 0.06 mouseup 1
}
# The first drag belongs to the app. The second asks it for clean text.
awk 'BEGIN {for (i=0; i<30; i++) printf "unwrapped quote "}' > "$tmp/quote"
for action in drag edge-drag transfer menu codex-menu scroll-copy scroll-transfer scroll-reselect \
    word-menu line-copy wheel-copy extend-copy copy; do
    if test "$action" = codex-menu || test "$action" = word-menu; then
        start python3 "$tmp/codex" "$tmp" on mouse rows blue
    else
        start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse rows blue
    fi
    # Starting an app selection outside a previous Shift selection must replace it.
    xdotool keydown shift mousemove --window "$window" 16 99 mousedown 1 sleep 0.1 \
        mousemove --window "$window" 160 99 sleep 0.1 mouseup 1 keyup shift
    case "$action" in
        edge-drag) xdotool mousemove --window "$window" 15 130 mousedown 1 sleep .06 \
            mousemove --window "$window" 245 "$((height+25))" sleep .08 mouseup 1 ;;
        word-menu) xdotool mousemove --window "$window" 85 130 click --repeat 2 --delay 85 1 ;;
        line-copy) xdotool mousemove --window "$window" 85 130 click --repeat 3 --delay 85 1 ;;
        wheel-copy) xdotool mousemove --window "$window" 15 130 mousedown 1 \
            mousemove --window "$window" 50 130 click 4 mousemove --window "$window" 245 190 mouseup 1 ;;
        extend-copy) highlight 130; xdotool key shift+Right ;;
        *) highlight 130 ;;
    esac
    sleep .3
    case "$action" in
        *menu|*copy)
            echo unrelated | xclip -selection clipboard -i 2>"$tmp/xclip.log"
            case "$action" in
                *menu) xdotool click 3 sleep .2 mousemove_relative 65 14 sleep .1 click 1 ;;
                scroll-copy) xdotool click 4 click 5 key ctrl+c ;;
                *copy) xdotool key ctrl+c ;;
            esac
            sleep .2
            # Codex handles a forwarded right-click as Copy before the menu opens.
            if grep -q '<2;' "$tmp/received"; then echo "FAIL: duplicate right-click"; exit 1; fi
            xclip -selection clipboard -o > "$tmp/copied"
            cmp "$tmp/quote" "$tmp/copied" || { echo "FAIL $action"; exit 1; }
            echo "PASS $action"
            continue
            ;;
    esac
    if test "$action" = drag || test "$action" = edge-drag; then
        xdotool mousemove --window "$window" 75 155 mousedown 1 sleep 0.08 \
            mousemove --window "$window" 120 155 sleep 0.2 \
            mousemove --window "$window" 130 "$((height-15))" sleep 0.1 \
            mousemove --window "$window" 155 "$((height-15))" sleep 0.1 mouseup 1 sleep .1 click 1
    else
        case "$action" in
            scroll-transfer) xdotool click 4 ;;
            scroll-reselect) xdotool click 4; highlight 155 ;;
        esac
        xdotool key ctrl+shift+Down
    fi
    xdotool sleep 0.2 key ctrl+a ctrl+shift+Up
    check "$action"
done

# A late reply to Copy must not be inserted by a newer transfer.
touch "$tmp/delay"
highlight 230
xdotool key ctrl+c
highlight 130
xdotool key ctrl+shift+Down
rm "$tmp/delay"
xdotool sleep .2 key ctrl+a ctrl+shift+Up sleep .2
if grep -q 'unwrapped quote' "$tmp/received"; then
    echo 'FAIL: delayed Copy inserted the old selection' >&2
    exit 1
fi
echo 'PASS app copy and overlapping requests'

# Claude auto-copies a new highlight even if an earlier Down had nothing to copy.
start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse rows autocopy
echo unrelated | xclip -selection clipboard -i 2>"$tmp/xclip.log"
xdotool key ctrl+shift+Down ctrl+shift+Up
highlight 130
xdotool sleep .1 key ctrl+shift+Down sleep .15 key ctrl+a ctrl+c
xclip -selection clipboard -o > "$tmp/copied"
cmp "$tmp/quote" "$tmp/copied" || { echo 'FAIL: new highlight transferred twice'; exit 1; }
echo 'PASS auto-copy after empty transfer'

# No reply to the first Down. The new request must survive the old timeout.
start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse rows
echo unrelated | xclip -selection clipboard -i 2>"$tmp/xclip.log"
xdotool key ctrl+shift+Down ctrl+shift+Up
highlight 130
touch "$tmp/blue"
xdotool key ctrl+shift+Down sleep .9 key ctrl+a ctrl+c
rm "$tmp/blue"
xclip -selection clipboard -o > "$tmp/copied"
cmp "$tmp/quote" "$tmp/copied"
echo 'PASS retry after a new highlight'

# A queued explicit Copy, unlike an insertion, survives subsequent typing.
start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse rows
echo unrelated | xclip -selection clipboard -i 2>"$tmp/xclip.log"
xdotool key ctrl+shift+Down ctrl+shift+Up
highlight 130
touch "$tmp/blue"
xdotool key ctrl+c x sleep .9
rm "$tmp/blue"
xclip -selection clipboard -o > "$tmp/copied"
cmp "$tmp/quote" "$tmp/copied"
echo 'PASS queued clipboard Copy survives typing'

for leave in F6 ctrl+shift+Up; do
    start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse rows blue
    touch "$tmp/delay"
    xdotool key ctrl+shift+Down sleep .05 key "$leave"
    rm "$tmp/delay"
    xdotool sleep .15 type stillhere
    grep -q stillhere "$tmp/received" || { echo "FAIL: late copy stole focus after $leave"; exit 1; }
    echo "PASS late copy after $leave"
done

# If the app has no selection, it never responds. Don't leak a release
# to an app that didn't receive the second press.
start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse rows
highlight 130
xdotool sleep 0.3 mousemove --window "$window" 75 155 mousedown 1 sleep 0.08 \
    mousemove --window "$window" 120 155 sleep 1 mouseup 1
check 'no reply'

start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on mouse
echo unrelated | xclip -selection clipboard -i 2>"$tmp/xclip.log"
xdotool key ctrl+shift+Down type draft
xdotool key ctrl+a ctrl+shift+Up
check 'empty transfer'

start python3 "$tmp/record.py" "$tmp" on
xdotool key ctrl+shift+Down type keep
xdotool key F6
drag_rows
xdotool key ctrl+shift+Down type raw
xdotool key F6 ctrl+a ctrl+shift+Up
check 'blank selection'

stop_app
printf '[General]\nTerminalKeys=false\n[Shortcuts]\nQuit=Ctrl+Shift+C\n' > "$XDG_CONFIG_HOME/qterminal.org/qterminal.ini"
start python3 "$tmp/codex" "$tmp" on
xdotool key ctrl+z ctrl+shift+z ctrl+x ctrl+c ctrl+y ctrl+shift+x ctrl+shift+c
xdotool key ctrl+shift+Down type hello
xdotool key ctrl+a ctrl+c End ctrl+v ctrl+z ctrl+y ctrl+a ctrl+shift+Up
check 'Codex editing keys'

# An image-only clipboard should reach the agent as a paste key, not text.
printf 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=' |
    base64 -d | xclip -selection clipboard -t image/png -i 2>"$tmp/xclip.log"
: > "$tmp/received"
xdotool key ctrl+v ctrl+shift+v
check 'image paste'

start python3 "$tmp/record.py" "$tmp" off
xdotool key ctrl+x ctrl+z
check 'other raw program'

# An interactive loop changes foreground group every time it runs sleep.
start /bin/sh -c 'cd "$1"; echo ready >ready; exec /bin/sh -i' sh "$tmp"
xdotool key ctrl+shift+Up
xdotool type --delay 3 'while :; do echo x >>counter; sleep .15; done'
xdotool key Return
wait_file "$tmp/counter"
editor_menu
xdotool sleep .45 key Down Down Return sleep .35
lines=$(wc -l < "$tmp/counter")
sleep .5
test "$lines" -eq "$(wc -l < "$tmp/counter")" || { echo 'FAIL: loop still running'; exit 1; }
echo 'PASS Break interrupts an interactive loop'

# Editor shortcuts must not stop the job. Break must honor the configured interrupt.
start /bin/sh -c 'stty intr ^X; trap "echo yes > interrupted" INT; cd "$1"; echo yes > ready; while :; do sleep 1; done' sh "$tmp"
xdotool key ctrl+c ctrl+x ctrl+z
test ! -e "$tmp/interrupted"
editor_menu
xdotool key Down Down Return
wait_file "$tmp/interrupted"
echo 'PASS Break with remapped interrupt'

start "$tmp/claude.exe" "$tmp/record.py" "$tmp" on
xdotool key ctrl+z ctrl+shift+z ctrl+x ctrl+c ctrl+y
editor_menu
xdotool key Down Down Return
check 'Claude editing keys'
# Toggle Terminal keys from the editor popup and check that it survives restart.
editor_menu
xdotool key Down Down Down Return sleep .2
: > "$tmp/received"
xdotool key ctrl+shift+Up ctrl+z ctrl+x ctrl+c
check 'terminal keys'
start python3 "$tmp/codex" "$tmp" on
xdotool key ctrl+shift+Up ctrl+z ctrl+x ctrl+c
check 'terminal keys'

export NTERMINAL_COMPOSE=0
start python3 "$tmp/record.py" "$tmp" off
# With compose active this shortcut captures subsequent typing in the editor.
xdotool key ctrl+shift+Down
# An ordinary terminal may encode the shortcut; compare just the typing separately.
sleep 0.2
: > "$tmp/received"
xdotool type raw
check 'compose disabled'
