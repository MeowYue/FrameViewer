#pragma once

#include "DisplayWindow.h"

#include <QHash>
#include <QStringList>
#include <memory>

class QTabBar;
class QStackedWidget;
class QScrollArea;
class QDockWidget;
class QToolButton;
class QTreeWidget;
class QLabel;
class QMenu;

namespace fv {
class AppUpdater;
class FrameCachePool;
class ReviewInbox;
class ReviewWindow;

class ProjectTabs final : public DisplayWindow {
  public:
    explicit ProjectTabs(QWidget *parent = nullptr);
    ReviewWindow *activeProject() const;
    QList<ReviewWindow *> projects() const;
    QString idFor(const ReviewWindow *project) const;
    ReviewWindow *findProject(const QString &tabId) const;
    ReviewWindow *newTab(bool activate = true);
    bool activateTab(const QString &tabId);
    bool closeTab(const QString &tabId, bool discardChanges, QString &error);
    // Without a target, open or select the document in the foreground.
    // An explicit target is loaded in place without changing tab selection.
    ReviewWindow *openInTab(const QString &path, ReviewWindow *target, QString &error);
    void openPaths(const QStringList &paths, bool externalLaunch = false);
    void addUpdateActions(QMenu *menu);
    void startUpdateChecks();
    ReviewInbox &inbox() const { return *m_inbox; }

  protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    friend class ReviewWindow;
    void refreshTitle(ReviewWindow *project);
    void activateCurrent();
    void requestClose(ReviewWindow *project);
    void removeProject(ReviewWindow *project);
    void setCurrent(ReviewWindow *page);
    int indexOf(const ReviewWindow *page) const;
    ReviewWindow *pageAt(int index) const;
    void editTabName(int index);
    void editTabNote(ReviewWindow *page);
    void setupInbox(QToolButton *button);
    void refreshInbox();
    void layoutInbox();
    std::shared_ptr<FrameCachePool> m_cachePool;
    QStackedWidget *m_pages{};
    QTabBar *m_bar{};
    QScrollArea *m_scroll{};
    ReviewInbox *m_inbox{};
    QDockWidget *m_inboxDock{};
    QTreeWidget *m_items{};
    QLabel *m_emptyInbox{}, *m_badge{};
    QToolButton *m_inboxButton{};
    AppUpdater *m_updater{};
    QHash<const ReviewWindow *, QString> m_ids;
    ReviewWindow *m_active{};
};
} // namespace fv
