#pragma once

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QUrl>
#include <functional>

namespace fv {
class ReviewInbox;

QUrl exchangeOrigin(const QString &address);
bool validExchangeToken(const QByteArray &token);

class ReviewExchange final : public QObject {
    Q_OBJECT
public:
    explicit ReviewExchange(ReviewInbox &inbox);
    ~ReviewExchange() override;
    static ReviewExchange *instance();
    QUrl origin() const { return m_origin; }
    QByteArray token() const { return m_token; }
    QString targetIp() const { return m_ip; }
    QString displayName() const { return m_name; }
    QString status() const { return m_status; }
    bool enabled() const { return m_enabled; }
    bool environmentConfigured() const { return m_environment; }
    bool configure(bool enabled, const QString &address, const QByteArray &token, const QString &name, QString &error);

signals:
    void statusChanged();

private:
    using JsonReply = std::function<void(int, QJsonObject)>;
    void apply(bool enabled, const QUrl &origin, const QByteArray &token);
    void cancel();
    void poll();
    void nextReview();
    void download(const QString &id, const QString &title, qint64 size, qint64 submittedAt);
    void confirm(const QString &id, bool accepted);
    void jsonRequest(const QString &path, bool post, JsonReply callback);
    QNetworkRequest request(const QString &path) const;
    void retry(const QString &message);
    void setStatus(const QString &message);
    void idle(int delay);

    ReviewInbox &m_inbox;
    QNetworkAccessManager m_network;
    QTimer m_poll;
    QNetworkReply *m_reply = nullptr;
    QString m_transfer;
    QUrl m_origin;
    QByteArray m_token;
    QString m_ip, m_status, m_name, m_deviceId;
    bool m_named = false;
    int m_backoff = 2000;
    quint64 m_generation = 0;
    bool m_enabled = false;
    bool m_environment = false;
};
} // namespace fv
