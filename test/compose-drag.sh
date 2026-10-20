#!/bin/sh
# Real cross-process X11 drags under Openbox, without live terminals or sessions.
set -eu
root=$(realpath "$(dirname "$0")/..")
work=$(mktemp -d /var/tmp/nterminal-drag.XXXXXX)
trap 'rm -rf "$work"' EXIT HUP INT TERM
source=${COMPOSE_SOURCE:-$root/src/compose.cpp}
cat > "$work/probe.cpp" <<'CPP'
#include <QtWidgets>
#include <functional>
#include <QScopedValueRollback>
CPP
sed -n '/^class ComposeEditor :/,/^};/p' "$source" >> "$work/probe.cpp"
cat >> "$work/probe.cpp" <<'CPP'
class ComposeInput : public QObject {
public:
    QPlainTextEdit *m_editor;
    bool m_composeDragCandidate = false;
    QPoint m_composeDragStart;
    explicit ComposeInput(QPlainTextEdit *editor) : m_editor(editor) {
        editor->viewport()->installEventFilter(this);
    }
    bool eventFilter(QObject *, QEvent *) override;
};
CPP
sed -n '/^bool ComposeInput::eventFilter(/,/^}/p' "$source" >> "$work/probe.cpp"
cat >> "$work/probe.cpp" <<'CPP'
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    const QString role = app.arguments().at(1);
    QPlainTextEdit *editor = app.arguments().contains("stock")
        ? new QPlainTextEdit : new ComposeEditor(nullptr, [](const QString &s) { return s.trimmed(); });
    editor->setWindowTitle(role);
    editor->setFont(QFont("monospace", 12));
    editor->resize(350, 180);
    editor->setPlainText(role == "source" ? QString::fromUtf8(qgetenv("PAYLOAD")) : QString());
    const auto save = [editor, role]() {
        QFile out(role + ".txt");
        if (!out.open(QIODevice::WriteOnly)) qFatal("Cannot write test result");
        out.write(editor->toPlainText().toUtf8());
    };
    QObject::connect(editor, &QPlainTextEdit::textChanged, save);
    save();
    ComposeInput filter(editor);
    if (app.arguments().contains("stock")) editor->viewport()->removeEventFilter(&filter);
    editor->show();
    QTimer::singleShot(20000, &app, &QApplication::quit);
    return app.exec();
}
CPP
c++ -std=c++17 "$work/probe.cpp" -o "$work/probe" $(pkg-config --cflags --libs Qt6Widgets)
cat > "$work/run.sh" <<'SH'
set -eu
cd "$1"
wm='' src='' dst=''
cleanup() {
    for pid in "$src" "$dst" "$wm"; do
        test -z "$pid" || kill "$pid" 2>/dev/null || true
    done
}
trap cleanup EXIT HUP INT TERM
export XDG_CONFIG_HOME="$1/config"
openbox > wm.log 2>&1 & wm=$!
sleep 0.5
for scenario in move copy incoming cancel internal-move internal-copy; do
    export PAYLOAD='first  
  second'
    case "$scenario" in internal-*) PAYLOAD='ONE tail';; esac
    flag=''
    test "$scenario" != incoming || flag=stock
    ./probe source $flag > source.log 2>&1 & src=$!
    ./probe target > target.log 2>&1 & dst=$!
    sleep 0.6
    sw=$(xdotool search --all --pid "$src" --name '^source$' | head -1)
    tw=$(xdotool search --all --pid "$dst" --name '^target$' | head -1)
    xdotool windowmove "$sw" 20 40 windowmove "$tw" 500 40
    xdotool windowactivate "$sw"
    sleep 0.1
    xdotool key ctrl+a
    case "$scenario" in internal-*) xdotool key Home Home shift+Right shift+Right shift+Right;; esac
    case "$scenario" in *copy) xdotool keydown ctrl;; esac
    xdotool mousemove --window "$sw" 15 12 mousedown 1
    sleep 0.1
    xdotool mousemove --window "$sw" 40 12
    sleep 0.1
    case "$scenario" in
        internal-*) xdotool mousemove --window "$sw" 220 12;;
        *) xdotool mousemove --window "$tw" 50 30;;
    esac
    sleep 0.3
    test "$scenario" != cancel || xdotool key Escape
    xdotool mouseup 1 keyup ctrl
    sleep 0.3
    # An ordinary click after completion must not restart the drag or paste again.
    xdotool mousemove --window "$sw" 220 70 click 1
    sleep 0.2
    python3 - "$scenario" <<'PY'
import os, sys
from pathlib import Path
scenario = sys.argv[1]
payload = os.environ['PAYLOAD']
expected = {
    'move': ('', payload), 'copy': (payload, payload),
    'incoming': ('', payload), 'cancel': (payload, ''),
    'internal-move': (' tailONE', ''), 'internal-copy': ('ONE tailONE', ''),
}[scenario]
actual = tuple(Path(f'{role}.txt').read_text() for role in ('source', 'target'))
assert actual == expected, (scenario, actual, expected)
print(f'PASS: {scenario}')
PY
    kill "$src" "$dst"
    wait "$src" || true
    wait "$dst" || true
    src='' dst=''
done
SH
xvfb-run -a -s '-screen 0 1100x600x24' sh "$work/run.sh" "$work"
