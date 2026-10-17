#include "compose.h"

#include <QPlainTextEdit>
#include <QShortcut>
#include <QTimer>
#include <QTextOption>
#include <QTextDocument>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QMetaObject>
#include <QScrollBar>
#include <QRegularExpression>
#include <QFile>
#include <QPointer>
#include <QApplication>
#include <QDrag>
#include <QMimeData>
#include <QMenu>
#include <QAction>
#include <QScopedValueRollback>
#include <cmath>
#include <algorithm>
#include <limits>
#include <utility>

#include "tabwidget.h"
#include "termwidgetholder.h"
#include "termwidget.h"
#include "qterminalutils.h"

namespace {

class ComposeEditor : public QPlainTextEdit
{
public:
    ComposeEditor(QWidget *parent, std::function<QString(const QString &)> cleanup)
        : QPlainTextEdit(parent), m_cleanup(std::move(cleanup)) {}

protected:
    void insertFromMimeData(const QMimeData *source) override
    {
        if (m_dropping)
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
            }
        }
    }

    void dropEvent(QDropEvent *event) override
    {
        QScopedValueRollback<bool> dropping(m_dropping, true);
        QPlainTextEdit::dropEvent(event);
    }

private:
    std::function<QString(const QString &)> m_cleanup;
    bool m_dropping = false;
};

QString readProcCmdline(int pid)
{
    if (pid <= 0)
    {
        return QString();
    }

    QFile file(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!file.open(QIODevice::ReadOnly))
    {
        return QString();
    }

    QByteArray raw = file.readAll();
    if (raw.isEmpty())
    {
        return QString();
    }

    raw.replace('\0', ' ');
    return QString::fromLocal8Bit(raw).trimmed();
}

} // namespace

ComposeInput::ComposeInput(QWidget *container, TabWidget *tabulator, QObject *parent)
    : QObject(parent),
      m_container(container),
      m_tabulator(tabulator)
{
    m_active = qEnvironmentVariableIsSet("NTERMINAL_COMPOSE")
        || QCoreApplication::applicationName().toLower().contains(QStringLiteral("nterminal"));
    if (!m_active)
    {
        return;
    }

    m_editor = new ComposeEditor(container, [this](const QString &text) {
        return normalizeSelection(text);
    });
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

    m_editor->viewport()->installEventFilter(this);

    m_editor->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_editor, &QPlainTextEdit::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu *menu = m_editor->createStandardContextMenu();
        menu->addSeparator();
        QAction *cleanup = menu->addAction(tr("Clean up spacing"), m_editor, [this]() {
            QTextCursor cursor = m_editor->textCursor();
            if (!cursor.hasSelection()) cursor.select(QTextCursor::Document);
            const QString original = composeTransferText(cursor);
            const QString cleaned = normalizeSelection(original);
            if (cleaned == original) return;
            cursor.beginEditBlock();
            cursor.insertText(cleaned);
            cursor.endEditBlock();
            m_editor->setTextCursor(cursor);
        });
        cleanup->setEnabled(!m_editor->isReadOnly() && !m_editor->document()->isEmpty());
        menu->exec(m_editor->mapToGlobal(pos));
        delete menu;
    });

    if (QAbstractTextDocumentLayout *layout = m_editor->document()->documentLayout())
    {
        connect(layout, &QAbstractTextDocumentLayout::documentSizeChanged, this, [this](const QSizeF &) {
            QMetaObject::invokeMethod(this, &ComposeInput::updateHeight, Qt::QueuedConnection);
        });
    }

    auto *sendReturn = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), m_editor);
    sendReturn->setContext(Qt::WidgetWithChildrenShortcut);
    connect(sendReturn, &QShortcut::activated, this, &ComposeInput::send);
    auto *sendEnter = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Enter), m_editor);
    sendEnter->setContext(Qt::WidgetWithChildrenShortcut);
    connect(sendEnter, &QShortcut::activated, this, &ComposeInput::send);

    updateHeight();
    onHostLayoutChanged();
    setRawInputMode(false);
}

TermWidgetImpl *ComposeInput::currentImpl()
{
    TermWidgetHolder *h = m_tabulator->terminalHolder();
    if (h == nullptr) return nullptr;
    TermWidget *t = h->currentTerminal();
    return t != nullptr ? t->impl() : nullptr;
}

TermWidget *ComposeInput::currentTermWidget()
{
    TermWidgetHolder *h = m_tabulator->terminalHolder();
    return h != nullptr ? h->currentTerminal() : nullptr;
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
        positionComposeEditor();
        applyCurrentTerminalOffset();
        m_editor->setFocus(Qt::OtherFocusReason);
    }
}

bool ComposeInput::eventFilter(QObject *watched, QEvent *event)
{
    if (m_editor == nullptr || watched != m_editor->viewport())
    {
        return false;
    }

    if (event->type() == QEvent::MouseButtonPress)
    {
        const auto *me = static_cast<QMouseEvent*>(event);
        const QTextCursor selection = m_editor->textCursor();
        const int position = m_editor->cursorForPosition(me->position().toPoint()).position();
        m_composeDragCandidate = me->button() == Qt::LeftButton
            && selection.hasSelection()
            && position >= selection.selectionStart()
            && position < selection.selectionEnd();
        m_composeDragStart = me->position().toPoint();
    }
    else if (event->type() == QEvent::MouseButtonRelease)
    {
        m_composeDragCandidate = false;
    }
    else if (event->type() == QEvent::MouseMove)
    {
        auto *me = static_cast<QMouseEvent*>(event);
        if (m_composeDragCandidate && (me->buttons() & Qt::LeftButton)
            && (me->position().toPoint() - m_composeDragStart).manhattanLength()
                >= QApplication::startDragDistance())
        {
            m_composeDragCandidate = false;
            auto *mimeData = new QMimeData;
            QString draggedText = m_editor->textCursor().selectedText();
            draggedText.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            draggedText.replace(QChar::LineSeparator, QLatin1Char('\n'));
            mimeData->setText(draggedText);
            QDrag drag(m_editor->viewport());
            drag.setMimeData(mimeData);
            drag.exec(Qt::CopyAction | Qt::MoveAction, Qt::MoveAction);
            return true;
        }

        if (m_editor->isVisible() && (me->buttons() & Qt::LeftButton))
        {
            const QRect r = m_editor->viewport()->rect();
            if (!r.contains(me->position().toPoint()))
            {
                return true;
            }
        }
    }
    return false;
}

ComposeInput::Cli ComposeInput::detectCli(TermWidgetImpl *impl)
{
    if (impl == nullptr)
    {
        return Cli::Unknown;
    }

    const int foregroundPid = impl->getForegroundProcessId();
    const int shellPid = impl->getShellPID();

    const QStringList candidates = {
        readProcCmdline(foregroundPid),
        readProcCmdline(shellPid)
    };

    for (const QString &candidate : candidates)
    {
        if (candidate.isEmpty())
        {
            continue;
        }

        const QString cmd = candidate.toLower();
        if (cmd.contains(QStringLiteral("claude")))
        {
            return Cli::Claude;
        }
        if (cmd.contains(QStringLiteral("codex")))
        {
            return Cli::Codex;
        }
        if (cmd.contains(QStringLiteral("gemini")))
        {
            return Cli::Gemini;
        }
    }

    return Cli::Unknown;
}

void ComposeInput::sendCtrlKey(TermWidgetImpl *impl, int key)
{
    if (impl == nullptr) return;
    QKeyEvent press(QEvent::KeyPress, key, Qt::ControlModifier, QString());
    QKeyEvent release(QEvent::KeyRelease, key, Qt::ControlModifier, QString());
    impl->sendKeyEvent(&press);
    impl->sendKeyEvent(&release);
}

void ComposeInput::sendKey(TermWidgetImpl *impl, int key)
{
    if (impl == nullptr) return;
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier, QString());
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier, QString());
    impl->sendKeyEvent(&press);
    impl->sendKeyEvent(&release);
}

void ComposeInput::clearTerminalInput(TermWidgetImpl *impl)
{
    if (impl == nullptr) return;

    const Cli cli = detectCli(impl);

    if (cli == Cli::Gemini)
    {
        constexpr int kDownPasses = 8;
        for (int i = 0; i < kDownPasses; ++i)
        {
            sendKey(impl, Qt::Key_Down);
        }
        impl->sendText(QString(QChar(0x05)));
        constexpr int kPasses = 8;
        for (int i = 0; i < kPasses; ++i)
        {
            impl->sendText(QString(QChar(0x15)));
            sendKey(impl, Qt::Key_Backspace);
        }
        return;
    }

    constexpr int kPasses = 8;
    for (int i = 0; i < kPasses; ++i)
    {
        sendCtrlKey(impl, Qt::Key_K);
        sendCtrlKey(impl, Qt::Key_U);
    }
}

void ComposeInput::clearClaudeTerminalInput(TermWidgetImpl *impl, const std::function<void()> &afterClear)
{
    constexpr int kPasses = 8;
    constexpr int kPassIntervalMs = 25;
    QPointer<TermWidgetImpl> target(impl);

    // Claude batches burst input; pacing lets each multiline edit take effect.
    for (int i = 0; i < kPasses; ++i)
    {
        QTimer::singleShot(i * kPassIntervalMs, this, [target]() {
            TermWidgetImpl *current = target.data();
            if (current == nullptr) return;
            sendCtrlKey(current, Qt::Key_K);
            sendCtrlKey(current, Qt::Key_U);
        });
    }
    QTimer::singleShot(kPasses * kPassIntervalMs, this, [afterClear]() {
        afterClear();
    });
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

    // Strip QTermWidget's soft-wrap indentation (2 leading spaces on
    // continuation lines) when first line is unindented.
    QStringList lines = cleaned.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
    if (lines.size() > 1)
    {
        const QString &first = lines.at(0);
        const bool firstIndented = first.startsWith(QLatin1Char(' ')) || first.startsWith(QLatin1Char('\t'));

        int minContinuationIndent = std::numeric_limits<int>::max();
        bool sawContinuation = false;
        bool allContinuationHaveIndent = true;

        for (int i = 1; i < lines.size(); ++i)
        {
            const QString &line = lines.at(i);
            if (line.isEmpty()) continue;

            sawContinuation = true;
            int spaces = 0;
            while (spaces < line.size() && line.at(spaces) == QLatin1Char(' '))
            {
                ++spaces;
            }
            if (spaces == 0)
            {
                allContinuationHaveIndent = false;
                break;
            }
            minContinuationIndent = std::min(minContinuationIndent, spaces);
        }

        if (!firstIndented && sawContinuation && allContinuationHaveIndent && minContinuationIndent >= 2)
        {
            for (int i = 1; i < lines.size(); ++i)
            {
                QString &line = lines[i];
                int toRemove = 0;
                while (toRemove < 2 && toRemove < line.size() && line.at(toRemove) == QLatin1Char(' '))
                {
                    ++toRemove;
                }
                if (toRemove > 0)
                {
                    line.remove(0, toRemove);
                }
            }
            cleaned = lines.join(QLatin1Char('\n'));
        }
    }

    return cleaned;
}

void ComposeInput::send()
{
    if (m_editor == nullptr) return;
    if (m_submitInProgress) return;

    QString text = m_editor->toPlainText();
    if (text.trimmed().isEmpty()) return;

    TermWidgetImpl *impl = currentImpl();
    if (impl == nullptr) return;

    const Cli cli = detectCli(impl);
    // Ctrl+Enter inserts a newline before the shortcut fires; strip only the trailing one.
    if (text.endsWith(QStringLiteral("\r\n")))
    {
        text.chop(2);
    }
    else if (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char('\r')))
    {
        text.chop(1);
    }

    m_submitInProgress = true;
    auto finish = [this]() { m_submitInProgress = false; };
    QPointer<TermWidgetImpl> target(impl);

    if (cli == Cli::Claude)
    {
        constexpr int kClaudeSubmitAfterTextDelayMs = 120;

        clearClaudeTerminalInput(impl, [this, text, target, finish]() {
            TermWidgetImpl *i = target.data();
            if (i == nullptr) { finish(); return; }
            i->sendText(text);
            QTimer::singleShot(kClaudeSubmitAfterTextDelayMs, this, [target, finish]() {
                TermWidgetImpl *i2 = target.data();
                if (i2 != nullptr) i2->sendText(QString(QLatin1Char('\r')));
                finish();
            });
        });
    }
    else if (cli == Cli::Gemini)
    {
        clearTerminalInput(impl);
        // 200ms for clear to settle, then '?' fires help menu (dc11ca6).
        QTimer::singleShot(200, this, [this, text, target, finish]() {
            TermWidgetImpl *i = target.data();
            if (i == nullptr) { finish(); return; }
            i->sendText(QStringLiteral("?"));
            QTimer::singleShot(100, this, [this, text, target, finish]() {
                TermWidgetImpl *i2 = target.data();
                if (i2 == nullptr) { finish(); return; }
                i2->sendText(text);
                QTimer::singleShot(200, this, [this, target, finish]() {
                    TermWidgetImpl *i3 = target.data();
                    if (i3 != nullptr) i3->sendText(QString(QLatin1Char('\r')));
                    finish();
                });
            });
        });
    }
    else if (cli == Cli::Codex)
    {
        clearTerminalInput(impl);
        // Explicit paste completion clears Codex's burst Enter suppression.
        impl->sendText(QStringLiteral("\x1b[200~") + text + QStringLiteral("\x1b[201~"));
        QTimer::singleShot(100, this, [target, finish]() {
            TermWidgetImpl *i = target.data();
            if (i != nullptr) i->sendText(QString(QLatin1Char('\r')));
            finish();
        });
    }
    else
    {
        clearTerminalInput(impl);
        // sendText("\r") not sendKey(Return) — avoids extra Enter in readline (0c1201c).
        impl->sendText(text);
        QTimer::singleShot(100, this, [target, finish]() {
            TermWidgetImpl *i = target.data();
            if (i != nullptr) i->sendText(QString(QLatin1Char('\r')));
            finish();
        });
    }

    m_editor->clear();
    updateHeight();

    if (m_rawMode)
    {
        focusTerminal();
    }
    else
    {
        m_editor->setFocus(Qt::OtherFocusReason);
    }
}

void ComposeInput::transferToTerminal()
{
    if (m_editor == nullptr) return;

    const QTextCursor cursor = m_editor->textCursor();
    QString text = composeTransferText(cursor);
    if (text.isEmpty())
    {
        focusTerminal();
        return;
    }

    if (!cursor.hasSelection())
    {
        if (text.endsWith(QStringLiteral("\r\n"))) text.chop(2);
        else if (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char('\r'))) text.chop(1);
    }

    TermWidgetImpl *impl = currentImpl();
    if (impl == nullptr) return;

    const Cli cli = detectCli(impl);
    QPointer<TermWidgetImpl> target(impl);

    if (cli == Cli::Claude)
    {
        clearClaudeTerminalInput(impl, [this, text, target]() {
            TermWidgetImpl *i = target.data();
            if (i == nullptr) return;
            i->sendText(QStringLiteral("\x1b[200~") + text + QStringLiteral("\x1b[201~"));
            focusTerminal();
        });
    }
    else if (cli == Cli::Gemini)
    {
        clearTerminalInput(impl);
        impl->sendText(QStringLiteral("?"));
        QTimer::singleShot(100, this, [this, text, target]() {
            TermWidgetImpl *i = target.data();
            if (i == nullptr) return;
            i->sendText(text);
            focusTerminal();
        });
    }
    else
    {
        clearTerminalInput(impl);
        impl->sendText(text);
        focusTerminal();
    }
}

void ComposeInput::transferFromTerminal()
{
    if (m_editor == nullptr) return;

    TermWidget *term = currentTermWidget();
    if (term == nullptr) return;
    TermWidgetImpl *impl = term->impl();
    if (impl == nullptr) return;

    QString source = impl->selectedText(true);

    const QString normalized = normalizeSelection(source);
    if (normalized.isEmpty())
    {
        m_editor->setFocus(Qt::OtherFocusReason);
        return;
    }

    setRawInputMode(false);
    m_editor->setFocus(Qt::OtherFocusReason);
    m_editor->insertPlainText(normalized);
    QMetaObject::invokeMethod(this, &ComposeInput::updateHeight, Qt::QueuedConnection);
}

void ComposeInput::onHostLayoutChanged()
{
    if (m_editor == nullptr)
    {
        return;
    }

    positionComposeEditor();
    applyCurrentTerminalOffset();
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
