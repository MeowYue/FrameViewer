#include "Diagnostics.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QStandardPaths>
#include <QSysInfo>

extern "C" {
#include <libavutil/log.h>
}

#include <cstdio>
#include <mutex>

namespace fv {
namespace {
constexpr qint64 maxFileSize = 2 * 1024 * 1024;
std::mutex handlerMutex;

void ffmpegMessage(void *source, int level, const char *format, va_list args) {
    const int severity = level >= 0 ? level & 0xff : level;
    if (severity <= AV_LOG_WARNING) {
        char buffer[4096]{};
        int prefix = 1;
        va_list copy;
        va_copy(copy, args);
        av_log_format_line2(source, level, format, copy, buffer, sizeof(buffer), &prefix);
        va_end(copy);
        const QString message = QString::fromUtf8(buffer).trimmed();
        if (!message.isEmpty()) {
            QMessageLogger logger(nullptr, 0, nullptr, "ffmpeg");
            if (severity <= AV_LOG_ERROR) logger.critical("%s", qUtf8Printable(message));
            else logger.warning("%s", qUtf8Printable(message));
        }
        return;
    }
    av_log_default_callback(source, level, format, args);
}
} // namespace

Diagnostics *Diagnostics::active = nullptr;

QString logDirectory() {
    const auto session = qEnvironmentVariable("FRAMEVIEWER_LOG_DIR");
    if (QDir::isAbsolutePath(session))
        return session;
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("logs");
}

Diagnostics::Diagnostics(const QString &directory) {
    QDir dir(directory);
    if (dir.mkpath(".")) {
        // Each live instance holds its own slot. Subsequent launches reuse the
        // first available slot, including its rotated history.
        for (int slot = 1; ; ++slot) {
            const auto name = slot == 1 ? QString("FrameViewer") : QString("FrameViewer-%1").arg(slot);
            file.setFileName(dir.filePath(name + ".log"));
            lease = std::make_unique<QLockFile>(file.fileName() + ".lock");
            lease->setStaleLockTime(0);
            if (lease->tryLock()) {
                if (file.open(QIODevice::WriteOnly | QIODevice::Append)) break;
                lease.reset();
                break;
            }
            if (lease->error() != QLockFile::LockFailedError) break;
        }
    }
    if (!file.isOpen()) {
        std::fprintf(stderr, "FrameViewer could not open its diagnostic log in %s\n", qUtf8Printable(directory));
        return;
    }
    append("INFO", "app", QString("Startup | %1 | %2 | Qt %3 | PID %4")
               .arg(QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture(), qVersion())
               .arg(QCoreApplication::applicationPid()));
    std::lock_guard lock(handlerMutex);
    active = this;
    previous = qInstallMessageHandler(qtMessage);
    av_log_set_callback(ffmpegMessage);
}

Diagnostics::~Diagnostics() {
    std::lock_guard lock(handlerMutex);
    if (active == this) {
        av_log_set_callback(av_log_default_callback);
        qInstallMessageHandler(previous);
        active = nullptr;
    }
}

void Diagnostics::qtMessage(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    QtMessageHandler downstream = nullptr;
    {
        // A callback already fetched by another thread can enter after the
        // handler has been uninstalled. The same lock covers the file lifetime.
        std::lock_guard lock(handlerMutex);
        if (active) {
            downstream = active->previous;
            if (type == QtWarningMsg || type == QtCriticalMsg || type == QtFatalMsg) {
                const char *level = type == QtWarningMsg ? "WARN" : type == QtFatalMsg ? "FATAL" : "ERROR";
                active->append(level, context.category ? context.category : "qt", message);
            }
        }
    }
    if (downstream) downstream(type, context, message);
    else std::fprintf(stderr, "%s\n", qUtf8Printable(qFormatLogMessage(type, context, message)));
}

void Diagnostics::append(const char *level, const char *category, const QString &message) {
    const QByteArray entry = QString("%1 [%2] [%3] %4\n")
            .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),
                 QString::fromLatin1(level), QString::fromUtf8(category), message.left(16384)).toUtf8();
    if (file.size() + entry.size() > maxFileSize) {
        file.close();
        const auto current = file.fileName();
        const auto backup = current + ".1";
        if (QFile::exists(backup)) QFile::remove(backup);
        if (!QFile::rename(current, backup))
            std::fprintf(stderr, "FrameViewer could not rotate %s\n", qUtf8Printable(current));
    }
    if (!file.isOpen() && !file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        std::fprintf(stderr, "FrameViewer could not reopen %s\n", qUtf8Printable(file.fileName()));
        return;
    }
    if (file.write(entry) != entry.size() || !file.flush())
        std::fprintf(stderr, "FrameViewer could not write %s\n", qUtf8Printable(file.fileName()));
}
} // namespace fv
