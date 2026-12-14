#include "AppUpdater.h"
#include "ProjectTabs.h"
#include "UpdateService.h"

#include <QAction>
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

namespace fv {
namespace {
using State = UpdateService::State;
constexpr auto autoKey = "updates/automatic";
constexpr auto releasePage = "https://github.com/MeowYue/FrameViewer/releases/latest";
}

AppUpdater::AppUpdater(ProjectTabs *host) : QObject(host), m_host(host) {
    auto *network = new QNetworkAccessManager(this);
    m_service = new UpdateService(*network, installationPath(), QStringLiteral(FRAMEVIEWER_VERSION), this);
    m_check = new QAction("检查更新…", this);
    m_check->setObjectName("checkUpdates");
    m_check->setMenuRole(QAction::NoRole);
    connect(m_check, &QAction::triggered, this, &AppUpdater::showStatus);
    m_auto = new QAction("自动检查并下载更新", this);
    m_auto->setObjectName("automaticUpdates");
    m_auto->setCheckable(true);
    m_auto->setChecked(QSettings().value(autoKey, true).toBool());
    connect(m_auto, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(autoKey, enabled);
        if (enabled) checkInBackground();
        else m_service->cancel();
    });
    m_indicator = new QPushButton(host);
    m_indicator->setObjectName("updateIndicator");
    m_indicator->setProperty("role", "scope");
    m_indicator->setCursor(Qt::PointingHandCursor);
    m_indicator->setFocusPolicy(Qt::NoFocus);
    m_indicator->hide();
    connect(m_indicator, &QPushButton::clicked, this, &AppUpdater::showStatus);
    connect(m_service, &UpdateService::changed, this, &AppUpdater::refresh);
    connect(m_service, &UpdateService::prepared, this, [this] {
        // Dismissing the dialog during verification postpones the restart.
        if (!m_dialog || !m_dialog->isVisible() || m_installing || QApplication::activeModalWidget()) return;
        m_dialog->hide();
        QScopedValueRollback guard(m_installing, true);
        if (m_host->close()) QCoreApplication::quit();
    });
}

void AppUpdater::addToMenu(QMenu *menu) {
    menu->addAction(m_check);
    menu->addAction(m_auto);
    menu->addSeparator();
}

void AppUpdater::start() {
    // Isolated diagnostic and test profiles must never contact GitHub on launch.
    if (!qEnvironmentVariableIsEmpty("FRAMEVIEWER_PROFILE_DIR") || installationPath().isEmpty()) return;
    QTimer::singleShot(5000, this, &AppUpdater::previousResult);
    QTimer::singleShot(8000, this, &AppUpdater::checkInBackground);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &AppUpdater::checkInBackground);
    timer->start(6 * 60 * 60 * 1000);
}

void AppUpdater::checkInBackground() {
    if (m_auto->isChecked() && !installationPath().isEmpty() &&
        qEnvironmentVariableIsEmpty("FRAMEVIEWER_PROFILE_DIR")) m_service->check();
}

bool AppUpdater::handoff(QString &error) {
    return m_installing && m_service->launchHelper(error);
}

void AppUpdater::previousResult() {
    const auto target = installationPath();
    QSettings settings;
    const auto key = updateReceiptKey(target);
    const auto path = settings.value(key).toString();
    if (path.isEmpty()) return;
    const QFileInfo stage(path);
    static const QRegularExpression expected(R"(^\.frameviewer-update-[A-Za-z0-9]{6}\z)");
    if (!expected.match(stage.fileName()).hasMatch() || stage.isSymLink() || stage.isJunction() || !stage.isDir() ||
        stage.canonicalFilePath() != stage.absoluteFilePath() ||
        stage.absoluteDir().canonicalPath() != QFileInfo(target).absoluteDir().canonicalPath()) {
        settings.remove(key);
        return;
    }
    const QDir dir(path);
    if (dir.exists("update-error.txt")) {
        settings.remove(key);
        qWarning() << "FrameViewer replacement failed. Diagnostic folder:" << path;
        QMessageBox::warning(m_host, "更新未完成",
            "更新助手无法完成替换。请保留当前版本，稍后重试。诊断文件位于\n" + QDir::toNativeSeparators(path));
        return;
    }
    if (!dir.exists("installed")) return;
    // Only remove the helper and its success receipt. Never erase a recovery backup.
    if (dir.exists(helperName()) && !QFile::remove(dir.filePath(helperName()))) return;
    QFile::remove(dir.filePath("installed"));
    QDir().rmdir(path);
    settings.remove(key);
}

void AppUpdater::showStatus() {
    if (!m_dialog) {
        m_dialog = new QDialog(m_host);
        m_dialog->setObjectName("updateDialog");
        m_dialog->setWindowTitle("FrameViewer 更新");
        m_dialog->setMinimumWidth(405);
        auto *layout = new QVBoxLayout(m_dialog);
        layout->setContentsMargins(20, 18, 20, 16);
        layout->setSpacing(12);
        m_title = new QLabel;
        m_title->setProperty("role", "heading");
        m_title->setTextFormat(Qt::PlainText);
        layout->addWidget(m_title);
        m_description = new QLabel;
        m_description->setWordWrap(true);
        m_description->setTextFormat(Qt::PlainText);
        m_description->setMinimumWidth(354);
        layout->addWidget(m_description);
        m_progress = new QProgressBar;
        m_progress->setTextVisible(false);
        m_progress->setFixedHeight(6);
        layout->addWidget(m_progress);
        auto *buttons = new QHBoxLayout;
        auto *notes = new QPushButton("发行说明 ↗");
        notes->setProperty("role", "flat");
        connect(notes, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl(releasePage)); });
        buttons->addWidget(notes);
        buttons->addStretch();
        m_later = new QPushButton;
        connect(m_later, &QPushButton::clicked, m_dialog, &QDialog::reject);
        buttons->addWidget(m_later);
        m_action = new QPushButton;
        m_action->setObjectName("updateAction");
        m_action->setProperty("role", "primary");
        m_action->setAutoDefault(false);
        buttons->addWidget(m_action);
        layout->addLayout(buttons);
        connect(m_action, &QPushButton::clicked, this, [this] {
            switch (m_service->state()) {
            case State::Downloaded:
            case State::Prepared: m_service->prepare(); break;
            case State::Checking:
            case State::Downloading: m_service->cancel(); break;
            default: m_service->check(); break;
            }
        });
    }
    if (m_service->state() == State::Idle || m_service->state() == State::Current ||
        m_service->state() == State::Failed) m_service->check();
    refresh();
    m_dialog->adjustSize();
    m_dialog->show();
    m_dialog->raise();
    m_dialog->activateWindow();
}

void AppUpdater::refresh() {
    const auto state = m_service->state();
    const auto &release = m_service->release();
    const bool busy = state == State::Downloading;
    const bool ready = state == State::Downloaded || state == State::Prepared;
    const int percent = release.size ? int(100 * m_service->received() / release.size) : 0;
    m_indicator->setVisible(ready || busy || state == State::Preparing);
    m_indicator->setText(busy ? QString("下载更新 %1%").arg(percent) : "更新至 " + release.version);
    m_indicator->setToolTip("查看下载进度或重启更新 FrameViewer");
    if (!m_dialog) return;
    QString title, detail, action;
    switch (state) {
    case State::Idle:
        title = "更新已取消"; detail = "当前版本 " FRAMEVIEWER_VERSION; action = "重新检查"; break;
    case State::Checking:
        title = "正在检查更新…"; detail = "正在查询 GitHub 上的最新正式版。"; action = "取消检查"; break;
    case State::Current:
        title = "已是最新版本"; detail = "当前版本 " FRAMEVIEWER_VERSION; break;
    case State::Downloading:
        title = "正在下载 FrameViewer " + release.version;
        detail = QString("%1%  ·  %2 / %3 MiB  ·  可以继续审阅")
                     .arg(percent).arg(m_service->received() / 1048576., 0, 'f', 1)
                     .arg(release.size / 1048576., 0, 'f', 1);
        action = "取消下载";
        break;
    case State::Downloaded:
    case State::Prepared:
        title = QString("FrameViewer %1 已就绪").arg(release.version);
        detail = "当前版本 " FRAMEVIEWER_VERSION "。更新会关闭所有标签页并重启应用。未保存的工程会逐一询问，取消保存提示可中止重启。";
        action = "更新并重启";
        break;
    case State::Preparing:
        title = "正在验证新版应用…"; detail = "正在解压并检查启动。关闭此窗口可以推迟重启。"; break;
    case State::Failed:
        title = "更新未完成"; detail = m_service->error(); action = "重试"; break;
    }
    m_title->setText(title);
    m_description->setText(detail);
    m_progress->setVisible(busy || state == State::Checking || state == State::Preparing);
    m_progress->setRange(0, busy ? 100 : 0);
    m_progress->setValue(percent);
    m_later->setText(ready || state == State::Preparing ? "稍后" : busy ? "后台下载" : "关闭");
    m_action->setVisible(!action.isEmpty());
    m_action->setText(action);
    m_dialog->adjustSize();
}
}
