#pragma once

#include "DisplayWindow.h"

#include <QHash>
#include <QStringList>

class QTabWidget;

namespace fv {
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
    void openPaths(const QStringList &paths);
    qint64 cacheAllowance(const ReviewWindow *project) const;

  protected:
    void closeEvent(QCloseEvent *event) override;

  private:
    friend class ReviewWindow;
    void refreshTitle(ReviewWindow *project);
    void activateCurrent();
    void requestClose(ReviewWindow *project);
    void removeProject(ReviewWindow *project);
    void rebalanceCaches();
    void setCacheLimit(qint64 bytes);
    QTabWidget *m_tabs{};
    QHash<const ReviewWindow *, QString> m_ids;
    ReviewWindow *m_active{};
};
} // namespace fv
