#include "ProjectTabs.h"
#include "ReviewInbox.h"
#include "ReviewWindow.h"
#include "Icons.h"

#include <QApplication>
#include <QDockWidget>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QToolButton>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace fv {
void ProjectTabs::setupInbox(QToolButton *button) {
    button->setObjectName("reviewInboxButton");
    button->setToolTip("审阅列表");
    button->setAccessibleName(button->toolTip());
    button->setIcon(icon(Glyph::Inbox));
    button->setAutoRaise(true);
    button->setCheckable(true);
    button->setFixedSize(36, 30);
    m_badge = new QLabel(button);
    m_badge->setObjectName("reviewUnreadBadge");
    m_badge->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_badge->setGeometry(25, 2, 9, 9);
    m_badge->setStyleSheet("background:#ef6159;border:1px solid #251b1a;border-radius:4px");
    m_inboxDock = new QDockWidget("审阅列表", centralWidget());
    m_inboxDock->setFixedWidth(408);
    m_inboxDock->setAutoFillBackground(true);
    m_inboxDock->setObjectName("reviewInboxPanel");
    m_inboxDock->setFeatures(QDockWidget::DockWidgetClosable);
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    m_emptyInbox = new QLabel("暂无收到的审阅");
    m_emptyInbox->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_emptyInbox, 1);
    m_items = new QTreeWidget;
    m_items->setObjectName("reviewInboxItems");
    m_items->setRootIsDecorated(false);
    m_items->setHeaderLabels({"工程", "状态", "提交时间"});
    m_items->headerItem()->setToolTip(2, "服务器接受提交的时间，以本地时区显示");
    m_items->header()->setStretchLastSection(false);
    m_items->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_items->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_items->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    layout->addWidget(m_items, 1);
    m_inboxDock->setWidget(body);
    m_inboxDock->hide();
    connect(button, &QToolButton::clicked, this, [this](bool show) {
        m_inboxDock->setVisible(show);
        if (show) m_inboxDock->raise();
    });
    connect(m_inboxDock, &QDockWidget::visibilityChanged, this, &ProjectTabs::layoutInbox);
    connect(m_inboxDock, &QDockWidget::visibilityChanged, button, &QToolButton::setChecked);
    auto open = [this](QTreeWidgetItem *row) {
        if (!row) return;
        const auto path = row->data(0, Qt::UserRole + 1).toString();
        if (path.isEmpty()) return;
        QString error;
        if (!openInTab(path, nullptr, error) ||
            !m_inbox->markRead(row->data(0, Qt::UserRole).toString(), error))
            QMessageBox::warning(this, "打开审阅", error);
    };
    connect(m_items, &QTreeWidget::itemClicked, this, open);
    connect(m_items, &QTreeWidget::itemActivated, this, open);
    connect(m_inbox, &ReviewInbox::changed, this, &ProjectTabs::refreshInbox);
    connect(m_inbox, &ReviewInbox::reviewReceived, this, [this] {
        if (!isActiveWindow() || isMinimized()) QApplication::alert(this, 5000);
    });
    refreshInbox();
}

void ProjectTabs::resizeEvent(QResizeEvent *event) {
    DisplayWindow::resizeEvent(event);
    layoutInbox();
}

void ProjectTabs::layoutInbox() {
    if (!m_pages || !m_inboxDock) return;
    // Keep the inspector and inbox side by side when they fit. On narrow
    // screens the inbox overlays the inspector inside the same window.
    auto *page = activeProject();
    const int width = m_inboxDock->width();
    const bool fits = page && this->width() >= page->minimumWidth() + width + 32;
    const int inset = fits && !m_inboxDock->isHidden() ? width : 0;
    if (inset == m_pages->contentsMargins().right()) return;
    m_pages->setContentsMargins(0, 0, inset, 0);
    centralWidget()->layout()->invalidate();
    centralWidget()->layout()->activate();
    layout()->invalidate();
    layout()->activate();
}

void ProjectTabs::refreshInbox() {
    const auto items = m_inbox->items();
    m_badge->setVisible(m_inbox->unreadCount() > 0);
    m_inboxButton->setAccessibleName(m_inbox->unreadCount() ?
        QString("审阅列表，%1 条未读").arg(m_inbox->unreadCount()) : QStringLiteral("审阅列表"));
    m_items->setVisible(!items.isEmpty());
    m_emptyInbox->setVisible(items.isEmpty());
    for (int index = 0; index < items.size(); ++index) {
        const auto &entry = items.at(index);
        auto *row = m_items->topLevelItem(index);
        if (!row || row->data(0, Qt::UserRole).toString() != entry.id) {
            // Preserve selection when new arrivals are inserted before existing rows.
            QTreeWidgetItem *matching = nullptr;
            for (int i = index + 1; i < m_items->topLevelItemCount(); ++i)
                if (m_items->topLevelItem(i)->data(0, Qt::UserRole).toString() == entry.id) {
                    matching = m_items->takeTopLevelItem(i); break;
                }
            row = matching ? matching : new QTreeWidgetItem;
            m_items->insertTopLevelItem(index, row);
            row->setData(0, Qt::UserRole, entry.id);
        }
        row->setText(0, entry.title);
        row->setToolTip(0, entry.title);
        row->setData(0, Qt::UserRole + 1, entry.projectPath);
        const auto status = entry.ready ? (entry.unread ? QStringLiteral("未读") : QStringLiteral("已读"))
                          : entry.verifying ? QStringLiteral("校验中")
                          : QString("%1%").arg(entry.total > 0 ? 100 * entry.received / entry.total : 0);
        row->setText(1, status);
        row->setText(2, entry.submittedAt.isValid()
            ? entry.submittedAt.toLocalTime().toString("yyyy-MM-dd HH:mm:ss") : QStringLiteral("未知"));
        row->setToolTip(2, entry.submittedAt.isValid()
            ? entry.submittedAt.toUTC().toString(Qt::ISODate) : QStringLiteral("这条审阅未记录提交时间"));
        auto font = row->font(0);
        font.setBold(entry.unread);
        row->setFont(0, font);
    }
    while (m_items->topLevelItemCount() > items.size())
        delete m_items->takeTopLevelItem(m_items->topLevelItemCount() - 1);
}
}
