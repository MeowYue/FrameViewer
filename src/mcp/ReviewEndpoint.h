#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#ifdef Q_OS_WIN
#include <QCryptographicHash>
#else
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fv {

inline QString reviewEndpointName() {
    const QString custom = qEnvironmentVariable("FRAMEVIEWER_MCP_ENDPOINT");
    if (!custom.isEmpty()) return custom;
#ifdef Q_OS_WIN
    const auto user = QDir::fromNativeSeparators(QDir::homePath()).toLower().toUtf8();
    const auto hash = QCryptographicHash::hash(user, QCryptographicHash::Sha256).toHex().left(20);
    return QStringLiteral("FrameViewer-") + QString::fromLatin1(hash);
#else
    return QStringLiteral("/tmp/frameviewer-%1/review.sock").arg(geteuid());
#endif
}

// Some Unix platforms ignore access modes on socket files, so the containing
// directory itself must be private. Also reject paths planted by another user.
inline bool prepareReviewEndpoint(QString &error) {
#ifndef Q_OS_WIN
    const auto endpoint = reviewEndpointName();
    const auto directory = QFile::encodeName(QFileInfo(endpoint).absolutePath());
    struct stat info{};
    if ((::mkdir(directory.constData(), 0700) != 0 && errno != EEXIST) ||
        ::lstat(directory.constData(), &info) != 0 || !S_ISDIR(info.st_mode) ||
        info.st_uid != geteuid() || (info.st_mode & 0777) != 0700) {
        error = QStringLiteral("MCP socket requires a private, user-owned directory: %1")
                    .arg(QFile::decodeName(directory));
        return false;
    }
    // Stale socket cleanup in the GUI must never unlink a file or symlink.
    if (::lstat(QFile::encodeName(endpoint).constData(), &info) == 0) {
        if (S_ISSOCK(info.st_mode) && info.st_uid == geteuid()) return true;
        error = QStringLiteral("MCP endpoint is occupied by another file: %1").arg(endpoint);
        return false;
    }
    if (errno != ENOENT) {
        error = QStringLiteral("Cannot access the MCP endpoint: %1").arg(endpoint);
        return false;
    }
#else
    Q_UNUSED(error);
#endif
    return true;
}

} // namespace fv
