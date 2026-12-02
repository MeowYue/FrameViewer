#pragma once

#include <QByteArrayView>
#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <functional>
#include <memory>

namespace fv {
struct ReviewInboxItem {
    QString id, title, projectPath;
    QString exchangeOrigin, exchangeId;
    QDateTime receivedAt, submittedAt;
    qint64 received = 0, total = 0;
    bool ready = false, unread = false, verifying = false;
};

enum class ReceiveResult { Delivered, InvalidPackage, Retry };

class ReviewInbox final : public QObject {
    Q_OBJECT
public:
    explicit ReviewInbox(QObject *parent = nullptr, const QString &directory = {});
    ~ReviewInbox() override;
    QList<ReviewInboxItem> items() const;
    int unreadCount() const;
    bool markRead(const QString &id, QString &error);
    QString reserve(const QString &title, qint64 total, QString &error,
                    const QString &exchangeOrigin = {}, const QString &exchangeId = {}, qint64 submittedAt = -1);
    bool delivered(const QString &exchangeOrigin, const QString &exchangeId) const;
    bool start(const QString &id, qint64 total, QString &error);
    bool append(const QString &id, QByteArrayView bytes, QString &error);
    void finish(const QString &id, std::function<void(bool, QString)> done);
    void finishChecked(const QString &id, std::function<void(ReceiveResult, QString)> done);
    void abort(const QString &id);
signals:
    void changed();
    void reviewReceived(const QString &id);
private:
    struct Transfer;
    QThreadPool m_workers;
    QString m_directory;
    QHash<QString, ReviewInboxItem> m_delivered;
    QHash<QString, std::shared_ptr<Transfer>> m_transfers;
};
}
