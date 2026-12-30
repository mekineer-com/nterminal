#ifndef COMPOSE_H
#define COMPOSE_H

#include <functional>

#include <QObject>

class QPlainTextEdit;
class QAction;
class QMenu;
class QWidget;
class TabWidget;
class TermWidgetImpl;

class ComposeInput : public QObject
{
    Q_OBJECT

public:
    ComposeInput(QWidget *container, TabWidget *tabulator, QObject *parent = nullptr);

    static bool isActive();
    QPlainTextEdit *editor() { return m_editor; }

    void updateHeight();
    void setRawInputMode(bool raw);
    void send();
    void transferToTerminal();
    void transferFromTerminal();
    void focusTerminal();
    void onHostLayoutChanged();

    TermWidgetImpl *currentImpl();
    enum class Cli { Claude, Codex, Unknown };
    static Cli detectCli(TermWidgetImpl *impl);
    static void addInterrupt(QMenu *menu, TermWidgetImpl *term, QAction *before = nullptr);

signals:
    void helpRequested();

private:
    void addEditorActions(QMenu *menu);
    bool insertSelection(QString source);
    QString normalizeSelection(const QString &text) const;
    void positionComposeEditor();
    void applyCurrentTerminalOffset();
    int currentComposeOffset() const;

    QWidget *m_container = nullptr;
    TabWidget *m_tabulator;
    QPlainTextEdit *m_editor = nullptr;
    int m_editorHeight = 0;
    int m_editorBaselineHeight = 0;
    int m_terminalBottomReserve = 0;
    bool m_rawMode = false;
    bool m_submitInProgress = false;
    int m_removalStep = 0;
};

#endif
