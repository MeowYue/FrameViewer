#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QObject>
#include <QPointer>
#include <QTemporaryDir>
#include <QUrl>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;

namespace fv {

struct UpdateRelease {
    QString version;
    QUrl archive;
    QByteArray sha256;
    qint64 size = 0;
};

QString updateAssetName();
QString installationPath();
QString helperName();
QString updateReceiptKey(const QString &target);
bool parseUpdateRelease(const QByteArray &json, const QString &current, const QString &assetName,
                        UpdateRelease &release, QString &error);
bool trustedUpdateRedirect(const QUrl &url);

// One transfer per application, shared by every project tab.
class UpdateService final : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Checking, Current, Downloading, Downloaded, Preparing, Prepared, Failed };
    UpdateService(QNetworkAccessManager &network, QString target, QString version, QObject *parent = nullptr);
    void check();
    void cancel();
    void prepare();
    bool launchHelper(QString &error);
    State state() const { return m_state; }
    const QString &error() const { return m_error; }
    const UpdateRelease &release() const { return m_release; }
    qint64 received() const { return m_received; }
signals:
    void changed();
    void prepared();
private:
    void request(const QUrl &url);
    void readAvailable(QNetworkReply *reply);
    void completed(QNetworkReply *reply);
    void setState(State state);
    void fail(const QString &error);
    void endRequest();

    QNetworkAccessManager &m_network;
    const QString m_target, m_version;
    State m_state = State::Idle;
    UpdateRelease m_release;
    QPointer<QNetworkReply> m_reply;
    QByteArray m_metadata;
    QString m_error;
    std::shared_ptr<QTemporaryDir> m_work;
    QFile m_zip;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    qint64 m_received = 0;
};
}
