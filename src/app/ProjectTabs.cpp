#include "ProjectTabs.h"
#include "Icons.h"
#include "ReviewWindow.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QSignalBlocker>
#include <QFileInfo>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QUuid>

namespace fv {
ProjectTabs::ProjectTabs(QWidget *parent) : DisplayWindow(parent), m_tabs(new QTabWidget(this)) {
    setWindowIcon(brandIcon());
    setCentralWidget(m_tabs);
    m_tabs->setObjectName("projectTabs");
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setElideMode(Qt::ElideMiddle);
    m_tabs->tabBar()->setExpanding(false);
    m_tabs->tabBar()->setStyleSheet(QStringLiteral(
        "QTabBar::tab {background:#191e23;color:#a6b0b5;border:0;border-bottom:2px solid transparent;"
        "padding:6px 10px;}"
        "QTabBar::tab:selected {background:#283a34;color:#ddf6e9;border-bottom-color:#91d6af;}"
        "QTabBar::tab:hover:!selected {background:#262e33;}"));
    auto *add = new QToolButton(m_tabs);
    add->setObjectName("newProjectTab");
    add->setIcon(icon(Glyph::Plus));
    add->setAutoRaise(true);
    add->setToolTip("新建工程标签");
    add->setAccessibleName(add->toolTip());
    m_tabs->setCornerWidget(add);
    connect(add, &QToolButton::clicked, this, [this] { newTab(); });
    connect(m_tabs, &QTabWidget::currentChanged, this, &ProjectTabs::activateCurrent);
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (auto *page = m_tabs->widget(index))
            requestClose(static_cast<ReviewWindow *>(page));
    });
    auto *first = newTab();
    resize(first->size() + QSize(0, m_tabs->tabBar()->sizeHint().height()));
}

QList<ReviewWindow *> ProjectTabs::projects() const {
    QList<ReviewWindow *> result;
    for (int i = 0; i < m_tabs->count(); ++i)
        result.append(static_cast<ReviewWindow *>(m_tabs->widget(i)));
    return result;
}

ReviewWindow *ProjectTabs::activeProject() const {
    return static_cast<ReviewWindow *>(m_tabs->currentWidget());
}

QString ProjectTabs::idFor(const ReviewWindow *project) const {
    return m_ids.value(project);
}

ReviewWindow *ProjectTabs::findProject(const QString &tabId) const {
    for (auto *page : projects())
        if (m_ids.value(page) == tabId)
            return page;
    return nullptr;
}

ReviewWindow *ProjectTabs::newTab(bool activate) {
    auto *page = new ReviewWindow(m_tabs, this);
    m_ids.insert(page, QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QSize pageSize = activeProject() ? activeProject()->size() : page->size();
    m_tabs->addTab(page, page->projectName());
    page->resize(pageSize);
    if (activate)
        m_tabs->setCurrentWidget(page);
    return page;
}

bool ProjectTabs::activateTab(const QString &tabId) {
    auto *page = findProject(tabId);
    if (page)
        m_tabs->setCurrentWidget(page);
    return page != nullptr;
}

void ProjectTabs::activateCurrent() {
    auto *page = activeProject();
    if (m_active == page)
        return;
    if (m_active) {
        m_active->setPlayback(0);
        for (auto *menu : m_active->m_projectMenus)
            menuBar()->removeAction(menu->menuAction());
    }
    m_active = page;
    rebalanceCaches();
    if (page) {
        for (auto *menu : page->m_projectMenus)
            menuBar()->addMenu(menu);
        refreshTitle(page);
    }
}

qint64 ProjectTabs::cacheAllowance(const ReviewWindow *page) const {
    // Also handle the first import into an empty page, before its sources are constructed.
    int others = 0;
    for (auto *candidate : projects())
        if (candidate != page && !candidate->m_sources.empty())
            ++others;
    const qint64 total = page->m_budget;
    if (!others)
        return total;
    auto *active = activeProject();
    if (page == active)
        return total - total / 4;
    if (!active || active->m_sources.empty())
        return total / (others + 1);
    return total / 4 / others;
}

void ProjectTabs::rebalanceCaches() {
    for (auto *page : projects())
        if (!page->m_sources.empty())
            page->applyCacheAllowance(cacheAllowance(page));
}

void ProjectTabs::setCacheLimit(qint64 bytes) {
    for (auto *page : projects()) {
        page->m_budget = bytes;
        const QSignalBlocker blocker(page->m_budgetBox);
        page->m_budgetBox->setCurrentIndex(page->m_budgetBox->findData(bytes));
    }
    rebalanceCaches();
}

void ProjectTabs::refreshTitle(ReviewWindow *page) {
    const int index = m_tabs->indexOf(page);
    if (index < 0)
        return;
    const auto label = page->projectName();
    m_tabs->setTabText(index, label + (page->isDirty() ? QStringLiteral("  •") : QString{}));
    m_tabs->setTabToolTip(index, page->projectPath().isEmpty() ? label : page->projectPath());
    if (page == activeProject()) {
        setWindowTitle(label + "[*] — FrameViewer");
        setWindowModified(page->isDirty());
    }
}

ReviewWindow *ProjectTabs::openInTab(const QString &path, ReviewWindow *target, QString &error) {
    const QFileInfo file(path);
    for (auto *open : projects()) {
        if (open->projectPath().isEmpty() || QFileInfo(open->projectPath()) != file)
            continue;
        if (target && target != open) {
            error = "This file is already open in another tab.";
            return nullptr;
        }
        if (!target) m_tabs->setCurrentWidget(open);
        return open;
    }
    auto *page = target ? target : activeProject();
    const bool occupied = page->isDirty() || !page->projectPath().isEmpty() || !page->scene().clips.isEmpty();
    const bool create = !target && occupied;
    if (create)
        page = newTab(false);
    if (page->isDirty()) {
        error = "Save the target tab before replacing its project.";
        return nullptr;
    }
    if (!page->openProject(path, error)) {
        if (create) removeProject(page);
        return nullptr;
    }
    if (!target) m_tabs->setCurrentWidget(page);
    return page;
}

void ProjectTabs::openPaths(const QStringList &paths) {
    QStringList videos;
    for (const auto &path : paths) {
        if (!path.endsWith(".frameview", Qt::CaseInsensitive)) {
            videos.append(path);
            continue;
        }
        QString error;
        if (!openInTab(path, nullptr, error))
            QMessageBox::warning(this, "打开失败", error);
    }
    if (!videos.isEmpty())
        activeProject()->addMedia(videos);
}

void ProjectTabs::requestClose(ReviewWindow *page) {
    if (page->isDirty())
        m_tabs->setCurrentWidget(page);
    if (page->allowReplace())
        removeProject(page);
}

bool ProjectTabs::closeTab(const QString &tabId, bool discardChanges, QString &error) {
    auto *page = findProject(tabId);
    if (!page) {
        error = "Unknown project tab.";
        return false;
    }
    if (page->isDirty() && !discardChanges) {
        error = "The project has unsaved changes. Save it or explicitly discard changes before closing.";
        return false;
    }
    removeProject(page);
    return true;
}

void ProjectTabs::removeProject(ReviewWindow *page) {
    const int index = m_tabs->indexOf(page);
    if (index < 0)
        return;
    m_tabs->removeTab(index);
    m_ids.remove(page);
    rebalanceCaches();
    page->m_timer.stop();
    page->deleteLater();
    if (!m_tabs->count())
        newTab();
}

void ProjectTabs::closeEvent(QCloseEvent *event) {
    for (auto *page : projects()) {
        if (page->isDirty()) {
            m_tabs->setCurrentWidget(page);
            if (!page->allowReplace()) {
                event->ignore();
                return;
            }
        }
    }
    if (auto *page = activeProject())
        page->setPlayback(0);
    event->accept();
}
} // namespace fv
