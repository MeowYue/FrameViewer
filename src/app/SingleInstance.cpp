#include "SingleInstance.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

namespace fv {
namespace { constexpr int maxLaunchBytes = 256 * 1024; }

SingleInstance::Result SingleInstance::start(const QStringList &files, QString &error) {
    auto directory = qEnvironmentVariable("FRAMEVIEWER_PROFILE_DIR");
    if (directory.isEmpty()) directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir dir(directory);
    if (!dir.mkpath(".")) { error = "无法创建运行目录。"; return Failed; }
    const auto digest = QCryptographicHash::hash(dir.canonicalPath().toUtf8(), QCryptographicHash::Sha256)
                            .toHex().left(24);
    const QString name = "FrameViewer-open-" + QString::fromLatin1(digest);
    lock = std::make_unique<QLockFile>(dir.filePath("desktop-instance.lock"));
    lock->setStaleLockTime(0);
    const QByteArray message = QJsonDocument(QJsonArray::fromStringList(files)).toJson(QJsonDocument::Compact) + '\n';
    if (message.size() > maxLaunchBytes) { error = "一次打开的文件路径过多。"; return Failed; }
    QElapsedTimer clock;
    clock.start();
    do {
        if (lock->tryLock()) {
#ifndef Q_OS_WIN
            QLocalServer::removeServer(name);
#endif
            server.setSocketOptions(QLocalServer::UserAccessOption);
            connect(&server, &QLocalServer::newConnection, this, &SingleInstance::accept);
            if (server.listen(name)) return Primary;
            error = server.errorString();
            return Failed;
        }
        if (lock->error() != QLockFile::LockFailedError) break;
        QLocalSocket peer;
        peer.connectToServer(name);
        if (peer.waitForConnected(150)) {
            if (peer.write(message) == message.size() &&
                (peer.bytesToWrite() == 0 || peer.waitForBytesWritten(3000)) &&
                (peer.canReadLine() || peer.waitForReadyRead(5000)) && peer.readLine() == "OK\n")
                return Forwarded;
            break;
        }
        QThread::msleep(45);
    } while (clock.elapsed() < 6000);
    error = "无法将打开请求交给现有的 FrameViewer 窗口。";
    return Failed;
}

void SingleInstance::accept() {
    while (auto *peer = server.nextPendingConnection()) {
        connect(peer, &QLocalSocket::disconnected, peer, &QObject::deleteLater);
        QTimer::singleShot(6000, peer, &QLocalSocket::abort);
        peer->setReadBufferSize(maxLaunchBytes + 1);
        auto read = [this, peer] {
            if (peer->property("handled").toBool()) return;
            if (peer->bytesAvailable() > maxLaunchBytes) { peer->abort(); return; }
            if (!peer->canReadLine()) return;
            peer->setProperty("handled", true);
            auto data = QJsonDocument::fromJson(peer->readLine());
            if (!data.isArray()) { peer->abort(); return; }
            QStringList files;
            for (const auto &file : data.array()) {
                if (!file.isString() || !QFileInfo(file.toString()).isAbsolute()) { peer->abort(); return; }
                files << file.toString();
            }
            peer->write("OK\n");
            peer->flush();
            QTimer::singleShot(0, this, [this, files] { emit openRequested(files); });
        };
        connect(peer, &QLocalSocket::readyRead, peer, read);
        read();
    }
}
}
