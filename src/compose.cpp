#include "compose.h"

#include <QPlainTextEdit>
#include <QShortcut>
#include <QTimer>
#include <QTextOption>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QKeyEvent>
#include <QMetaObject>
#include <QScrollBar>
#include <QRegularExpression>
#include <QFile>
#include <QPointer>
#include <QToolTip>
#include <QMimeData>
#include <QDropEvent>
#include <QMenu>
#include <QAction>
#include <QScopedValueRollback>
#include <cmath>
#include <algorithm>
#include <utility>
#include <termios.h>

#include "tabwidget.h"
#include "termwidgetholder.h"
#include "termwidget.h"
#include "qterminalutils.h"
#include "properties.h"

namespace {

class ComposeEditor : public QPlainTextEdit
{
public:
    ComposeEditor(QWidget *parent, std::function<QString(const QString &)> cleanup,
                  std::function<void()> copySelection)
        : QPlainTextEdit(parent), m_cleanup(std::move(cleanup)), m_copySelection(std::move(copySelection)) {}

protected:
    bool event(QEvent *event) override
    {
        if ((event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)
            && !Properties::Instance()->terminalKeys)
        {
            auto *key = static_cast<QKeyEvent *>(event);
            const auto chord = key->keyCombination();
            if (chord == (Qt::CTRL | Qt::Key_Y) || chord == (Qt::CTRL | Qt::SHIFT | Qt::Key_C)
                || chord == (Qt::CTRL | Qt::SHIFT | Qt::Key_V) || chord == (Qt::CTRL | Qt::SHIFT | Qt::Key_X))
            {
                event->accept();
                if (event->type() == QEvent::KeyPress)
                {
                    if (key->key() == Qt::Key_Y) redo();
                    if (key->key() == Qt::Key_C) m_copySelection();
                    if (key->key() == Qt::Key_V) paste();
                }
                return true;
            }
        }
        return QPlainTextEdit::event(event);
    }

    void insertFromMimeData(const QMimeData *source) override
    {
        if (m_drop == Drop::Internal || !Properties::Instance()->cleanIncomingText)
        {
            QPlainTextEdit::insertFromMimeData(source);
            return;
        }
        if (source->hasText())
        {
            const QString cleaned = m_cleanup(source->text());
            if (!cleaned.isEmpty())
            {
                QMimeData normalized;
                normalized.setText(cleaned);
                QPlainTextEdit::insertFromMimeData(&normalized);
                return;
            }
        }
        if (m_drop == Drop::External) m_drop = Drop::Rejected;
    }

    void dropEvent(QDropEvent *event) override
    {
        const bool internal = event->source() == this || event->source() == viewport();
        QScopedValueRollback<Drop> dropping(m_drop, internal ? Drop::Internal : Drop::External);
        QPlainTextEdit::dropEvent(event);
        // An accepted Move tells the source to delete its selection.
        if (m_drop == Drop::Rejected) event->ignore();
    }

private:
    std::function<QString(const QString &)> m_cleanup;
    std::function<void()> m_copySelection;
    enum class Drop { None, Internal, External, Rejected };
    Drop m_drop = Drop::None;
};

bool isShell(int pid)
{
    // getShellPID() also names arbitrary programs launched with -e.
    QFile comm(QStringLiteral("/proc/%1/comm").arg(pid));
    if (!comm.open(QIODevice::ReadOnly)) return false;
    const auto name = comm.readLine().trimmed();
    return name == "sh" || name == "ash" || name == "bash" || name == "dash"
        || name == "zsh" || name == "ksh" || name == "fish";
}

void clearInputPass(TermWidgetImpl *impl)
{
    for (int key : {Qt::Key_K, Qt::Key_U})
    {
        // The emulation translates releases into bytes too; send only the press.
        QKeyEvent press(QEvent::KeyPress, key, Qt::ControlModifier);
        impl->sendKeyEvent(&press);
    }
}

} // namespace

bool ComposeInput::isActive()
{
    static const bool active = qEnvironmentVariableIntValue("NTERMINAL_COMPOSE") == 1;
    return active;
}

ComposeInput::ComposeInput(QWidget *container, TabWidget *tabulator, QObject *parent)
    : QObject(parent),
      m_container(container),
      m_tabulator(tabulator)
{
    if (!isActive())
    {
        return;
    }

    m_editor = new ComposeEditor(container, [this](const QString &text) {
        return normalizeSelection(text);
    }, [tabulator] { tabulator->copySelection(); });
    m_editor->setObjectName(QStringLiteral("composeInput"));
    m_editor->setFrameShape(QFrame::NoFrame);
    m_editor->setTabChangesFocus(false);
    m_editor->setUndoRedoEnabled(true);
    connect(m_editor->document(), &QTextDocument::contentsChanged, this, [this] {
        // Undo may already have put the draft back while delivery was pending.
        if (m_submitInProgress && m_editor->document()->availableUndoSteps() < m_removalStep)
            m_removalStep = 0;
    });
    m_editor->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_editor->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_editor->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    m_editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_editor->document()->setDocumentMargin(2);
    m_editor->setPlaceholderText(tr("Compose: Enter newline, Ctrl+Enter send, F6 raw mode"));
    m_editor->setStyleSheet(QStringLiteral("QPlainTextEdit#composeInput { border: 0; }"));

    m_editor->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_editor, &QPlainTextEdit::customContextMenuRequested, this, [this](const QPoint &pos) {
        QPointer<QMenu> menu = m_editor->createStandardContextMenu();
        for (auto *action : menu->actions())
            action->setText(action->text().section(QLatin1Char('\t'), 0, 0));
        auto *separator = menu->insertSeparator(menu->actions().first());
        QAction *cleanup = menu->addAction(tr("Clean up spacing"), m_editor, [this]() {
            QTextCursor cursor = m_editor->textCursor();
            if (!cursor.hasSelection()) cursor.select(QTextCursor::Document);
            // Keep separators and the next line's indentation outside the edit.
            const auto *doc = cursor.document();
            int start = cursor.selectionStart();
            int end = cursor.selectionEnd();
            while (start > 0 && start < end && doc->characterAt(start).isSpace()) ++start;
            if (end < doc->characterCount() - 1)
            {
                while (end > start && doc->characterAt(end - 1).isSpace()) --end;
                const auto block = doc->findBlock(end);
                const int lineEnd = block.position() + block.length() - 1;
                if (lineEnd <= cursor.selectionEnd()) end = lineEnd;
            }
            if (start == end) return;
            cursor.setPosition(start);
            cursor.setPosition(end, QTextCursor::KeepAnchor);
            const QString original = composeTransferText(cursor);
            const QString cleaned = normalizeSelection(original);
            if (cleaned == original) return;
            cursor.beginEditBlock();
            cursor.insertText(cleaned);
            cursor.endEditBlock();
            m_editor->setTextCursor(cursor);
        });
        cleanup->setEnabled(!m_editor->isReadOnly() && !m_editor->document()->isEmpty());
        menu->insertAction(separator, cleanup);
        addEditorActions(menu);
        menu->exec(m_editor->mapToGlobal(pos));
        delete menu;
    });

    if (QAbstractTextDocumentLayout *layout = m_editor->document()->documentLayout())
    {
        connect(layout, &QAbstractTextDocumentLayout::documentSizeChanged, this, [this](const QSizeF &) {
            QMetaObject::invokeMethod(this, &ComposeInput::updateHeight, Qt::QueuedConnection);
        });
    }

    auto *submit = new QShortcut(m_editor);
    submit->setKeys({Qt::CTRL | Qt::Key_Return, Qt::CTRL | Qt::Key_Enter});
    submit->setContext(Qt::WidgetWithChildrenShortcut);
    submit->setAutoRepeat(false);
    connect(submit, &QShortcut::activated, this, &ComposeInput::send);

    setRawInputMode(false);
}

void ComposeInput::addEditorActions(QMenu *menu)
{
    auto *before = menu->actions().first();
    menu->insertAction(before, menu->addAction(tr("Help"), this, &ComposeInput::helpRequested));

    addInterrupt(menu, currentImpl(), before);
    auto *keys = menu->addAction(tr("Terminal keys"));
    keys->setCheckable(true);
    keys->setChecked(Properties::Instance()->terminalKeys);
    connect(keys, &QAction::triggered, this, [](bool checked) { Properties::Instance()->setTerminalKeys(checked); });
    menu->insertAction(before, keys);
}

void ComposeInput::addInterrupt(QMenu *menu, TermWidgetImpl *term, QAction *before)
{
    auto *compose = term ? term->window()->findChild<ComposeInput *>() : nullptr;
    if (!compose) return;
    // Target the pane, not the individual command that was running when the menu opened.
    auto *interrupt = menu->addAction(tr("Interrupt (Break)"), compose, [compose, target = QPointer<TermWidgetImpl>(term)]() {
        if (!target || target != compose->currentImpl() || compose->m_submitInProgress)
            return;
        // A second Ctrl+C can exit an agent. Esc requests cancellation instead.
        if (detectCli(target) != Cli::Unknown)
            target->sendText(QStringLiteral("\x1b"));
        else
        {
            termios tty{};
            if (tcgetattr(target->getPtySlaveFd(), &tty) == 0 && (tty.c_lflag & ISIG) && tty.c_cc[VINTR])
                target->sendText(QString(QChar::fromLatin1(tty.c_cc[VINTR])));
            else
                target->sendText(QStringLiteral("\x03"));
        }
    });
    interrupt->setEnabled(!compose->m_submitInProgress);
    if (before) menu->insertAction(before, interrupt);
}

TermWidgetImpl *ComposeInput::currentImpl()
{
    TermWidgetHolder *h = m_tabulator->terminalHolder();
    if (h == nullptr) return nullptr;
    TermWidget *t = h->currentTerminal();
    return t != nullptr ? t->impl() : nullptr;
}

void ComposeInput::updateHeight()
{
    if (m_editor == nullptr)
    {
        return;
    }

    bool ok = false;
    int maxLines = qEnvironmentVariableIntValue("NTERMINAL_COMPOSE_MAX_LINES", &ok);
    if (!ok || maxLines < 2)
    {
        maxLines = 12;
    }

    int visualLines = 0;
    for (QTextBlock block = m_editor->document()->begin(); block.isValid(); block = block.next())
    {
        const QTextLayout *layout = block.layout();
        const int blockLines = (layout != nullptr) ? layout->lineCount() : 0;
        visualLines += std::max(1, blockLines);
    }
    visualLines = std::max(1, visualLines);
    visualLines = std::min(visualLines, maxLines);

    const QFontMetrics fm(m_editor->font());
    const int padding = 8;
    const int frame = m_editor->frameWidth() * 2;
    const int docMargin = static_cast<int>(std::ceil(m_editor->document()->documentMargin()));
    const int marginPx = docMargin * 2;
    const int oneLineHeight = frame + padding + marginPx + fm.lineSpacing();
    const int newHeight = frame + padding + marginPx + (visualLines * fm.lineSpacing());

    m_editor->setFixedHeight(newHeight);
    m_editorHeight = newHeight;
    m_editorBaselineHeight = oneLineHeight;
    m_terminalBottomReserve = oneLineHeight + std::max(2, fm.xHeight() / 2);

    // If all visual rows fit under the compose cap, there should be no
    // internal editor scroll. Keep it pinned to the top so first wrapped rows
    // do not get hidden after a paste-triggered reflow.
    if (QScrollBar *vsb = m_editor->verticalScrollBar())
    {
        if (visualLines < maxLines)
        {
            vsb->setValue(vsb->minimum());
        }
        else
        {
            m_editor->ensureCursorVisible();
            if (vsb->value() > vsb->maximum())
            {
                vsb->setValue(vsb->maximum());
            }
        }
    }

    positionComposeEditor();
    applyCurrentTerminalOffset();
}

void ComposeInput::focusTerminal()
{
    if (TermWidgetImpl *impl = currentImpl())
    {
        impl->appSelection.cancelTransfer();
        impl->setFocus(Qt::OtherFocusReason);
    }
}

void ComposeInput::setRawInputMode(bool raw)
{
    if (m_editor == nullptr)
    {
        return;
    }

    m_rawMode = raw;
    m_editor->setVisible(!raw);

    if (raw)
    {
        applyCurrentTerminalOffset();
        focusTerminal();
    }
    else
    {
        updateHeight();
        m_editor->setFocus(Qt::OtherFocusReason);
    }
}

ComposeInput::Cli ComposeInput::detectCli(TermWidgetImpl *impl)
{
    const int foreground = impl->getForegroundProcessId();
    const int pid = foreground > 0 ? foreground : impl->getShellPID();
    const auto procPath = [](int pid) { return QStringLiteral("/proc/%1/").arg(pid); };
    const auto commandLine = [](const QString &proc) {
        QFile file(proc + QStringLiteral("cmdline"));
        return file.open(QIODevice::ReadOnly) ? file.readAll().split('\0') : QList<QByteArray>{};
    };
    const auto basename = [](const QByteArray &path) { return path.mid(path.lastIndexOf('/') + 1); };
    QString proc = procPath(pid);
    auto args = commandLine(proc);
    if (basename(args.value(0)) == "unshare")
    {
        // unshare --fork stays in the foreground; its sole child runs the program.
        QFile children(proc + QStringLiteral("task/%1/children").arg(pid));
        if (!children.open(QIODevice::ReadOnly)) return Cli::Unknown;
        const int child = children.readAll().trimmed().toInt();
        if (child <= 0) return Cli::Unknown;
        proc = procPath(child);
        args = commandLine(proc);
    }
    if (args.isEmpty()) return Cli::Unknown;
    QByteArray name = basename(args.value(0));
    // The account launcher waits for Codex and remains the foreground group leader.
    if (name == "sh" && basename(args.value(1)) == "codex-multi-auth-codex") return Cli::Codex;
    if (name == "node" || name == "nodejs" || name == "python3" || name.startsWith("python3."))
    {
        // Only the script operand identifies the program, never later arguments.
        const QByteArray script = args.value(1);
        if (script.startsWith('-')) return Cli::Unknown;
        name = basename(script);
        if (name == "codex.js") return Cli::Codex;
        if (script.endsWith("/@anthropic-ai/claude-code/cli.js")) return Cli::Claude;
    }
    else if (name != "codex" && name != "claude" && name != "claude.exe")
    {
        // Native CLIs may replace argv[0] with a process title.
        name = executableName(proc);
    }
    if (name == "codex") return Cli::Codex;
    if (name == "claude" || name == "claude.exe") return Cli::Claude;
    return Cli::Unknown;
}

QString ComposeInput::normalizeSelection(const QString &text) const
{
    QString cleaned = text;
    cleaned.remove(QLatin1Char('\r'));

    static const QRegularExpression trailingWhitespace(QStringLiteral("[ \\t]+(?=\\n|$)"));
    cleaned.replace(trailingWhitespace, QString());

    while (cleaned.startsWith(QLatin1Char('\n')))
    {
        cleaned.remove(0, 1);
    }
    while (cleaned.endsWith(QLatin1Char('\n')))
    {
        cleaned.chop(1);
    }

    if (!cleaned.startsWith(QStringLiteral("● ")) && !cleaned.startsWith(QStringLiteral("• ")))
        return cleaned;
    const auto lines = cleaned.split(QLatin1Char('\n'));
    // Ambiguous blocks (lists, quotes, code) keep their original line breaks.
    static const QRegularExpression structured(QStringLiteral(
        R"(^(?:\s|[-+*•●]\s|\d+[.)]\s|\*\*[^*]+:\*\*|[#>|`~⎿]))"));
    QString result = lines.first();
    if (structured.match(result.mid(2)).hasMatch()) return cleaned;
    for (qsizetype i = 1; i < lines.size(); ++i)
    {
        const QString &line = lines.at(i);
        if (line.isEmpty())
        {
            result += QLatin1Char('\n');
            continue;
        }
        if (!line.startsWith(QStringLiteral("  ")) || structured.match(line.mid(2)).hasMatch())
            return cleaned;
        const QString &previous = lines.at(i - 1);
        // A short line may end deliberately. Don't partially reflow the reply.
        if (!previous.isEmpty() && previous.size() < 40) return cleaned;
        result += previous.isEmpty() ? QLatin1Char('\n') : QLatin1Char(' ');
        result += line.mid(2);
    }
    return result;
}

void ComposeInput::send()
{
    if (m_editor == nullptr || m_submitInProgress) return;

    QTextCursor cursor = m_editor->textCursor();
    const QString draft = composeTransferText(cursor);
    QString text = draft;
    // Enter supplies the last newline, including for a selection made with Shift+Down.
    if (text.endsWith(QStringLiteral("\r\n"))) text.chop(2);
    else if (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char('\r'))) text.chop(1);
    if (text.trimmed().isEmpty())
    {
        if (cursor.hasSelection())
            QToolTip::showText(m_editor->mapToGlobal(QPoint()), tr("The selection contains only whitespace."), m_editor);
        return;
    }

    TermWidgetImpl *impl = currentImpl();
    if (impl == nullptr) return;
    const Cli cli = detectCli(impl);
    if (cli == Cli::Codex)
        impl->bracketPaste(text, true); // Explicit paste completion clears Codex's burst Enter suppression.
    else if (cli == Cli::Claude)
        // Claude consumes a trailing backslash before Shift+Enter. Encoded
        // Ctrl+J preserves it without queuing literal newlines for a shell.
        text.replace(QLatin1Char('\n'), QStringLiteral("\033[106;5u"));

    // An agent can exit to a shell between clearing the prompt, pasting and Enter.
    const int group = impl->getForegroundProcessId();
    impl->appSelection.forgetRange();
    const QPointer<TermWidgetImpl> target(impl);
    const auto sameJob = [target, group, cli]() {
        return target && target->getForegroundProcessId() == group && detectCli(target) == cli;
    };
    m_submitInProgress = true;
    if (!cursor.hasSelection()) cursor.select(QTextCursor::Document);
    cursor.removeSelectedText();
    m_removalStep = m_editor->document()->availableUndoSteps();
    // Track the gap even if typing continues before a cancelled submit returns.
    cursor.setKeepPositionOnInsert(true);
    const auto cancel = [this, cursor, draft, revision = m_editor->document()->revision()]() {
        auto *doc = m_editor->document();
        if (doc->revision() == revision)
            m_editor->undo();
        else if (m_removalStep)
        {
            QTextCursor restore(doc);
            restore.setPosition(cursor.position());
            restore.insertText(draft);
        }
        m_submitInProgress = false;
    };
    // Even a nested shell can start the first command before we send Enter.
    const bool shellLines = cli == Cli::Unknown && text.contains(QLatin1Char('\n')) && isShell(group);
    const auto submit = [this, target, sameJob, cancel, text, cli, shellLines]() {
        if (!sameJob()) return cancel();
        target->sendText(text);
        QTimer::singleShot(cli == Cli::Claude ? 120 : 100, this, [this, target, shellLines, sameJob, cancel]() {
            if (!target || (!shellLines && !sameJob())) return cancel();
            target->sendText(QString(QLatin1Char('\r')));
            m_submitInProgress = false;
        });
    };

    constexpr int passes = 8;
    if (cli == Cli::Claude)
    {
        // Claude batches bursts. Give each clear pass time to edit a line.
        constexpr int intervalMs = 25;
        for (int i = 0; i < passes; ++i)
            QTimer::singleShot(i * intervalMs, this, [impl, sameJob]() { if (sameJob()) clearInputPass(impl); });
        QTimer::singleShot(passes * intervalMs, this, submit);
    }
    else
    {
        for (int i = 0; i < passes; ++i) clearInputPass(impl);
        submit();
    }

    updateHeight();
}

void ComposeInput::transferToTerminal()
{
    if (m_editor == nullptr || m_rawMode || m_submitInProgress) return;

    QTextCursor cursor = m_editor->textCursor();
    QString text = cursor.selection().toPlainText();
    if (text.isEmpty())
    {
        focusTerminal();
        return;
    }

    TermWidgetImpl *impl = currentImpl();
    if (impl == nullptr) return;

    const auto cli = detectCli(impl);
    if (!impl->bracketPaste(text, cli == Cli::Claude))
    {
        // A whole-line selection includes its final newline; don't send it as Enter.
        if (text.endsWith(QLatin1Char('\n'))) text.chop(1);
        if (text.contains(QLatin1Char('\n')) || text.contains(QLatin1Char('\r')))
        {
            QToolTip::showText(m_editor->mapToGlobal(QPoint()), tr("Multiline transfer needs bracketed paste."), m_editor);
            return;
        }
    }
    if (cli == Cli::Codex) impl->appSelection.forgetRange();
    impl->sendText(text);
    cursor.clearSelection();
    m_editor->setTextCursor(cursor);
    focusTerminal();
}

void ComposeInput::transferFromTerminal()
{
    if (m_editor == nullptr || m_submitInProgress) return;

    TermWidgetImpl *impl = currentImpl();
    if (impl == nullptr) return;

    const QString source = impl->selectedTextForCopy();
    if (source.isEmpty())
    {
        if (!m_rawMode) m_editor->setFocus(Qt::OtherFocusReason);
        const QTextCursor cursor = m_editor->textCursor();
        const int revision = m_editor->document()->revision();
        impl->appSelection.copy([self = QPointer<ComposeInput>(this), impl, cursor, revision](const QString &text) {
            if (!self || self->m_submitInProgress || self->currentImpl() != impl || self->m_editor->document()->revision() != revision
                || self->m_editor->textCursor() != cursor || self->m_editor->textCursor().anchor() != cursor.anchor())
                return;
            self->insertSelection(text);
        });
        return;
    }
    if (insertSelection(source)) impl->clearSelection();
}

bool ComposeInput::insertSelection(QString source)
{
    if (Properties::Instance()->cleanIncomingText) source = normalizeSelection(source);
    if (source.trimmed().isEmpty())
    {
        if (!m_rawMode) m_editor->setFocus(Qt::OtherFocusReason);
        return false;
    }

    setRawInputMode(false);
    m_editor->insertPlainText(source);
    return true;
}

void ComposeInput::onHostLayoutChanged()
{
    if (m_editor == nullptr)
    {
        return;
    }

    const bool rewrap = m_container->width() != m_editor->width();
    positionComposeEditor();
    if (rewrap) updateHeight();
    else applyCurrentTerminalOffset();
}

void ComposeInput::positionComposeEditor()
{
    if (m_editor == nullptr || m_container == nullptr)
    {
        return;
    }

    const int width = m_container->width();
    const int height = m_editor->height();
    const int top = std::max(0, m_container->height() - height);
    m_editor->setGeometry(0, top, width, height);
    m_editor->raise();
}

void ComposeInput::applyCurrentTerminalOffset()
{
    if (m_tabulator == nullptr)
    {
        return;
    }

    const int offset = -currentComposeOffset();
    const bool composeVisible = (m_editor != nullptr && !m_rawMode);
    const int reserve = composeVisible ? m_terminalBottomReserve : 0;
    const int searchInset = composeVisible ? std::max(0, m_editorHeight) : 0;
    const QList<TermWidget*> terms = m_tabulator->findChildren<TermWidget*>();
    for (TermWidget *t : terms)
    {
        if (TermWidgetImpl *impl = t != nullptr ? t->impl() : nullptr)
        {
            // Intentional one-time PTY resize can happen here when reserve flips
            // from 0 to non-zero (or back), so the app's usable rows match the
            // compose-reserved area. Compose growth itself uses top offset and
            // should not cause ongoing resize churn.
            impl->setRenderBottomReserve(reserve);
            impl->setRenderTopOffset(offset);
            impl->setSearchBarBottomInset(searchInset);
        }
    }
}

int ComposeInput::currentComposeOffset() const
{
    if (m_editor == nullptr || m_rawMode)
    {
        return 0;
    }
    return std::max(0, m_editorHeight - m_editorBaselineHeight);
}
