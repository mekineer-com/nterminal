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
#include <QtMath>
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

    bool inMouseMove = false;
    bool closeAfterDrag = false;

protected:
    void mouseMoveEvent(QMouseEvent *event) override
    {
        // Qt still uses the editor after its nested drag loop returns.
        QScopedValueRollback moving(inMouseMove, true);
        QPlainTextEdit::mouseMoveEvent(event);
        if (closeAfterDrag)
        {
            closeAfterDrag = false;
            QTimer::singleShot(0, window(), &QWidget::close);
        }
    }

    bool event(QEvent *event) override
    {
        // X11 repeats pair a release and press at the same instant. Qt
        // sometimes misses that pair when they arrive in separate batches.
        if (event->type() == QEvent::KeyRelease || event->type() == QEvent::ShortcutOverride ||
            event->type() == QEvent::KeyPress)
        {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            {
                if (event->type() == QEvent::KeyRelease)
                    m_enterRelease = key->timestamp();
                else if (m_enterRelease && key->timestamp() == m_enterRelease && key->modifiers().testFlag(Qt::ControlModifier))
                {
                    event->accept();
                    return true;
                }
            }
        }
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
    ulong m_enterRelease = 0;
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
    m_editor = new ComposeEditor(container, [this](const QString &text) {
        return normalizeSelection(text);
    }, [tabulator] { tabulator->copySelection(); });
    m_editor->setObjectName(QStringLiteral("composeInput"));
    m_editor->setFrameShape(QFrame::NoFrame);
    m_editor->setTabChangesFocus(false);
    m_editor->setUndoRedoEnabled(true);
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
            const bool selected = cursor.hasSelection();
            if (!selected) cursor.select(QTextCursor::Document);
            const QString original = composeTransferText(cursor);
            const QString cleaned = normalizeSelection(original, selected);
            if (cleaned == original) return;
            cursor.beginEditBlock();
            cursor.insertText(cleaned);
            cursor.endEditBlock();
            m_editor->setTextCursor(cursor);
            cursor.document()->setModified(false);
        });
        cleanup->setEnabled(!m_editor->isReadOnly() && !m_editor->document()->isEmpty());
        menu->insertAction(separator, cleanup);
        addEditorActions(menu);
        menu->exec(m_editor->mapToGlobal(pos));
        delete menu;
    });

    connect(m_editor->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
            this, &ComposeInput::updateHeight, Qt::QueuedConnection);

    auto *submit = new QShortcut(m_editor);
    submit->setKeys({Qt::CTRL | Qt::Key_Return, Qt::CTRL | Qt::Key_Enter});
    submit->setContext(Qt::WidgetWithChildrenShortcut);
    submit->setAutoRepeat(false);
    connect(submit, &QShortcut::activated, this, &ComposeInput::send);

    setRawInputMode(false);
}

bool ComposeInput::deferCloseDuringDrag()
{
    auto *editor = static_cast<ComposeEditor *>(m_editor);
    editor->closeAfterDrag = editor->inMouseMove;
    return editor->closeAfterDrag;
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
    int maxLines = qEnvironmentVariableIntValue("NTERMINAL_COMPOSE_MAX_LINES");
    if (maxLines < 2) maxLines = 12;

    const auto *doc = m_editor->document();
    const int padding = 8 + 2 * (m_editor->frameWidth() + qCeil(doc->documentMargin()));
    int rows = 0;
    qreal height = 0;
    for (auto block = doc->begin(); block.isValid() && rows <= maxLines; block = block.next())
    {
        // Force wrapping before measuring. Qt rounds each laid-out row separately.
        doc->documentLayout()->blockBoundingRect(block);
        const auto *layout = block.layout();
        for (int i = 0; i < layout->lineCount() && rows + i < maxLines; ++i)
            height += layout->lineAt(i).height();
        rows += layout->lineCount();
    }

    m_editorBaselineHeight = padding + m_editor->fontMetrics().lineSpacing();
    m_editor->setFixedHeight(rows <= 1 ? m_editorBaselineHeight : padding + qCeil(height));
    m_terminalBottomReserve = m_editorBaselineHeight + std::max(2, m_editor->fontMetrics().xHeight() / 2);
    if (rows <= maxLines)
        m_editor->verticalScrollBar()->setValue(0);
    else
        m_editor->ensureCursorVisible();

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

QString ComposeInput::normalizeSelection(const QString &text, bool keepBreaks) const
{
    QString cleaned = text;
    cleaned.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    cleaned.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    static const QRegularExpression trailingWhitespace(QStringLiteral("[ \\t]+(?=\\n|$)"));
    cleaned.replace(trailingWhitespace, QString());

    // A selected newline may be the only separator from unselected text.
    if (!keepBreaks)
    {
        while (cleaned.startsWith(QLatin1Char('\n'))) cleaned.remove(0, 1);
        while (cleaned.endsWith(QLatin1Char('\n'))) cleaned.chop(1);
    }

    if (!cleaned.startsWith(QStringLiteral("● ")) && !cleaned.startsWith(QStringLiteral("• ")))
        return cleaned;
    const auto lines = cleaned.split(QLatin1Char('\n'));
    // Ambiguous blocks (lists, quotes, code) keep their original line breaks.
    static const QRegularExpression structured(QStringLiteral(
        R"(^(?:\s|[-+*•●]\s|\d+[.)]\s|\*\*[^*]+:\*\*|\+--|[#>|`~⎿\x{2500}-\x{257f}]))"));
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
    if (m_submitInProgress) return;

    QTextCursor cursor = m_editor->textCursor();
    const QString draft = composeTransferText(cursor);
    QString text = draft;
    // Enter supplies the last newline, including for a selection made with Shift+Down.
    if (text.endsWith(QLatin1Char('\n'))) text.chop(1);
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
    // Track the original text, not a gap to restore if the program exits.
    if (!cursor.hasSelection())
        cursor.select(QTextCursor::Document);
    const int start = cursor.selectionStart(), end = cursor.selectionEnd();
    cursor.setPosition(end);
    m_editor->setTextCursor(cursor);
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    m_editor->document()->setModified(false); // Start a separate Undo step for new typing.
    cursor.setKeepPositionOnInsert(true);
    // Even a nested shell can start the first command before we send Enter.
    const bool shellLines = cli == Cli::Unknown && text.contains(QLatin1Char('\n')) && isShell(group);
    const auto submit = [this, target, sameJob, cursor, draft, text, cli, shellLines]() {
        if (!sameJob()) { m_submitInProgress = false; return; }
        target->sendText(text);
        QTimer::singleShot(cli == Cli::Claude ? 120 : 100, this, [this, target, shellLines, sameJob, cursor, draft]() mutable {
            if (target && (shellLines || sameJob()))
            {
                target->sendText(QString(QLatin1Char('\r')));
                // Don't erase a replacement or discard a pending Redo.
                auto *doc = cursor.document();
                if (cursor.position() > cursor.anchor() && !(doc->isModified() && doc->isRedoAvailable())
                    && cursor.selection().toPlainText() == draft)
                    cursor.removeSelectedText();
            }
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
}

void ComposeInput::transferToTerminal()
{
    if (m_editor->isHidden() || m_submitInProgress) return;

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
        if (text.contains(QLatin1Char('\n')))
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
    if (m_submitInProgress) return;

    TermWidgetImpl *impl = currentImpl();
    if (impl == nullptr) return;

    const QString source = impl->selectedTextForCopy();
    if (source.isEmpty())
    {
        if (!m_editor->isHidden()) m_editor->setFocus(Qt::OtherFocusReason);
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
        if (!m_editor->isHidden()) m_editor->setFocus(Qt::OtherFocusReason);
        return false;
    }

    setRawInputMode(false);
    m_editor->insertPlainText(source);
    return true;
}

void ComposeInput::onHostLayoutChanged()
{
    const bool rewrap = m_container->width() != m_editor->width();
    positionComposeEditor();
    if (rewrap) updateHeight();
    else applyCurrentTerminalOffset();
}

void ComposeInput::positionComposeEditor()
{
    const int height = m_editor->height();
    m_editor->setGeometry(0, std::max(0, m_container->height() - height), m_container->width(), height);
    m_editor->raise();
}

void ComposeInput::applyCurrentTerminalOffset()
{
    auto *holder = m_tabulator->terminalHolder();
    if (!holder) return;
    for (auto *term : holder->findChildren<TermWidget*>())
    {
        auto *impl = term->impl();
        const int bottom = impl->mapTo(m_container, QPoint(0, impl->height())).y();
        const int inset = m_editor->isHidden() ? 0 : std::max(0, bottom - m_editor->y());
        // Reserve only the first row in bottom panes. Draft growth must not resize the PTY.
        const bool bottomPane = !m_editor->isHidden() && bottom > m_container->height() - m_editorBaselineHeight;
        impl->setRenderBottomReserve(bottomPane ? m_terminalBottomReserve : 0);
        impl->setRenderTopOffset(bottomPane ? std::min(0, m_editorBaselineHeight - m_editor->height()) : -inset);
        impl->setSearchBarBottomInset(inset);
    }
}
