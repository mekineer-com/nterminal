#include "appselection.h"
#include "compose.h"
#include "properties.h"
#include "termwidget.h"

#include <QApplication>
#include <QClipboard>
#include <QDrag>
#include <QFileInfo>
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
}

void AppSelection::cancel()
{
    first = last = -1;
    // A cancelled request can still reply. Drain it before allowing another.
    pending = {};
}

static ComposeInput::Cli selectionApp(TermWidgetImpl *term)
{
    if (!Properties::Instance()->appSelection || !term->mouseReportingEnabled()
        || !term->selectedTextForCopy().isEmpty())
        return ComposeInput::Cli::Unknown;
    return ComposeInput::detectCli(term);
}

bool AppSelection::eventFilter(QObject *view, QEvent *event)
{
    switch (event->type())
    {
    case QEvent::Wheel:
        first = last = -1;
        return false;
    case QEvent::KeyPress:
        if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Control
            || static_cast<QKeyEvent *>(event)->key() == Qt::Key_Shift)
            return false;
        [[fallthrough]];
    case QEvent::Resize:
    case QEvent::Hide:
    case QEvent::MouseButtonDblClick:
        cancel();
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
            cancel();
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
        cancel();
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
            cancel();
            if (!click) return true;
            QMouseEvent down(QEvent::MouseButtonPress, press, mouse->globalPosition(),
                             Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(view, &down);
            return false;
        }
        if (last >= 0 && (mouse->position() - press).manhattanLength() >= QApplication::startDragDistance())
        {
            if (!copy([this](const QString &text) { drag(text); })) cancel();
        }
        return true;
    }
    if (first >= 0 && mouse->button() == Qt::LeftButton && event->type() == QEvent::MouseButtonRelease)
    {
        last = term->reportedMouseCell(mouse->position());
        if (first == last || last < 0) cancel();
    }
    return false;
}

bool AppSelection::copy(std::function<void(const QString &)> receive)
{
    if (timeout.isActive()) return false;
    const int pid = term->getForegroundProcessId();
    if (pid <= 0 || (pickingUp && pid != foreground)) return false;
    const auto cli = selectionApp(term);
    if (cli == ComposeInput::Cli::Unknown) return false;
    foreground = pid;
    first = last = -1;
    timeout.start(750);
#if defined(HAVE_XCB_RES) && QT_CONFIG(xcb)
    if (cli == ComposeInput::Cli::Codex)
    {
        clipboardChange = connect(qApp->clipboard(), &QClipboard::dataChanged, this,
                                  [this, needText = bool(receive), group = foreground] {
            const int owner = clipboardOwner();
            // The account launcher, not Codex, can lead the foreground group.
            if (owner <= 0 || getpgid(owner) != group) return;
            if (owner != group && !QFileInfo(QStringLiteral("/proc/%1/exe").arg(owner))
                    .symLinkTarget().endsWith(QStringLiteral("/codex"))) return;
            if (!pending || !needText) return deliver({});
            const QString text = qApp->clipboard()->text();
            if (owner == clipboardOwner()) deliver(text);
        });
    }
#endif
    pending = receive ? std::move(receive) : [](const QString &text) { qApp->clipboard()->setText(text); };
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
    auto receive = std::move(pending);
    timeout.stop();
    disconnect(clipboardChange);
    output.clear();
    if (receive && !text.isEmpty() && term->getForegroundProcessId() == foreground)
        receive(text);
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
        transfer->exec(Qt::CopyAction);
    });
}
