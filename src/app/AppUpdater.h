#pragma once

#include <QObject>

class QAction;
class QDialog;
class QLabel;
class QMenu;
class QProgressBar;
class QPushButton;

namespace fv {
class ProjectTabs;
class UpdateService;

class AppUpdater final : public QObject {
public:
    explicit AppUpdater(ProjectTabs *host);
    void addToMenu(QMenu *menu);
    void start();
    QPushButton *indicator() const { return m_indicator; }
    bool installOnClose() const { return m_installing; }
    bool handoff(QString &error);
private:
    ProjectTabs *m_host;
    UpdateService *m_service;
    QAction *m_check, *m_auto;
    QPushButton *m_indicator;
    QDialog *m_dialog{};
    QLabel *m_title{}, *m_description{};
    QProgressBar *m_progress{};
    QPushButton *m_action{}, *m_later{};
    bool m_installing = false;
    void showStatus();
    void refresh();
    void checkInBackground();
    void previousResult();
};
}
