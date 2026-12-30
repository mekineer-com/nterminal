#pragma once

#include <QPointF>
#include <QTimer>
#include <functional>

class TermWidgetImpl;

// A fullscreen app paints its own selection. Only that app knows its text.
class AppSelection : public QObject
{
public:
    explicit AppSelection(TermWidgetImpl *terminal);
    bool copy(std::function<void(const QString &)> receive = {});
    void cancelTransfer();
    void forgetRange();

private:
    bool eventFilter(QObject *, QEvent *) override;
    void receiveOutput(const QString &data);
    void deliver(const QString &text);
    void drag(const QString &text);

    TermWidgetImpl *term;
    int foreground = -1;
    int first = -1;
    int last = -1;
    QPointF press;
    bool pickingUp = false;
    bool clipboardOnly = false;
    bool retry = false;
    QTimer timeout;
    QString output;
    std::function<void(const QString &)> pending;
    QMetaObject::Connection clipboardChange;
};
