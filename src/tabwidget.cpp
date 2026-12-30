/***************************************************************************
 *   Copyright (C) 2006 by Vladimir Kuznetsov                              *
 *   vovanec@gmail.com                                                     *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>. *
 ***************************************************************************/

#include <QTabBar>
#include <QClipboard>
#include <QInputDialog>
#include <QLineEdit>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QColorDialog>
#include <QMouseEvent>
#include <QMenu>
#include <QMessageBox>
#include <QTimer>

#include "mainwindow.h"
#include "termwidgetholder.h"
#include "tabbar.h"
#include "tabwidget.h"
#include "config.h"
#include "properties.h"
#include "qterminalapp.h"
#include "tab-switcher.h"


#define TAB_INDEX_PROPERTY "tab_index"
#define TAB_SYSTEM_TITLE_PROPERTY "system_title" // Store the system title when a custom one was set

TabWidget::TabWidget(QWidget* parent) : QTabWidget(parent), tabNumerator(0), mTabBar(new TabBar(this)), mSwitcher(new TabSwitcher(this))
{
    // Insert our own tab bar which overrides tab width and eliding
    setTabBar(mTabBar);

    setFocusPolicy(Qt::NoFocus);

    /* On Mac OS X this will look similar to
     * the tabs in Safari or Leopard's Terminal.app .
     * I love this!
     */
    setDocumentMode(true);

    tabBar()->setUsesScrollButtons(true);

    setMovable(true);
    setUsesScrollButtons(true);

    tabBar()->installEventFilter(this);

    connect(this, &TabWidget::tabCloseRequested, this, [this](int indx) {
        removeTab(indx, true);
    });
    connect(tabBar(), &QTabBar::tabMoved, this, &TabWidget::updateTabIndices);
    connect(this, &TabWidget::tabRenameRequested, this, &TabWidget::renameSession);
    connect(this, &TabWidget::tabTitleColorChangeRequested, this, &TabWidget::setTitleColor);
    connect(mSwitcher.data(), &TabSwitcher::activateTab, this, &TabWidget::switchTab);
    connect(this, &TabWidget::currentChanged, this, &TabWidget::onCurrentChanged);
}

TabWidget::~TabWidget()
{
    QObject::disconnect(mFocusConnection);
}

TermWidgetHolder * TabWidget::terminalHolder()
{
    return qobject_cast<TermWidgetHolder*>(widget(currentIndex()));
}


int TabWidget::addNewTab(TerminalConfig config)
{
    tabNumerator++;
    QString label = QString(tr("Shell No. %1")).arg(tabNumerator);

    TermWidgetHolder *ch = terminalHolder();
    if (ch && ch->currentTerminal() && ch->currentTerminal()->impl())
        config.provideCurrentDirectory(ch->currentTerminal()->impl()->workingDirectory());

    TermWidgetHolder *console = new TermWidgetHolder(config, this);
    console->setWindowTitle(label);
    connect(console, &TermWidgetHolder::finished, this, &TabWidget::removeFinished);
    connect(console, &TermWidgetHolder::lastTerminalClosed, this, &TabWidget::removeFinished);
    connect(console, &TermWidgetHolder::termTitleChanged, this, &TabWidget::onTermTitleChanged);
    connect(this, &QTabWidget::currentChanged, this, &TabWidget::currentTitleChanged);

    const int newIndex = (Properties::Instance()->m_openNewTabRightToActiveTab ? currentIndex() + 1 : count());
    const int index = insertTab(newIndex, console, label);

    console->setProperty(TAB_SYSTEM_TITLE_PROPERTY, QVariant()); // = no custom title
    updateTabIndices();
    switchTab(index);
    console->setInitialFocus();

    showHideTabBar();

    return index;
}

void TabWidget::switchLeftSubterminal()
{
    if (auto *holder = terminalHolder())
        holder->directionalNavigation(NavigationDirection::Left);
}

void TabWidget::switchRightSubterminal()
{
    if (auto *holder = terminalHolder())
        holder->directionalNavigation(NavigationDirection::Right);
}

void TabWidget::switchTopSubterminal() {
    if (auto *holder = terminalHolder())
        holder->directionalNavigation(NavigationDirection::Top);
}

void TabWidget::switchBottomSubterminal() {
    if (auto *holder = terminalHolder())
        holder->directionalNavigation(NavigationDirection::Bottom);
}

void TabWidget::splitHorizontally()
{
    if (auto *holder = terminalHolder())
    {
        holder->splitHorizontal(holder->currentTerminal());
    }
    if (auto *win = findParent<MainWindow>(this))
        win->updateDisabledActions();
}

void TabWidget::splitVertically()
{
    if (auto *holder = terminalHolder())
    {
        holder->splitVertical(holder->currentTerminal());
    }
    if (auto *win = findParent<MainWindow>(this))
        win->updateDisabledActions();
}

void TabWidget::splitCollapse()
{
    auto win = findParent<MainWindow>(this);
    QPointer<TermWidgetHolder> holder = terminalHolder();
    if (holder == nullptr)
        return;

    QPointer<TermWidget> term = holder->currentTerminal();
    auto *impl = term ? term->impl() : nullptr;

    if (Properties::Instance()->askOnExit)
    {
        if (impl != nullptr)
        {
            if (impl->hasCommand() || impl->getForegroundProcessId() != impl->getShellPID())
            {
                if (win != nullptr && !win->closePrompt(tr("Close Subterminal"), tr("Are you sure you want to close this subterminal?")))
                {
                    return;
                }
            }
        }
    }

    if (!holder || !term) return;
    holder->splitCollapse(term);
    if (win != nullptr)
        win->updateDisabledActions();
}

void TabWidget::copySelection()
{
    auto *focus = window()->focusWidget();
    if (auto *editor = qobject_cast<QPlainTextEdit *>(focus); editor && editor->textCursor().hasSelection())
        editor->copy();
    else if (auto *line = qobject_cast<QLineEdit *>(focus); line && line->hasSelectedText())
        line->copy();
    else if (auto *holder = terminalHolder())
    {
        if (auto *term = holder->currentTerminal())
            term->impl()->copySelection();
    }
}

static void pasteIntoFocus(QWidget *focus, QClipboard::Mode mode)
{
    if (auto *editor = qobject_cast<QPlainTextEdit *>(focus))
    {
        if (editor->isReadOnly()) return;
        if (mode == QClipboard::Clipboard)
            editor->paste();
        else
        {
            // Qt's paste() only reads Clipboard. Use the same virtual hook for
            // PRIMARY so ComposeEditor still applies its incoming-text cleanup.
            struct PasteAccess : QPlainTextEdit { using QPlainTextEdit::insertFromMimeData; };
            const auto insert = &PasteAccess::insertFromMimeData;
            const auto *data = QGuiApplication::clipboard()->mimeData(mode);
            if (data && data->hasText()) (editor->*insert)(data);
        }
    }
    else if (auto *line = qobject_cast<QLineEdit *>(focus))
    {
        if (line->isReadOnly()) return;
        if (mode == QClipboard::Clipboard)
            line->paste();
        else
        {
            const QString text = QGuiApplication::clipboard()->text(mode);
            if (!text.isEmpty()) line->insert(text);
        }
    }
    else if (auto *term = findParent<TermWidgetImpl>(focus); term && term->focusProxy() == focus)
    {
        if (mode == QClipboard::Clipboard)
            term->pasteFromClipboard();
        else
            term->pasteSelection();
    }
}

void TabWidget::pasteClipboard()
{
    pasteIntoFocus(window()->focusWidget(), QClipboard::Clipboard);
}

void TabWidget::pasteSelection()
{
    pasteIntoFocus(window()->focusWidget(), QClipboard::Selection);
}

void TabWidget::zoomIn()
{
    if (auto *holder = terminalHolder())
    {
        if (auto *term = holder->currentTerminal())
        {
            if (auto *impl = term->impl())
                impl->zoomIn();
        }
    }
}

void TabWidget::zoomOut()
{
    if (auto *holder = terminalHolder())
    {
        if (auto *term = holder->currentTerminal())
        {
            if (auto *impl = term->impl())
                impl->zoomOut();
        }
    }
}

void TabWidget::zoomReset()
{
    if (auto *holder = terminalHolder())
    {
        if (auto *term = holder->currentTerminal())
        {
            if (auto *impl = term->impl())
                impl->zoomReset();
        }
    }
}

void TabWidget::updateTabIndices()
{
    for(int i = 0; i < count(); i++)
        widget(i)->setProperty(TAB_INDEX_PROPERTY, i);
}

void TabWidget::onTermTitleChanged(const QString& title, const QString& icon)
{
    TermWidgetHolder * console = qobject_cast<TermWidgetHolder*>(sender());
    /* Are we in the custom title mode ? */
    if (console->property(TAB_SYSTEM_TITLE_PROPERTY).isValid())
    {   /* Store the new system title to restore it when custom one will be stopped */
        console->setProperty(TAB_SYSTEM_TITLE_PROPERTY, title);
    }
    else
    {
        const int index = console->property(TAB_INDEX_PROPERTY).toInt();

        /* In xterm, the icon string maps to the X11 WM_ICON_NAME property.
         * Doing nothing here for several reasons:
         * 1. Few X11 window managers use that
         * 2. X11-only code is involved
         */
        Q_UNUSED(icon);

        setTabText(index, title);
        if (currentIndex() == index)
            emit currentTitleChanged(index);
    }
}

void TabWidget::renameSession(int index)
{
    QPointer<QWidget> tab = widget(index);
    bool ok = false;
    QString previous_text = tabText(index);
    QString text = QInputDialog::getText(this, tr("Tab name"),
                                        tr("New tab name:"), QLineEdit::Normal,
                                        previous_text, &ok).simplified();
    if (ok && tab && (index = indexOf(tab)) >= 0)
    {
        const QVariant system_title = widget(index)->property(TAB_SYSTEM_TITLE_PROPERTY);
        if (system_title.isValid()) /* Do we already have a custom title ? */
        {
            /* Stop custom title when text is empty or match the default system value */
            if (text.isEmpty() || text==system_title.toString())
            {
                /* Restore the stored title */
                setTabIcon(index, QIcon{});
                setTabText(index, system_title.toString());
                /* Reset the stored title memory */
                widget(index)->setProperty(TAB_SYSTEM_TITLE_PROPERTY, QVariant());
            }
            else
            {
                /* Set the custom text */
                setTabIcon(index, QIcon{});
                setTabText(index, text);
            }
        }
        else
        {
            /* Start custom title when text is no more the default value */
            if (!text.isEmpty() && text!=previous_text)
            {
                /* Store the title before we set the first custom value */
                widget(index)->setProperty(TAB_SYSTEM_TITLE_PROPERTY, previous_text);
                /* Set the custom text */
                setTabIcon(index, QIcon{});
                setTabText(index, text);
            }
            /* else... no need to change the title */
        }
        if (currentIndex() == index)
            emit currentTitleChanged(index);
    }
}

void TabWidget::renameCurrentSession()
{
    renameSession(currentIndex());
}

void TabWidget::setTitleColor(int index)
{
    QPointer<QWidget> tab = widget(index);
    QColor current = tabBar()->tabTextColor(index);
    QColor color = QColorDialog::getColor(current, this, tr("Select new tab title color"));

    if (color.isValid() && tab && (index = indexOf(tab)) >= 0)
        tabBar()->setTabTextColor(index, color);
}

void TabWidget::contextMenuEvent(QContextMenuEvent *event)
{
    int tabIndex = tabBar()->tabAt(tabBar()->mapFrom(this, event->pos()));
    if (tabIndex == -1) {
        tabIndex = currentIndex();
    }
    if (tabIndex == -1) {
        return;
    }

    QPointer<QWidget> tab = widget(tabIndex);
    QPointer<QMenu> menu = new QMenu(this);
    QMap< QString, QAction * > actions = findParent<MainWindow>(this)->leaseActions();

    QAction *close = menu->addAction(QIcon::fromTheme(QStringLiteral("document-close")), tr("Close session"));
    QAction *rename = menu->addAction(actions[QLatin1String(RENAME_SESSION)]->text());
    QAction *changeColor = menu->addAction(QIcon::fromTheme(QStringLiteral("color-management")), tr("Change title color"));
    rename->setShortcut(actions[QLatin1String(RENAME_SESSION)]->shortcut());
    rename->blockSignals(true);

    QAction *action = menu->exec(event->globalPos());
    if (!menu) return;
    menu->deleteLater();
    if (!tab || (tabIndex = indexOf(tab)) < 0) return;
    if (action == close) {
        emit tabCloseRequested(tabIndex);
    } else if (action == rename) {
        emit tabRenameRequested(tabIndex);
    } else if (action == changeColor) {
        emit tabTitleColorChangeRequested(tabIndex);
    }
}

bool TabWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonRelease)
    {
        auto *e = static_cast<QMouseEvent*>(event);
        if (e->button() == Qt::MiddleButton && Properties::Instance()->closeTabOnMiddleClick)
        {
            // close the tab on middle clicking
            int index = tabBar()->tabAt(e->pos());
            if (index > -1)
            {
                removeTab(index, true);
                return true;
            }
        }
    }
    else if (event->type() == QEvent::MouseButtonDblClick)
    {
        auto *e = static_cast<QMouseEvent*>(event);
        // if user doubleclicks on tab button - rename it. If user
        // clicks on free space - open new tab
        int index = tabBar()->tabAt(e->pos());
        if (index == -1)
        {
            if (Properties::Instance()->terminalsPreset == 3)
            {
                preset4Terminals();
            }
            else if (Properties::Instance()->terminalsPreset == 2)
            {
                preset2Vertical();
            }
            else if (Properties::Instance()->terminalsPreset == 1)
            {
                preset2Horizontal();
            }
            else
            {
                TerminalConfig defaultConfig;
                addNewTab(defaultConfig);
            }
        }
        else
            renameSession(index);
        return true;
    }
    return QTabWidget::eventFilter(watched, event);
}

void TabWidget::removeFinished()
{
    QObject* term = sender();
    if (term == nullptr)
        return;

    QVariant prop = term->property(TAB_INDEX_PROPERTY);
    if(prop.isValid() && prop.canConvert<int>())
    {
        int index = prop.toInt();
        if (index >= 0 && index < count())
            removeTab(index);
    }
}

void TabWidget::removeTab(int index, bool prompt)
{
    if (index < 0 || index >= count())
        return;

    if (count() > 1 && prompt && Properties::Instance()->askOnExit)
    {
        QPointer<TermWidgetHolder> tab = qobject_cast<TermWidgetHolder*>(widget(index));
        if (tab && tab->hasRunningProcess()
            && !findParent<MainWindow>(this)->closePrompt(tr("Close tab"), tr("Are you sure you want to close this tab?")))
            return;
        if (!tab || (index = indexOf(tab)) < 0) return;
    }

    if (count() > 1)
    {
        setUpdatesEnabled(false);

        QWidget * w = widget(index);
        auto *focus = window()->focusWidget();
        const bool hadFocus = w->isAncestorOf(focus);
        if (hadFocus)
            focus->clearFocus(); // Don't let hiding the tab pick a pane by tab order.
        mHistory.removeAll(w);
        QTabWidget::removeTab(index);
        w->deleteLater();

        updateTabIndices();
        if (hadFocus)
        {
            if (auto *holder = terminalHolder())
                holder->setInitialFocus();
        }
    // Keep numbering monotonic so user-renamed tabs are never rewritten.
        setUpdatesEnabled(true);
    } else {
        emit closeLastTabNotification();
    }

    showHideTabBar();
}

void TabWidget::switchTab(int index)
{
    setCurrentIndex(index);
}

void TabWidget::onAction()
{
    QObject *action = sender();
    Q_ASSERT(action);
    const int target = action->property("tab").toInt() - 1;
    if (target >= 0 && target < count())
        switchTab(target);
}

void TabWidget::onCurrentChanged(int index)
{
    // update disabled actions, but only after probable subterminals are added
    QTimer::singleShot(0, this, [this] {
        if (auto *window = findParent<MainWindow>(this))
            window->updateDisabledActions();
    });
    // also, update history
    if (index < 0 || index >= count())
        return;

    auto* w = widget(index);
    mHistory.removeAll(w);
    mHistory.prepend(w);
}

const QList<QWidget*>& TabWidget::history() const
{
    return mHistory;
}

void TabWidget::removeCurrentTab()
{
    if (count() > 1) {
        removeTab(currentIndex(), true);
    } else {
        emit closeLastTabNotification();
    }
}

int TabWidget::switchToRight()
{
    if (count() == 0)
        return -1;
    switchTab((currentIndex() + 1) % count());
    return currentIndex();
}

int TabWidget::switchToLeft()
{
    if (count() == 0)
        return -1;
    switchTab(currentIndex() ? currentIndex() - 1 : count() - 1);
    return currentIndex();
}

void TabWidget::switchToNext()
{
    mSwitcher->selectItem(false);
}

void TabWidget::switchToPrev()
{
    mSwitcher->selectItem(true);
}


void TabWidget::move(Direction dir)
{
    if(count() > 1)
    {
        int index = currentIndex();
        QWidget* child  = widget(index);
        QString label   = tabText(index);
        QString toolTip = tabToolTip(index);
        QIcon   icon    = tabIcon(index);

        int newIndex = 0;
        if(dir == Left)
            if(index == 0)
                newIndex = count() -1;
            else
                newIndex = index - 1;
        else
            if(index == count() - 1)
                newIndex = 0;
            else
                newIndex = index + 1;

        setUpdatesEnabled(false);
        QTabWidget::removeTab(index);
        newIndex = insertTab(newIndex, child, label);
        setTabToolTip(newIndex, toolTip);
        setTabIcon(newIndex, icon);
        setUpdatesEnabled(true);
        switchTab(newIndex);
        child->setFocus();
        updateTabIndices();
    }
}

void TabWidget::moveLeft()
{
    move(Left);
}

void TabWidget::moveRight()
{
    move(Right);
}

void TabWidget::propertiesChanged()
{
    for (int i = 0; i < count(); ++i)
    {
        if (auto *console = qobject_cast<TermWidgetHolder*>(widget(i)))
            console->propertiesChanged();
    }
    showHideTabBar();

    setTabsClosable(Properties::Instance()->showCloseTabButton);

    // Update the tab widths
    mTabBar->setFixedWidth(Properties::Instance()->fixedTabWidth);
    mTabBar->setFixedWidthValue(Properties::Instance()->fixedTabWidthValue);
    mTabBar->updateWidth();
}

void TabWidget::clearActiveTerminal()
{
    if (auto *holder = terminalHolder())
        holder->clearActiveTerminal();
}

void TabWidget::preset2Horizontal()
{
    TerminalConfig defaultConfig;
    int ix = TabWidget::addNewTab(defaultConfig);
    auto *term = qobject_cast<TermWidgetHolder*>(widget(ix));
    if (term == nullptr)
        return;

    // NOTE: When splitting happens, the focus changes. Therefore, we should switch to
    // the 1st terminal only when the window is activated and the focus has really changed.
    QObject::disconnect(mFocusConnection);
    mFocusConnection = connect(term, &TermWidgetHolder::termFocusChanged, this, [this, term] {
        QObject::disconnect(mFocusConnection);
        term->directionalNavigation(NavigationDirection::Top);
    });

    term->splitHorizontal(term->currentTerminal());
}

void TabWidget::preset2Vertical()
{
    TerminalConfig defaultConfig;
    int ix = TabWidget::addNewTab(defaultConfig);
    auto *term = qobject_cast<TermWidgetHolder*>(widget(ix));
    if (term == nullptr)
        return;

    // see preset2Horizontal() for an explanation
    QObject::disconnect(mFocusConnection);
    mFocusConnection = connect(term, &TermWidgetHolder::termFocusChanged, this, [this, term] {
        QObject::disconnect(mFocusConnection);
        term->directionalNavigation(NavigationDirection::Left);
    });

    term->splitVertical(term->currentTerminal());
}

void TabWidget::preset4Terminals()
{
    TerminalConfig defaultConfig;
    int ix = TabWidget::addNewTab(defaultConfig);
    auto *term = qobject_cast<TermWidgetHolder*>(widget(ix));
    if (term == nullptr)
        return;

    // see preset2Horizontal() for an explanation
    // Waiting for the first focus change is enough because, after it happens,
    // the window is active and the other events happen serially.
    QObject::disconnect(mFocusConnection);
    mFocusConnection = connect(term, &TermWidgetHolder::termFocusChanged, this, [this, term] {
        QObject::disconnect(mFocusConnection);
        term->splitHorizontal(term->currentTerminal());
        term->directionalNavigation(NavigationDirection::Left);
        term->splitHorizontal(term->currentTerminal());
        // switch to the 1st terminal (the focus is already changed)
        term->directionalNavigation(NavigationDirection::Top);
    });

    term->splitVertical(term->currentTerminal());
}

void TabWidget::showHideTabBar()
{
    if (Properties::Instance()->tabBarless)
        tabBar()->setVisible(false);
    else
        tabBar()->setVisible(!Properties::Instance()->hideTabBarWithOneTab || count() > 1);
}

bool TabWidget::hasRunningProcess() const
{
    for (int i = 0; i < count(); i++)
    {
        if (TermWidgetHolder* term = qobject_cast<TermWidgetHolder*>(widget(i)))
        {
            if (term->hasRunningProcess())
            {
                return true;
            }
        }
    }
    return false;
}
