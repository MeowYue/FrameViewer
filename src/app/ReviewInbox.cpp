#include "ReviewInbox.h"
#include "ReviewPackage.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTimer>
#include <QTimeZone>
#include <QUuid>
#include <algorithm>

namespace fv {
namespace {
bool reject(QString &error, const QString &reason) {
    error = reason;
    return false;
}
QString defaultDirectory() {
    const auto override = qEnvironmentVariable("FRAMEVIEWER_INBOX_DIR");
    return override.isEmpty()
        ? QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("ReviewInbox")
        : override;
}
QString projectFile(const QString &title) { return reviewFileName(title) + ".frameview"; }
QDateTime submissionTime(qint64 seconds) {
    // Ignore absent or unrepresentable wire dates; the local download time is a separate event.
    if (seconds < 0 || seconds > 253402300799LL) return {}; // Through 9999-12-31 UTC.
    return QDateTime::fromSecsSinceEpoch(seconds, QTimeZone::utc());
}
bool writeReceipt(const QString &directory, const ReviewInboxItem &item, QString &error) {
    QSaveFile file(QDir(directory).filePath("receipt.json"));
    QJsonObject receipt{
        {"version", 1}, {"title", item.title}, {"received_at", item.receivedAt.toString(Qt::ISODateWithMs)},
        {"bytes", item.total}, {"unread", item.unread}
    };
    if (item.submittedAt.isValid()) receipt.insert("submitted_at", item.submittedAt.toSecsSinceEpoch());
    if (!item.exchangeId.isEmpty()) {
        receipt.insert("exchange_origin", item.exchangeOrigin);
        receipt.insert("exchange_id", item.exchangeId);
    }
    const auto content = QJsonDocument(receipt).toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size() || !file.commit())
        return reject(error, file.errorString());
    return true;
}
}

struct ReviewInbox::Transfer {
    ReviewInboxItem item;
    std::unique_ptr<QLockFile> lease;
    std::unique_ptr<QTemporaryDir> stage;
    QFile file;
    QElapsedTimer notified;
};

ReviewInbox::ReviewInbox(QObject *parent, const QString &directory)
    : QObject(parent), m_directory(directory.isEmpty() ? defaultDirectory() : directory) {
    m_workers.setMaxThreadCount(2);
    const QDir root(m_directory);
    // A process killed during an upload may leave gigabytes in its partial
    // directory. Ignore recent preparations and any directory in active use.
    for (const auto &folder : root.entryInfoList({".receiving-*"}, QDir::Dirs | QDir::Hidden | QDir::NoSymLinks)) {
        if (folder.lastModified().secsTo(QDateTime::currentDateTime()) < 60) continue;
        QLockFile lease(folder.absoluteFilePath() + ".lock");
        lease.setStaleLockTime(0);
        if (lease.tryLock()) QDir(folder.absoluteFilePath()).removeRecursively();
    }
    for (const auto &id : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (QUuid::fromString(id).isNull()) continue;
        const QDir stored(root.filePath(id));
        QFile file(stored.filePath("receipt.json"));
        if (file.size() > 64 * 1024 || !file.open(QIODevice::ReadOnly)) continue;
        const auto object = QJsonDocument::fromJson(file.readAll()).object();
        if (object["version"].toInt() != 1) continue;
        ReviewInboxItem row;
        row.title = object["title"].toString();
        row.receivedAt = QDateTime::fromString(object["received_at"].toString(), Qt::ISODateWithMs);
        row.submittedAt = submissionTime(object.value("submitted_at").toInteger(-1));
        row.total = row.received = object["bytes"].toInteger();
        row.id = id;
        row.exchangeOrigin = object["exchange_origin"].toString();
        row.exchangeId = object["exchange_id"].toString();
        row.ready = true;
        row.unread = object["unread"].toBool(true);
        row.projectPath = stored.filePath(projectFile(row.title));
        if (row.receivedAt.isValid() && QFileInfo(row.projectPath).isFile()) m_delivered.insert(id, row);
    }
}
ReviewInbox::~ReviewInbox() { m_workers.waitForDone(); }

QList<ReviewInboxItem> ReviewInbox::items() const {
    auto rows = m_delivered.values();
    for (const auto &upload : m_transfers)
        if (upload->stage) rows.append(upload->item);
    std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) {
        return a.receivedAt != b.receivedAt ? a.receivedAt > b.receivedAt : a.id > b.id;
    });
    return rows;
}
int ReviewInbox::unreadCount() const {
    return int(std::count_if(m_delivered.cbegin(), m_delivered.cend(), [](const auto &item) { return item.unread; }));
}
bool ReviewInbox::markRead(const QString &id, QString &error) {
    auto it = m_delivered.find(id);
    if (it == m_delivered.end()) return reject(error, "Unknown review.");
    if (!it->unread) return true;
    auto updated = it.value();
    updated.unread = false;
    if (!writeReceipt(QDir(m_directory).filePath(id), updated, error)) return false;
    it.value() = updated;
    emit changed();
    return true;
}
bool ReviewInbox::delivered(const QString &origin, const QString &remoteId) const {
    return !remoteId.isEmpty() && std::any_of(m_delivered.cbegin(), m_delivered.cend(), [&](const auto &row) {
        return row.exchangeId == remoteId && row.exchangeOrigin == origin;
    });
}
QString ReviewInbox::reserve(const QString &title, qint64 total, QString &error,
                             const QString &origin, const QString &remoteId, qint64 submittedAt) {
    if (title.trimmed().isEmpty() || title.size() > 256 || total <= 0 || total > maxReviewPackageBytes) {
        error = "Supply a review title of 1–256 characters and the exact positive file length (up to 1 TiB).";
        return {};
    }
    if (m_transfers.size() >= 32) {
        error = "Too many pending uploads. Retry when another upload completes.";
        return {};
    }
    if (!remoteId.isEmpty() && (delivered(origin, remoteId) ||
        std::any_of(m_transfers.cbegin(), m_transfers.cend(), [&](const auto &transfer) {
            return transfer->item.exchangeId == remoteId && transfer->item.exchangeOrigin == origin;
        }))) {
        error = "This review is already being received.";
        return {};
    }
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto upload = std::make_shared<Transfer>();
    upload->item.id = id;
    upload->item.exchangeOrigin = origin;
    upload->item.exchangeId = remoteId;
    upload->item.submittedAt = submissionTime(remoteId.isEmpty() ? QDateTime::currentSecsSinceEpoch() : submittedAt);
    upload->item.title = title.trimmed();
    upload->item.total = total;
    m_transfers.insert(id, upload);
    QTimer::singleShot(5 * 60 * 1000, this, [this, id] {
        auto current = m_transfers.value(id);
        if (current && !current->stage) m_transfers.remove(id);
    });
    return id;
}
bool ReviewInbox::start(const QString &id, qint64 total, QString &error) {
    const auto upload = m_transfers.value(id);
    if (!upload || upload->stage || upload->item.total != total)
        return reject(error, "Upload is unknown, already started, or the length does not match the reservation.");
    if (!QDir().mkpath(m_directory)) return reject(error, "Could not create the review inbox.");
    const QStorageInfo disk(m_directory);
    if (disk.isValid() && disk.bytesAvailable() >= 0 && disk.bytesAvailable() < total)
        return reject(error, "Insufficient disk space for the incoming package.");
    auto stage = std::make_unique<QTemporaryDir>(QDir(m_directory).filePath(".receiving-XXXXXX"));
    if (!stage->isValid()) return reject(error, stage->errorString());
    auto lease = std::make_unique<QLockFile>(stage->path() + ".lock");
    lease->setStaleLockTime(0);
    if (!lease->tryLock()) return reject(error, "Could not reserve the review staging directory.");
    upload->file.setFileName(stage->filePath("original.frameviewpkg"));
    if (!upload->file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return reject(error, upload->file.errorString());
    upload->lease = std::move(lease);
    upload->stage = std::move(stage);
    upload->item.receivedAt = QDateTime::currentDateTimeUtc();
    upload->notified.start();
    emit changed();
    return true;
}
bool ReviewInbox::append(const QString &id, QByteArrayView bytes, QString &error) {
    const auto upload = m_transfers.value(id);
    if (!upload || !upload->file.isOpen() || upload->item.verifying ||
        bytes.size() > upload->item.total - upload->item.received)
        return reject(error, "Invalid review upload or excess data.");
    if (upload->file.write(bytes.data(), bytes.size()) != bytes.size()) return reject(error, upload->file.errorString());
    upload->item.received += bytes.size();
    if (upload->notified.elapsed() >= 100 || upload->item.received == upload->item.total) {
        upload->notified.restart();
        emit changed();
    }
    return true;
}
void ReviewInbox::finish(const QString &id, std::function<void(bool, QString)> done) {
    finishChecked(id, [done = std::move(done)](ReceiveResult result, QString error) {
        done(result == ReceiveResult::Delivered, std::move(error));
    });
}
void ReviewInbox::finishChecked(const QString &id, std::function<void(ReceiveResult, QString)> done) {
    const auto upload = m_transfers.value(id);
    if (!upload || upload->item.verifying || !upload->file.isOpen()) {
        done(ReceiveResult::Retry, "Upload is not active.");
        return;
    }
    if (upload->item.received != upload->item.total || !upload->file.flush()) {
        abort(id);
        done(ReceiveResult::Retry, "Incomplete review upload or disk write failure.");
        return;
    }
    upload->file.close();
    upload->item.verifying = true;
    emit changed();
    const auto folder = upload->stage->path();
    const auto destination = QDir(m_directory).filePath(id);
    auto row = upload->item;
    row.ready = row.unread = true;
    row.verifying = false;
    row.projectPath = QDir(destination).filePath(projectFile(row.title));
    // Integrity verification and decompression can read several gigabytes. All
    // staging files stay private until the complete directory is renamed.
    m_workers.start([this, row, folder, destination, done = std::move(done)] {
        QString error;
        QByteArray digest;
        const QDir stage(folder);
        bool invalidPackage = false;
        bool ok = extractReviewPackage(stage.filePath("original.frameviewpkg"), stage.filePath(projectFile(row.title)), digest, error, &invalidPackage)
                  && writeReceipt(folder, row, error);
        if (ok && !QDir().rename(folder, destination)) ok = reject(error, "Could not publish the received package.");
        const auto result = ok ? ReceiveResult::Delivered : invalidPackage ? ReceiveResult::InvalidPackage : ReceiveResult::Retry;
        QMetaObject::invokeMethod(this, [this, row, result, error, done] {
            const bool ok = result == ReceiveResult::Delivered;
            if (ok) {
                m_transfers.value(row.id)->stage->setAutoRemove(false);
                m_delivered.insert(row.id, row);
            } else {
                qWarning().noquote() << "Review package rejected:" << error;
            }
            m_transfers.remove(row.id);
            emit changed();
            if (ok) emit reviewReceived(row.id);
            done(result, error);
        }, Qt::QueuedConnection);
    });
}
void ReviewInbox::abort(const QString &id) {
    const auto current = m_transfers.value(id);
    if (current && !current->item.verifying) {
        m_transfers.remove(id);
        if (current->stage) emit changed();
    }
}
}
