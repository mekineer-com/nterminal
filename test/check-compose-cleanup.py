#!/usr/bin/env python3
"""Check compose editor behavior, then check settings/wiring on a built binary."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'src/compose.cpp').read_text()
menu = re.search(r'    m_editor->setContextMenuPolicy.*?^    \}\);', source, re.M | re.S)
normalizer = re.search(r'^QString ComposeInput::normalizeSelection.*?^\}', source, re.M | re.S)
editor = re.search(r'^class ComposeEditor.*?^\};', source, re.M | re.S)
height = re.search(r'^void ComposeInput::updateHeight.*?^\}', source, re.M | re.S)
assert menu and normalizer and editor and height
fixture = r'''
#include <QtWidgets>
#include <functional>
#include <QScopedValueRollback>
#include <limits>
#include "qterminalutils.h"
struct Properties {
    bool cleanIncomingText = false;
    bool terminalKeys = true;
    static Properties *Instance() {
        static Properties properties;
        return &properties;
    }
};
'''+editor.group()+r'''
class ComposeInput : public QObject {
public:
    void addEditorActions(QMenu *) {}
    QPlainTextEdit *m_editor = new ComposeEditor(nullptr, [this](const QString &text) {
        return normalizeSelection(text);
    }, [] {});
    ComposeInput() {
'''+menu.group()+r'''
    }
    ~ComposeInput() { delete m_editor; }
    int m_editorBaselineHeight = 0, m_terminalBottomReserve = 0;
    void positionComposeEditor() {}
    void applyCurrentTerminalOffset() {}
    void updateHeight();
    QString normalizeSelection(const QString &, bool keepBreaks = false) const;
    void clean(bool enabled = true) {
        QTimer::singleShot(0, [enabled]() {
            auto *menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            Q_ASSERT(menu);
            QAction *cleanup = nullptr;
            for(auto *action : menu->actions())
                if(action->text() == "Clean up spacing") cleanup = action;
            Q_ASSERT(cleanup && cleanup->isEnabled() == enabled);
            if(enabled) cleanup->trigger();
            menu->close();
        });
        emit m_editor->customContextMenuRequested(QPoint(5, 5));
    }
};
'''+normalizer.group()+height.group()+r'''
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    int failures = 0;
    auto expect = [&](const char *label, const QString &actual, const QString &expected) {
        if (actual != expected) {
            qWarning() << label << "expected" << expected << "got" << actual;
            ++failures;
        }
    };
    ComposeInput input;
    auto *editor = input.m_editor;
    editor->show();
    qputenv("NTERMINAL_COMPOSE_MAX_LINES", "12");
    editor->setPlainText(QString("row\n").repeated(11) + "last");
    editor->moveCursor(QTextCursor::End);
    input.updateHeight();
    app.processEvents();
    Q_ASSERT(editor->cursorRect(QTextCursor(editor->document())).top() >= 0);
    Q_ASSERT(editor->cursorRect().bottom() < editor->viewport()->height());
    const QString original = "first  \n  second \t\n\n";
    editor->setPlainText(original);
    input.clean();
    expect("clean trailing whitespace only", editor->toPlainText(), "first\n  second");
    editor->undo();
    Q_ASSERT(editor->toPlainText() == original);
    const QString selected = "keep  \nfirst  \n  second \t\nkeep  ";
    editor->setPlainText(selected);
    QTextCursor cursor = editor->textCursor();
    cursor.setPosition(selected.indexOf("first"));
    cursor.setPosition(selected.lastIndexOf("\nkeep"), QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    input.clean();
    expect("clean only selection", editor->toPlainText(), "keep  \nfirst\n  second\nkeep  ");
    editor->undo();
    Q_ASSERT(editor->toPlainText() == selected);
    editor->setReadOnly(true);
    input.clean(false);
    Q_ASSERT(editor->toPlainText() == selected);
    editor->setReadOnly(false);
    cursor = editor->textCursor();
    cursor.setPosition(selected.indexOf("first"));
    cursor.setPosition(selected.lastIndexOf("keep"), QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    input.clean();
    expect("linewise cleanup keeps the following line separate", editor->toPlainText(), "keep  \nfirst\n  second\nkeep  ");
    expect("mixed line endings", input.normalizeSelection("a\rb\r\nc"), "a\nb\nc");
    expect("indented boundary", input.normalizeSelection("first  \n  ", true), "first\n");
    const QString first = QStringLiteral("A sentence long enough to wrap at the terminal edge");
    const QString wrapped[] = { "● " + first + "\n  continues.", "• " + first + "\n  continues.\n\n  Another paragraph." };
    const QString formatted[] = { "● " + first + " continues.", "• " + first + " continues.\n\nAnother paragraph." };
    for (const QString &marker : {QStringLiteral("- "), QStringLiteral("1. "), QStringLiteral("• ")}) {
        const QString list = QStringLiteral("• Here is a long introduction followed by two separate items:\n  ")
                           + marker + "first item\n  " + marker + "next item";
        expect("keep list items separate", input.normalizeSelection(list), list);
    }
    for (const QString &block : {
             QStringLiteral("services:\n  web:\n    image: nginx"),
             "● " + first + "\n  ┌───────┐",
             "● " + first + "\n  +-------+",
             "● " + first + "\n  short line\n  final line",
             QStringLiteral("● Read(/some/long/path/to/the/original/file.cpp)\n  ⎿  Read 633 lines"),
             "• " + first + "\n  **Label:** not a continuation"}) {
        expect("preserve ambiguous formatting", input.normalizeSelection(block), block);
    }
    auto drop = [&](const QString &text, Qt::DropAction action = Qt::CopyAction) {
        QMimeData mime;
        mime.setText(text);
        const QPoint pos = editor->cursorRect().center();
        auto *viewport = editor->viewport();
        // Synthetic events have no source widget, so this exercises external drops only.
        QDragEnterEvent enter(pos, action, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &enter);
        Q_ASSERT(enter.isAccepted());
        QDragMoveEvent move(pos, action, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        Q_ASSERT(move.isAccepted());
        QDropEvent event(pos, action, &mime, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &event);
        return event.isAccepted();
    };
    for (int i = 0; i < 2; ++i) {
        editor->setPlainText(wrapped[i]);
        input.clean();
        expect("manual cleanup of wrapped example", editor->toPlainText(), formatted[i]);
        editor->undo();
        expect("manual cleanup undo", editor->toPlainText(), wrapped[i]);
    }
    for (bool cleanup : {false, true}) {
        Properties::Instance()->cleanIncomingText = cleanup;
        editor->clear();
        // An accepted Move tells the source editor to delete its selection.
        if (drop("   ", Qt::MoveAction) == cleanup) {
            qWarning() << "wrong acceptance for whitespace Move; cleanup =" << cleanup;
            ++failures;
        }
        expect("whitespace Move", editor->toPlainText(), cleanup ? "" : "   ");
        for (int i = 0; i < 2; ++i) {
            const QString &expected = cleanup ? formatted[i] : wrapped[i];
            QApplication::clipboard()->setText(wrapped[i]);
            editor->clear();
            editor->paste();
            expect(cleanup ? "opt-in paste" : "default paste", editor->toPlainText(), expected);
            editor->clear();
            const auto action = i == 0 ? Qt::CopyAction : Qt::MoveAction;
            if (!drop(wrapped[i], action)) {
                qWarning() << "nonempty external drop was rejected" << action;
                ++failures;
            }
            expect(cleanup ? "opt-in external drop" : "default external drop",
                   editor->toPlainText(), expected);
            editor->undo();
            expect("external drop undo", editor->toPlainText(), QString());
        }
    }
    QApplication::clipboard()->setText("\nfirst  \r\n  second \t\n\n");
    for (bool contextMenu : {false, true}) {
        editor->setPlainText("prefix SELECT suffix");
        cursor = editor->textCursor();
        cursor.setPosition(7);
        cursor.setPosition(13, QTextCursor::KeepAnchor);
        editor->setTextCursor(cursor);
        if (contextMenu) {
            QMenu *menu = editor->createStandardContextMenu();
            QAction *paste = menu->findChild<QAction*>("edit-paste");
            Q_ASSERT(paste && paste->isEnabled());
            paste->trigger();
            delete menu;
        } else {
            QKeyEvent paste(QEvent::KeyPress, Qt::Key_V, Qt::ControlModifier);
            QApplication::sendEvent(editor, &paste);
        }
        expect("paste over selection", editor->toPlainText(), "prefix first\n  second suffix");
        editor->undo();
        Q_ASSERT_X(editor->toPlainText() == "prefix SELECT suffix", "paste undo", "original restored");
    }
    QApplication::clipboard()->setText("\n  \t\n");
    editor->paste();
    Q_ASSERT_X(editor->toPlainText() == "prefix SELECT suffix", "empty paste", "selection preserved");
    editor->setReadOnly(true);
    QApplication::clipboard()->setText("replacement");
    editor->paste();
    Q_ASSERT_X(editor->toPlainText() == "prefix SELECT suffix", "read-only paste", "no insertion");
    return failures != 0;
}
'''
with tempfile.TemporaryDirectory(prefix='nterminal-cleanup-') as directory:
    work = Path(directory)
    (work / 'check.cpp').write_text(fixture)
    flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'Qt6Widgets'], text=True).split()
    subprocess.run(['c++', '-std=c++17', str(work / 'check.cpp'), str(root / 'src/qterminalutils.cpp'),
                    '-I'+str(root / 'src'), '-o', str(work / 'check'), *flags], check=True)
    subprocess.run([str(work / 'check')], env=dict(os.environ, QT_QPA_PLATFORM='offscreen',
                   HOME=directory, XDG_CONFIG_HOME=directory), check=True, timeout=10)
    binary = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / 'build/qterminal'
    subprocess.run(['xvfb-run', '-a', 'dbus-run-session', '--', 'sh',
                    str(root / 'test/compose-cleanup-paste.sh'), str(binary)], cwd=work,
                   env=dict(os.environ, HOME=directory, XDG_CONFIG_HOME=directory,
                            XDG_DATA_HOME=directory, XDG_CACHE_HOME=directory,
                            XDG_RUNTIME_DIR=directory, QT_QPA_PLATFORM='xcb',
                            NTERMINAL_COMPOSE='1'), check=True)
print('PASS: editor cleanup, external drops, Undo, and real default/opt-in paste')
