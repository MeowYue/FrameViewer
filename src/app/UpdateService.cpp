#include "UpdateService.h"
#include "UpdateArchive.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QVersionNumber>
#include <QtConcurrentRun>
#include <utility>

namespace fv {
namespace {
constexpr auto latest = "https://api.github.com/repos/MeowYue/FrameViewer/releases/latest";
constexpr qint64 metadataLimit = 2 * 1024 * 1024;
constexpr qint64 archiveLimit = 512 * 1024 * 1024;

QString installedHelper(const QString &target) {
#ifdef Q_OS_MACOS
    return target + "/Contents/Helpers/" + helperName();
#else
    return QDir(target).filePath(helperName());
#endif
}

QString prepareFiles(const QTemporaryDir &dir, const UpdateRelease &release, const QString &target) {
    // Recheck the downloaded file after the user has chosen to install it.
    QFile file(dir.filePath("release.zip"));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || file.size() != release.size ||
        !hash.addData(&file) || hash.result() != release.sha256)
        return "更新包校验失败，请重新下载。";
    file.close();
    QString error;
    const auto payload = dir.filePath("payload");
    if (!stageUpdateArchive(file.fileName(), payload, release.version, error))
        return error.isEmpty() ? QStringLiteral("无法解压更新包。") : error;
    if (!file.remove()) return "无法清理更新包，请检查目录权限。";

    // Use the currently installed helper, independent of the candidate binaries.
    const auto helper = dir.filePath(helperName());
    if (!QFile::copy(installedHelper(target), helper) || !QFileInfo(helper).isExecutable())
        return "无法准备更新助手，请确认应用目录可写。";
    QProcess probe;
    probe.setWorkingDirectory(payload);
#ifdef Q_OS_MACOS
    const auto program = payload + "/FrameViewer.app/Contents/MacOS/FrameViewer";
#else
    const auto program = payload + "/FrameViewer.exe";
#endif
    probe.start(program, {"--verify-update", release.version});
    if (!probe.waitForFinished(30000) || probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0)
        return "新版启动自检失败，已保留当前版本。";
    return {};
}
}

QString updateAssetName() {
#if defined(Q_OS_MACOS) && defined(Q_PROCESSOR_ARM_64)
    return QStringLiteral("FrameViewer-macos-arm64.zip");
#elif defined(Q_OS_WIN) && defined(Q_PROCESSOR_X86_64)
    return QStringLiteral("FrameViewer-windows-x64.zip");
#else
    return {};
#endif
}

QString helperName() {
#ifdef Q_OS_WIN
    return QStringLiteral("FrameViewerUpdater.exe");
#else
    return QStringLiteral("FrameViewerUpdater");
#endif
}

QString installationPath() {
    if (updateAssetName().isEmpty()) return {};
    QDir dir(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    if (dir.dirName() != "MacOS" || !dir.cdUp() || dir.dirName() != "Contents" || !dir.cdUp() ||
        !dir.dirName().endsWith(".app") || dir.path().contains("/AppTranslocation/")) return {};
#elif defined(Q_OS_WIN)
    if (!dir.exists("FrameViewer-files.txt") || !dir.exists("FrameViewer-version.txt")) return {};
#endif
    const auto target = dir.canonicalPath();
    const QFileInfo helper(installedHelper(target));
    if (target.isEmpty() || dir.isRoot() || !helper.isFile() || helper.isSymLink() || !helper.isExecutable()) return {};
    return target;
}

QString updateReceiptKey(const QString &target) {
    return QStringLiteral("updates/pending-") +
        QString::fromLatin1(QCryptographicHash::hash(target.toUtf8(), QCryptographicHash::Sha256).toHex().left(20));
}

bool parseUpdateRelease(const QByteArray &json, const QString &current, const QString &assetName,
                        UpdateRelease &release, QString &error) {
    release = {};
    error.clear();
    const auto obj = QJsonDocument::fromJson(json).object();
    const auto tag = obj["tag_name"].toString();
    static const QRegularExpression stable(R"(^v(?:0|[1-9][0-9]{0,7})(?:\.(?:0|[1-9][0-9]{0,7})){2}\z)");
    if (obj["draft"].toBool(true) || obj["prerelease"].toBool(true) || !stable.match(tag).hasMatch() ||
        !obj["assets"].isArray() || assetName.isEmpty()) {
        error = "未取得有效的 GitHub 正式版本信息。";
        return false;
    }
    const QString version = tag.mid(1);
    if (QVersionNumber::fromString(version) <= QVersionNumber::fromString(current)) return true;
    const auto expected = QStringLiteral("https://github.com/MeowYue/FrameViewer/releases/download/") + tag + "/" + assetName;
    const auto assets = obj["assets"].toArray();
    for (const auto &item : assets) {
        const auto a = item.toObject();
        if (a["name"].toString() != assetName) continue;
        const auto digest = a["digest"].toString();
        static const QRegularExpression sha(R"(^sha256:[0-9A-Fa-f]{64}\z)");
        const auto size = a["size"].toInteger(-1);
        if (!release.version.isEmpty() || a["state"].toString() != "uploaded" ||
            a["browser_download_url"].toString() != expected || size <= 0 || size > archiveLimit ||
            !sha.match(digest).hasMatch()) {
            error = "更新包地址、大小或 SHA-256 校验信息无效。";
            return false;
        }
        release = {version, QUrl(expected), QByteArray::fromHex(digest.mid(7).toLatin1()), size};
    }
    if (release.version.isEmpty()) error = "最新版本暂未提供当前平台的安装包。";
    return error.isEmpty();
}

bool trustedUpdateRedirect(const QUrl &url) {
    return url.isValid() && url.scheme() == "https" && url.port(443) == 443 && url.userInfo().isEmpty() &&
           (url.host() == "release-assets.githubusercontent.com" || url.host() == "objects.githubusercontent.com" ||
            url.host() == "github.com");
}

UpdateService::UpdateService(QNetworkAccessManager &network, QString target, QString version, QObject *parent)
    : QObject(parent), m_network(network), m_target(std::move(target)), m_version(std::move(version)) {}

void UpdateService::setState(State state) {
    m_state = state;
    emit changed();
}

void UpdateService::endRequest() {
    if (auto *reply = m_reply.data()) {
        m_reply.clear();
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    m_zip.close();
}

void UpdateService::fail(const QString &error) {
    m_error = error;
    endRequest();
    m_work.reset();
    qWarning().noquote() << "FrameViewer update:" << m_error;
    setState(State::Failed);
}

void UpdateService::check() {
    if (m_state != State::Idle && m_state != State::Current && m_state != State::Failed) return;
    m_release = {};
    m_error.clear();
    m_metadata.clear();
    m_received = 0;
    m_hash.reset();
    if (updateAssetName().isEmpty()) return fail("当前架构暂不支持自动更新。");
    setState(State::Checking);
    request(QUrl(QString::fromLatin1(latest)));
}

void UpdateService::cancel() {
    if (m_state != State::Checking && m_state != State::Downloading) return;
    endRequest();
    m_work.reset();
    m_release = {};
    setState(State::Idle);
}

void UpdateService::request(const QUrl &url) {
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "FrameViewer/" + m_version.toLatin1());
    req.setRawHeader("Accept", m_state == State::Checking ? "application/vnd.github+json" : "application/octet-stream");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setMaximumRedirectsAllowed(5);
    req.setTransferTimeout(45000);
    auto *reply = m_network.get(req);
    m_reply = reply;
    reply->setReadBufferSize(512 * 1024);
    connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl &redirect) {
        if (m_state != State::Downloading || !trustedUpdateRedirect(redirect))
            return fail("GitHub 返回了不受信任的更新地址。");
        reply->redirectAllowed();
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] { readAvailable(reply); });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { completed(reply); });
}

void UpdateService::readAvailable(QNetworkReply *reply) {
    if (reply != m_reply) return;
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        reply->readAll();
        return;
    }
    while (reply->bytesAvailable()) {
        const auto chunk = reply->read(256 * 1024);
        if (chunk.isEmpty()) break;
        if (m_state == State::Checking) {
            if (m_metadata.size() + chunk.size() > metadataLimit) return fail("版本信息过大。");
            m_metadata += chunk;
        } else {
            if (m_received + chunk.size() > m_release.size) return fail("更新包超过声明的文件大小。");
            if (m_zip.write(chunk) != chunk.size()) return fail("写入更新包失败，请检查剩余空间。");
            m_hash.addData(chunk);
            m_received += chunk.size();
        }
    }
    if (m_state == State::Downloading) emit changed();
}

void UpdateService::completed(QNetworkReply *reply) {
    if (reply != m_reply) return;
    readAvailable(reply);
    if (reply != m_reply) return;
    m_reply.clear();
    reply->deleteLater();
    const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || status != 200) {
        if (status == 403 || status == 429) return fail("GitHub 暂时限制了请求频率，请稍后再试。");
        return fail(status ? QString("GitHub 返回 HTTP %1，请稍后再试。").arg(status)
                           : QStringLiteral("无法连接 GitHub，请检查网络后重试。"));
    }
    if (m_state == State::Checking) {
        QString error;
        if (!parseUpdateRelease(m_metadata, m_version, updateAssetName(), m_release, error)) return fail(error);
        if (m_release.version.isEmpty()) return setState(State::Current);
        if (m_target.isEmpty()) return fail("当前运行位置不支持原位更新，请下载完整安装包。");
        const auto parent = QFileInfo(m_target).absoluteDir();
        m_work = std::make_shared<QTemporaryDir>(parent.filePath(".frameviewer-update-XXXXXX"));
        if (!m_work->isValid()) return fail("无法在安装位置创建更新目录，请将应用移到可写位置。");
        m_zip.setFileName(m_work->filePath("release.zip"));
        if (!m_zip.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail("无法在安装位置写入更新包。");
        setState(State::Downloading);
        request(m_release.archive);
        return;
    }
    if (m_received != m_release.size || !m_zip.flush() || m_hash.result() != m_release.sha256)
        return fail("更新包不完整或校验失败，已取消更新。");
    m_zip.close();
    setState(State::Downloaded);
}

void UpdateService::prepare() {
    if (m_state == State::Prepared) { emit prepared(); return; }
    if (m_state != State::Downloaded) return;
    setState(State::Preparing);
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
        const auto error = watcher->result();
        watcher->deleteLater();
        if (!error.isEmpty()) return fail(error);
        setState(State::Prepared);
        emit prepared();
    });
    watcher->setFuture(QtConcurrent::run([work = m_work, release = m_release, target = m_target] {
        return prepareFiles(*work, release, target);
    }));
}

bool UpdateService::launchHelper(QString &error) {
    if (m_state != State::Prepared || !m_work) {
        error = "更新包尚未准备好。";
        return false;
    }
    const auto path = m_work->path();
    const auto pid = QString::number(QCoreApplication::applicationPid());
    const auto key = updateReceiptKey(m_target);
    QSettings settings;
    settings.setValue(key, path);
    settings.sync();
    if (!QProcess::startDetached(m_work->filePath(helperName()), {"--wait-pid", pid, "--target", m_target}, path)) {
        settings.remove(key);
        error = "无法启动更新助手，当前版本将继续运行。";
        return false;
    }
    m_work->setAutoRemove(false);
    return true;
}
}
