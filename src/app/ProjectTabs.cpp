#include "ProjectTabs.h"
#include "ReviewPackage.h"
#include "Icons.h"
#include "ReviewWindow.h"
#include "ReviewInbox.h"
#include <QApplication>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QGridLayout>
#include <QFocusEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <QCloseEvent>
#include <QComboBox>
#include <QSignalBlocker>
#include <QFileInfo>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QTabBar>
#include <QTextDocument>
#include <QToolButton>
#include <QUuid>

namespace fv {
namespace {
class TabScroller final : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Wheel) {
            wheelEvent(static_cast<QWheelEvent *>(event));
            return true;
        }
        return QScrollArea::eventFilter(watched, event);
    }
protected:
    void wheelEvent(QWheelEvent *event) override {
        const auto delta = event->pixelDelta().isNull() ? event->angleDelta() / 2 : event->pixelDelta();
        const int step = delta.x() ? delta.x() : delta.y();
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - step);
        event->accept();
    }
};
class TabNameEdit final : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
    std::function<void(const QString &)> commit;
    QPointer<QWidget> canvas;
    void finish(bool save, bool returnToCanvas) {
        if (finished) return;
        finished = true;
        if (save) commit(text());
        hide();
        if (returnToCanvas && canvas && canvas->isVisible()) canvas->setFocus(Qt::OtherFocusReason);
        deleteLater();
    }
protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::ShortcutOverride) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier) {
                event->accept();
                return true;
            }
        }
        return QLineEdit::event(event);
    }
    void focusOutEvent(QFocusEvent *event) override {
        QLineEdit::focusOutEvent(event);
        if (event->reason() != Qt::PopupFocusReason) finish(true, false);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Escape) finish(false, true);
        else QLineEdit::keyPressEvent(event);
    }
private:
    bool finished = false;
};
}

ProjectTabs::ProjectTabs(QWidget *parent) : DisplayWindow(parent) {
    setWindowIcon(brandIcon());
    m_inbox = new ReviewInbox(this, qEnvironmentVariable("FRAMEVIEWER_INBOX_DIR"));
    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *layout = new QGridLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 4, 0);
    auto *scroll = new TabScroller(central);
    m_scroll = scroll;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *strip = new QWidget;
    auto *row = new QHBoxLayout(strip);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(2);
    row->setSizeConstraint(QLayout::SetFixedSize);
    m_bar = new QTabBar(strip);
    m_bar->setObjectName("projectTabs");
    m_bar->setDocumentMode(true);
    m_bar->setTabsClosable(true);
    m_bar->setMovable(true);
    m_bar->setUsesScrollButtons(false);
    m_bar->setExpanding(false);
    m_bar->setElideMode(Qt::ElideMiddle);
    m_bar->setStyleSheet(QStringLiteral(
        "QTabBar::tab {background:#191e23;color:#a6b0b5;border:0;border-bottom:2px solid transparent;"
        "padding:6px 10px;max-width:230px;}"
        "QTabBar::tab:selected {background:#283a34;color:#ddf6e9;border-bottom-color:#91d6af;}"
        "QTabBar::tab:hover:!selected {background:#262e33;}"));
    row->addWidget(m_bar);
    auto *add = new QToolButton(strip);
    add->setObjectName("newProjectTab");
    add->setIcon(icon(Glyph::Plus));
    add->setAutoRaise(true);
    add->setToolTip("新建工程标签");
    add->setAccessibleName(add->toolTip());
    row->addWidget(add);
    scroll->setWidget(strip);
    m_bar->installEventFilter(scroll);
    add->installEventFilter(scroll);
    header->addWidget(scroll, 1);
    m_inboxButton = new QToolButton(this);
    header->addWidget(m_inboxButton);
    layout->addLayout(header, 0, 0);
    m_pages = new QStackedWidget(this);
    layout->addWidget(m_pages, 1, 0);
    layout->setRowStretch(1, 1);
    setupInbox(m_inboxButton);
    layout->addWidget(m_inboxDock, 1, 0, Qt::AlignRight);
    connect(add, &QToolButton::clicked, this, [this] { newTab(); });
    connect(m_bar, &QTabBar::currentChanged, this, &ProjectTabs::activateCurrent);
    connect(m_bar, &QTabBar::tabBarDoubleClicked, this, &ProjectTabs::editTabName);
    m_bar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_bar, &QTabBar::customContextMenuRequested, this, [this](const QPoint &point) {
        auto *page = pageAt(m_bar->tabAt(point));
        if (!page) return;
        auto *menu = new QMenu(m_bar);
        menu->addAction("编辑工程备注…", page, [this, page] { editTabNote(page); });
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        menu->popup(m_bar->mapToGlobal(point));
    });
    connect(m_bar, &QTabBar::tabCloseRequested, this, [this](int index) {
        if (auto *page = pageAt(index)) requestClose(page);
    });
    auto *first = newTab();
    scroll->setFixedHeight(std::max(m_bar->sizeHint().height(), add->sizeHint().height()));
    resize(first->size() + QSize(0, scroll->height()));
}

ReviewWindow *ProjectTabs::pageAt(int index) const {
    return static_cast<ReviewWindow *>(m_bar->tabData(index).value<QObject *>());
}
int ProjectTabs::indexOf(const ReviewWindow *page) const {
    for (int i = 0; i < m_bar->count(); ++i)
        if (pageAt(i) == page) return i;
    return -1;
}
void ProjectTabs::setCurrent(ReviewWindow *page) {
    m_bar->setCurrentIndex(indexOf(page));
    activateCurrent();
}
QList<ReviewWindow *> ProjectTabs::projects() const {
    QList<ReviewWindow *> result;
    for (int i = 0; i < m_bar->count(); ++i)
        if (auto *page = pageAt(i)) result.append(page);
    return result;
}
ReviewWindow *ProjectTabs::activeProject() const {
    return pageAt(m_bar->currentIndex());
}
void ProjectTabs::editTabName(int index) {
    auto *page = pageAt(index);
    if (!page) return;
    auto *edit = new TabNameEdit(m_bar);
    edit->setObjectName("tabNameEditor");
    edit->canvas = page->m_canvas;
    edit->setMaxLength(160);
    edit->setText(page->projectName());
    edit->setGeometry(m_bar->tabRect(index).adjusted(3, 2, -3, -2));
    edit->commit = [this, page = QPointer<ReviewWindow>(page)](const QString &name) {
        if (page && indexOf(page) >= 0) page->renameProject(name);
    };
    connect(edit, &QLineEdit::returnPressed, edit, [edit] { edit->finish(true, true); });
    edit->show();
    edit->setFocus(Qt::MouseFocusReason);
    edit->selectAll();
}

void ProjectTabs::editTabNote(ReviewWindow *page) {
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QStringLiteral("编辑工程备注 · %1").arg(page->projectName()));
    auto *layout = new QVBoxLayout(dialog);
    auto *editor = new QPlainTextEdit(dialog);
    editor->setObjectName("projectNoteEditor");
    editor->setAccessibleName("工程备注");
    editor->setPlainText(page->scene().note());
    layout->addWidget(editor);
    auto *footer = new QHBoxLayout;
    auto *count = new QLabel(dialog);
    footer->addWidget(count);
    footer->addStretch();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
    footer->addWidget(buttons);
    layout->addLayout(footer);
    auto validate = [editor, count, buttons] {
        const int size = editor->document()->characterCount() - 1;
        count->setText(QStringLiteral("%1 / %2").arg(size).arg(Scene::maxNoteLength));
        buttons->button(QDialogButtonBox::Save)->setEnabled(size <= Scene::maxNoteLength);
    };
    connect(editor, &QPlainTextEdit::textChanged, dialog, validate);
    validate();
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::accepted, page, [page, editor] {
        const auto text = editor->toPlainText();
        if (page->scene().note() == text) return;
        page->m_scene.metadata.insert("note", text);
        page->markDirty();
        page->updateTitle();
    });
    dialog->resize(460, 240);
    dialog->open();
    editor->setFocus();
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
    auto *page = new ReviewWindow(m_pages, this);
    m_ids.insert(page, QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QSize pageSize = activeProject() ? activeProject()->size() : page->size();
    m_pages->addWidget(page);
    const auto index = m_bar->addTab(page->projectName());
    m_bar->setTabData(index, QVariant::fromValue<QObject *>(page));
    refreshTitle(page);
    page->resize(pageSize);
    if (activate || m_bar->count() == 1) setCurrent(page);
    return page;
}

bool ProjectTabs::activateTab(const QString &tabId) {
    auto *page = findProject(tabId);
    if (page)
        setCurrent(page);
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
        m_pages->setCurrentWidget(page);
        QTimer::singleShot(0, this, [this] {
            const auto rect = m_bar->tabRect(m_bar->currentIndex());
            m_scroll->ensureVisible(rect.center().x(), 0, rect.width()/2 + 5, 0);
        });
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
    const int index = indexOf(page);
    if (index < 0)
        return;
    const auto label = page->projectName();
    m_bar->setTabText(index, label + (page->isDirty() ? QStringLiteral("  •") : QString{}));
    auto tip = page->projectPath().isEmpty() ? label : page->projectPath();
    const auto note = page->scene().note();
    if (!note.isEmpty()) tip += "\n\n" + note;
    m_bar->setTabToolTip(index, Qt::convertFromPlainText(tip, Qt::WhiteSpaceNormal));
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
        if (!target) setCurrent(open);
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
    if (!target) setCurrent(page);
    return page;
}

void ProjectTabs::openPaths(const QStringList &paths, bool externalLaunch) {
    QStringList videos;
    for (const auto &path : paths) {
        if (!isProjectFile(path)) {
            videos.append(path);
            continue;
        }
        QString error;
        if (!openInTab(path, nullptr, error))
            QMessageBox::warning(this, "打开失败", error);
    }
    if (!videos.isEmpty()) {
        auto *page = activeProject();
        if (externalLaunch && (page->isDirty() || !page->projectPath().isEmpty() || !page->scene().clips.isEmpty()))
            page = newTab();
        page->addMedia(videos);
    }
}

void ProjectTabs::requestClose(ReviewWindow *page) {
    if (page->isDirty())
        setCurrent(page);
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
    const int index = indexOf(page);
    if (index < 0)
        return;
    m_bar->removeTab(index);
    m_pages->removeWidget(page);
    m_ids.remove(page);
    rebalanceCaches();
    page->m_timer.stop();
    page->deleteLater();
    if (!m_bar->count())
        newTab();
}

void ProjectTabs::closeEvent(QCloseEvent *event) {
    for (auto *page : projects()) {
        if (page->isDirty()) {
            setCurrent(page);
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
