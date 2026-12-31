#include "appselection.h"
#include "compose.h"
#include "properties.h"
#include "qterminalutils.h"
#include "termwidget.h"

#include <QApplication>
#include <QClipboard>
#include <QDrag>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <utility>

#if defined(HAVE_XCB_RES) && QT_CONFIG(xcb)
#include <xcb/res.h>
#include <unistd.h>

// Local Codex writes the X11 clipboard instead of sending OSC 52. A different
// window can copy while we wait, so a clipboard notification alone isn't enough.
static int clipboardOwner()
{
    auto *x11 = qApp->nativeInterface<QNativeInterface::QX11Application>();
    if (!x11) return 0;
    auto *c = x11->connection();
    auto *atom = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, 9, "CLIPBOARD"), nullptr);
    if (!atom) return 0;
    auto *owner = xcb_get_selection_owner_reply(c, xcb_get_selection_owner(c, atom->atom), nullptr);
    free(atom);
    if (!owner) return 0;
    xcb_res_client_id_spec_t spec{owner->owner, XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID};
    free(owner);
    if (!spec.client) return 0;
    auto *reply = xcb_res_query_client_ids_reply(c, xcb_res_query_client_ids(c, 1, &spec), nullptr);
    if (!reply) return 0;
    auto it = xcb_res_query_client_ids_ids_iterator(reply);
    const int pid = it.rem && xcb_res_client_id_value_value_length(it.data)
        ? *xcb_res_client_id_value_value(it.data) : 0;
    free(reply);
    return pid;
}
#endif

AppSelection::AppSelection(TermWidgetImpl *terminal) : term(terminal)
{
    term->focusProxy()->installEventFilter(this);
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, this, [this] { deliver({}); });
    connect(term, &QTermWidget::receivedData, this, &AppSelection::receiveOutput);
    connect(term, &QTermWidget::termKeyPressed, this, [this](QKeyEvent *key) {
        // A paste clears the highlight in Codex but leaves it draggable in Claude.
        if (first >= 0 && key->key() == 0 && ComposeInput::detectCli(term) == ComposeInput::Cli::Codex)
            forgetRange();
    });
}

void AppSelection::forgetRange()
{
    first = last = -1;
}

void AppSelection::cancelTransfer()
{
    if (!pending) return; // A queued clipboard Copy has no insertion callback.
    pending = {};
    retry = false;
}

static ComposeInput::Cli selectionApp(TermWidgetImpl *term)
{
    if (!Properties::Instance()->appSelection || !term->mouseReportingEnabled())
        return ComposeInput::Cli::Unknown;
    return ComposeInput::detectCli(term);
}

bool AppSelection::eventFilter(QObject *view, QEvent *event)
{
    // Claude auto-copies a new highlight. Drain that reply without inserting it
    // for an earlier empty transfer. An explicit clipboard Copy still stands.
    if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick)
        && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
        cancelTransfer();

    switch (event->type())
    {
    case QEvent::KeyPress:
        if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Control
            || static_cast<QKeyEvent *>(event)->key() == Qt::Key_Shift)
            return false;
        [[fallthrough]];
    case QEvent::Wheel:
    case QEvent::Resize:
    case QEvent::Hide:
    case QEvent::MouseButtonDblClick:
        // If a pickup consumed the press, it must also consume its release.
        cancelTransfer();
        forgetRange();
        return false;
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseMove:
        break;
    default:
        return false;
    }

    auto *mouse = static_cast<QMouseEvent *>(event);
    // Qt opens our context menu. Forwarding the same click can make Codex
    // copy and clear its selection before the user chooses Copy Selection.
    if (mouse->button() == Qt::RightButton && selectionApp(term) != ComposeInput::Cli::Unknown)
        return true;
    if (event->type() == QEvent::MouseButtonPress)
    {
        pickingUp = false;
        const int cell = term->reportedMouseCell(mouse->position());
        if (cell < 0 || mouse->button() != Qt::LeftButton || mouse->modifiers() != Qt::NoModifier
            || !Properties::Instance()->appSelection)
        {
            forgetRange();
            return false;
        }

        const int pid = term->getForegroundProcessId();
        if (first >= 0 && last >= 0 && pid == foreground
            && cell >= qMin(first, last) && cell <= qMax(first, last))
        {
            press = mouse->position();
            pickingUp = true;
            return true;
        }
        forgetRange();
        if (pid > 0 && ComposeInput::detectCli(term) != ComposeInput::Cli::Unknown)
        {
            foreground = pid;
            first = cell;
        }
        return false;
    }

    if (pickingUp)
    {
        if (event->type() == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton)
        {
            // A click without a drag still belongs to the app.
            pickingUp = false;
            const bool click = last >= 0;
            forgetRange();
            if (!click) return true;
            QMouseEvent down(QEvent::MouseButtonPress, press, mouse->globalPosition(),
                             Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(view, &down);
            return false;
        }
        if (last >= 0 && (mouse->position() - press).manhattanLength() >= QApplication::startDragDistance())
        {
            if (!copy([this](const QString &text) { drag(text); })) forgetRange();
        }
        return true;
    }
    if (first >= 0 && mouse->button() == Qt::LeftButton && event->type() == QEvent::MouseButtonRelease)
    {
        // A grabbed release outside the view still reaches the app at the edge.
        const QRect bounds = term->focusProxy()->rect();
        last = term->reportedMouseCell(QPoint(qBound(0, mouse->pos().x(), bounds.right()),
                                              qBound(0, mouse->pos().y(), bounds.bottom())));
        if (first == last || last < 0) forgetRange();
    }
    return false;
}

bool AppSelection::copy(std::function<void(const QString &)> receive)
{
    if (!term->selectedTextForCopy().isEmpty()) return false;
    const int pid = term->getForegroundProcessId();
    if (pid <= 0 || (pickingUp && pid != foreground)) return false;
    const auto cli = selectionApp(term);
    if (cli == ComposeInput::Cli::Unknown) return false;
    if (timeout.isActive())
    {
        // Replies carry no request ID. Drain an abandoned transfer before
        // asking for the new highlight, or its old text could be inserted.
        if (pending || clipboardOnly || retry || pid != foreground) return false;
        retry = true;
        pending = std::move(receive);
        forgetRange();
        return true;
    }
    foreground = pid;
    forgetRange();
    clipboardOnly = !receive;
    pending = std::move(receive);
    timeout.start(750);
#if defined(HAVE_XCB_RES) && QT_CONFIG(xcb)
    if (cli == ComposeInput::Cli::Codex)
    {
        clipboardChange = connect(qApp->clipboard(), &QClipboard::dataChanged, this,
                                  [this, group = foreground] {
            const int owner = clipboardOwner();
            // The account launcher, not Codex, can lead the foreground group.
            if (owner <= 0 || getpgid(owner) != group) return;
            if (owner != group && executableName(QStringLiteral("/proc/%1/").arg(owner)) != "codex") return;
            if (!pending) return deliver({});
            const QString text = qApp->clipboard()->text();
            if (owner == clipboardOwner()) deliver(text);
        });
    }
#endif
    // Codex treats Ctrl+Shift+C as Quit if the highlight is gone. Use Ctrl+Insert.
    term->sendText(cli == ComposeInput::Cli::Codex ? QStringLiteral("\033[2;5~")
                                                  : QStringLiteral("\033[99;6u"));
    return true;
}

void AppSelection::receiveOutput(const QString &data)
{
    if (!timeout.isActive()) return;
    // OSC 52 may span PTY reads. Ignore unrelated output and incomplete frames.
    const QString prefix = QStringLiteral("\033]52;c;");
    output += data;
    const auto start = output.indexOf(prefix);
    if (start < 0)
    {
        output = output.right(prefix.size() - 1);
        return;
    }
    const auto body = start + prefix.size();
    const auto end = output.indexOf(QLatin1Char('\a'), body);
    if (end < 0) return;
    const auto text = QByteArray::fromBase64(output.mid(body, end - body).toLatin1(),
                                             QByteArray::AbortOnBase64DecodingErrors);
    deliver(QString::fromUtf8(text));
}

void AppSelection::deliver(const QString &text)
{
    // A delayed reply and Claude's auto-copy can arrive back-to-back.
    // Wait out the original window before issuing the queued request.
    output.clear();
    if (retry && timeout.isActive()) return;
    auto receive = std::move(pending);
    timeout.stop();
    disconnect(clipboardChange);
    const bool again = std::exchange(retry, false);
    if (term->getForegroundProcessId() != foreground) return;
    if (again)
    {
        copy(std::move(receive));
        return;
    }
    if (text.isEmpty()) return;
    if (clipboardOnly) qApp->clipboard()->setText(text);
    else if (receive) receive(text);
}

void AppSelection::drag(const QString &text)
{
    // Start Qt's nested drag loop after returning from the PTY read.
    QTimer::singleShot(0, this, [this, text] {
        if (!pickingUp || !(QApplication::mouseButtons() & Qt::LeftButton)) return;
        pickingUp = false;
        auto *transfer = new QDrag(term);
        auto *data = new QMimeData;
        data->setText(text);
        transfer->setMimeData(data);
        const auto cancel = connect(this, &QObject::destroyed, transfer, &QDrag::cancel);
        transfer->exec(Qt::CopyAction);
        QObject::disconnect(cancel);
    });
}
