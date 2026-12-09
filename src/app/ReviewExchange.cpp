#include "ReviewExchange.h"
#include "ReviewInbox.h"
#include "ReviewPackage.h"

#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace fv {
namespace {
ReviewExchange *activeReceiver = nullptr;
constexpr qint64 maxJson = 32 * 1024;
constexpr qint64 chunkSize = 256 * 1024;

QString configPath() {
    auto folder = qEnvironmentVariable("FRAMEVIEWER_PROFILE_DIR");
    if (folder.isEmpty()) folder = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return QDir(folder).filePath("review-exchange.json");
}
QString computerName() {
    const auto name = QHostInfo::localHostName().trimmed();
    return name.isEmpty() ? QStringLiteral("FrameViewer") : name.left(160);
}
bool validName(const QString &name) {
    return !name.isEmpty() && name.size() <= 160 &&
           std::none_of(name.cbegin(), name.cend(), [](QChar c) { return c.category() == QChar::Other_Control; });
}
QString loadDeviceId() {
    const auto dir = QFileInfo(configPath()).absoluteDir();
    const auto path = dir.filePath("review-receiver-id");
    QFile existing(path);
    if (existing.exists()) {
        if (!existing.open(QIODevice::ReadOnly) || existing.size() > 128) return {};
        const auto id = QUuid(QString::fromLatin1(existing.readAll().trimmed()));
        return id.isNull() ? QString() : id.toString(QUuid::WithoutBraces);
    }
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSaveFile file(path);
    const auto bytes = id.toLatin1();
    if (!dir.mkpath(".") || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit()) return {};
    return id;
}
QString requestError(int status) {
    if (status == 401 || status == 403) return QStringLiteral("服务器拒绝了授权，请检查交换令牌。");
    return status ? QString("交换服务器返回 HTTP %1。").arg(status)
                  : QStringLiteral("未能连接交换服务器，请检查地址和网络。");
}
}

QUrl exchangeOrigin(const QString &address) {
    const auto input = address.trimmed();
    const bool bare = !input.contains("://");
    QHostAddress ip;
    QUrl url;
    if (bare && ip.setAddress(input)) {
        url.setScheme("http");
        url.setHost(ip.toString());
    } else {
        url = QUrl((bare ? QStringLiteral("http://") : QString()) + input, QUrl::StrictMode);
    }
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") ||
        url.authority().contains('@') || url.hasQuery() || url.hasFragment() ||
        (!url.path().isEmpty() && url.path() != "/") ||
        !ip.setAddress(url.host()) || !ip.scopeId().isEmpty() || url.port() == 0)
        return {};
    url.setHost(ip.toString());
    url.setPath({});
    const int port = url.port(bare ? 45782 : (url.scheme() == "https" ? 443 : 80));
    url.setPort(port == (url.scheme() == "https" ? 443 : 80) ? -1 : port);
    return url;
}

bool validExchangeToken(const QByteArray &token) {
    return !token.isEmpty() && token.size() <= 1024 &&
           std::all_of(token.cbegin(), token.cend(), [](char c) { return c >= 33 && c <= 126; });
}

ReviewExchange::ReviewExchange(ReviewInbox &inbox) : m_inbox(inbox) {
    activeReceiver = this;
    m_name = computerName();
    m_network.setProxy(QNetworkProxy::NoProxy);
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, &ReviewExchange::poll);
    m_environment = qEnvironmentVariableIsSet("FRAMEVIEWER_EXCHANGE_URL") ||
                    qEnvironmentVariableIsSet("FRAMEVIEWER_EXCHANGE_TOKEN");
    if (m_environment) {
        const auto overrideName = qEnvironmentVariable("FRAMEVIEWER_EXCHANGE_NAME").trimmed();
        if (!overrideName.isEmpty()) m_name = overrideName;
        apply(true, exchangeOrigin(qEnvironmentVariable("FRAMEVIEWER_EXCHANGE_URL")),
              qgetenv("FRAMEVIEWER_EXCHANGE_TOKEN"));
        return;
    }
    QFile file(configPath());
    if (!file.exists()) { setStatus("未启用"); return; }
    if (!file.open(QIODevice::ReadOnly) || file.size() > maxJson) {
        setStatus("无法读取交换服务器配置。");
        return;
    }
    const auto config = QJsonDocument::fromJson(file.readAll()).object();
    const auto savedName = config["display_name"].toString().trimmed();
    if (!savedName.isEmpty()) m_name = savedName;
    apply(config["enabled"].toBool(), exchangeOrigin(config["address"].toString()),
          config["token"].toString().toUtf8());
}

ReviewExchange::~ReviewExchange() {
    cancel();
    activeReceiver = nullptr;
}
ReviewExchange *ReviewExchange::instance() { return activeReceiver; }

bool ReviewExchange::configure(bool enabled, const QString &address, const QByteArray &token, const QString &name, QString &error) {
    if (m_environment) { error = "交换服务器连接由启动环境设置。"; return false; }
    const auto origin = exchangeOrigin(address);
    if ((enabled || !address.trimmed().isEmpty()) && origin.isEmpty()) {
        error = "请输入交换服务器的 IP 地址，可指定端口或 HTTP(S) 地址。";
        return false;
    }
    if ((enabled || !token.isEmpty()) && !validExchangeToken(token)) {
        error = "请输入有效的交换服务器令牌。";
        return false;
    }
    const auto chosen = name.trimmed().isEmpty() ? computerName() : name.trimmed().normalized(QString::NormalizationForm_C);
    if (!validName(chosen)) { error = "接收端名称需为 1 至 160 个字符，且不能包含控制字符。"; return false; }
    const auto path = configPath();
    QSaveFile file(path);
    const auto data = QJsonDocument(QJsonObject{{"enabled", enabled}, {"address", origin.toString()},
                                                {"display_name", chosen}, {"token", QString::fromUtf8(token)}}).toJson(QJsonDocument::Compact);
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !file.open(QIODevice::WriteOnly) ||
        !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
        file.write(data) != data.size() || !file.commit()) {
        error = "无法保存交换服务器配置。";
        return false;
    }
    m_name = chosen;
    apply(enabled, origin, token);
    return true;
}

void ReviewExchange::apply(bool enabled, const QUrl &origin, const QByteArray &token) {
    cancel();
    m_origin = origin;
    m_token = token;
    m_enabled = enabled;
    m_ip.clear();
    m_named = false;
    m_backoff = 2000;
    if (!enabled) { setStatus("未启用"); return; }
    if (origin.isEmpty() || !validExchangeToken(token)) { setStatus("交换服务器地址或令牌无效。"); return; }
    if (!validName(m_name)) { setStatus("接收端名称无效。"); return; }
    m_deviceId = loadDeviceId();
    if (m_deviceId.isEmpty()) { setStatus("无法读取或保存本机审阅标识，请检查配置目录。"); return; }
    setStatus("正在连接服务器…");
    m_poll.start(0);
}

void ReviewExchange::cancel() {
    ++m_generation;
    m_poll.stop();
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    if (!m_transfer.isEmpty()) {
        m_inbox.abort(m_transfer);
        m_transfer.clear();
    }
}

void ReviewExchange::setStatus(const QString &message) {
    m_status = message;
    emit statusChanged();
}
void ReviewExchange::idle(int delay) {
    m_backoff = 2000;
    setStatus(m_named ? "已连接，可按电脑名收件" : "已连接，此服务器只支持按 IP 收件");
    m_poll.start(delay);
}
void ReviewExchange::retry(const QString &message) {
    m_ip.clear();
    setStatus(message + QString(" %1 秒后重试。").arg(m_backoff / 1000));
    m_poll.start(m_backoff);
    m_backoff = qMin(60000, m_backoff * 2);
}
QNetworkRequest ReviewExchange::request(const QString &path) const {
    QUrl url = m_origin;
    url.setPath(path);
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", "Bearer " + m_token);
    req.setRawHeader("FrameViewer-Receiver-Id", m_deviceId.toLatin1());
    req.setRawHeader("FrameViewer-Receiver-Name", m_name.toUtf8().toBase64());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setTransferTimeout(30000);
    return req;
}
void ReviewExchange::jsonRequest(const QString &path, bool post, JsonReply callback) {
    auto req = request(path);
    req.setRawHeader("Accept", "application/json");
    if (post) req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    auto *reply = post ? m_network.post(req, "{}") : m_network.get(req);
    m_reply = reply;
    reply->setReadBufferSize(maxJson + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        if (reply->bytesAvailable() > maxJson) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, callback = std::move(callback)] {
        m_reply = nullptr;
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto error = reply->error();
        const auto data = reply->isOpen() ? reply->read(maxJson + 1) : QByteArray{};
        reply->deleteLater();
        if (status < 200 || status >= 300 || error != QNetworkReply::NoError || data.size() > maxJson) {
            retry(requestError(error != QNetworkReply::NoError && status < 400 ? 0 : status));
            return;
        }
        callback(status, QJsonDocument::fromJson(data).object());
    });
}

void ReviewExchange::poll() {
    if (!m_ip.isEmpty()) { nextReview(); return; }
    jsonRequest("/v1/whoami", false, [this](int, const QJsonObject &body) {
        const QHostAddress address(body["ip"].toString());
        if (address.isNull()) { retry("服务器未返回有效的目标机 IP。"); return; }
        m_named = body["receiver_id"].toString() == m_deviceId;
        m_ip = address.toString();
        emit statusChanged();
        nextReview();
    });
}
void ReviewExchange::nextReview() {
    jsonRequest("/v1/inbox/next", false, [this](int status, const QJsonObject &body) {
        if (status == 204) { idle(3000); return; }
        const auto id = body["review_id"].toString();
        if (QUuid::fromString(id).isNull() || QUuid::fromString(id).toString(QUuid::WithoutBraces) != id) {
            retry("服务器返回的审阅编号无效。");
            return;
        }
        if (m_inbox.delivered(m_origin.toString(), id)) { confirm(id, true); return; }
        const auto title = body["title"].toString();
        const auto bytes = body["size_bytes"].toInteger(-1);
        if (title.trimmed().isEmpty() || title.size() > 256 || bytes < 1 || bytes > maxReviewPackageBytes) {
            confirm(id, false);
            return;
        }
        download(id, title, bytes, body.value("submitted_at").toInteger(-1));
    });
}

void ReviewExchange::download(const QString &id, const QString &title, qint64 size, qint64 submittedAt) {
    QString error;
    m_transfer = m_inbox.reserve(title, size, error, m_origin.toString(), id, submittedAt);
    if (m_transfer.isEmpty() || !m_inbox.start(m_transfer, size, error)) {
        if (!m_transfer.isEmpty()) m_inbox.abort(m_transfer);
        m_transfer.clear();
        retry("无法在本机准备收件：" + error);
        return;
    }
    setStatus("正在接收审阅");
    auto req = request("/v1/inbox/" + id + "/package");
    req.setRawHeader("Accept-Encoding", "identity");
    auto *reply = m_network.get(req);
    m_reply = reply;
    reply->setReadBufferSize(chunkSize);
    auto drain = [this, reply, size]() {
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) return;
        bool validLength;
        const auto length = reply->rawHeader("Content-Length").toLongLong(&validLength);
        if (!validLength || length != size) { reply->abort(); return; }
        while (reply->bytesAvailable() > 0) {
            const auto chunk = reply->read(chunkSize);
            QString error;
            if (chunk.isEmpty() || !m_inbox.append(m_transfer, chunk, error)) {
                reply->setProperty("diskError", error);
                reply->abort();
                return;
            }
        }
    };
    connect(reply, &QNetworkReply::metaDataChanged, this, [reply, size] {
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (code >= 200 && (code != 200 || reply->rawHeader("Content-Length").toLongLong() != size))
            reply->abort();
    });
    connect(reply, &QNetworkReply::readyRead, this, drain);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, size] {
        m_reply = nullptr;
        const auto local = std::exchange(m_transfer, QString{});
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto diskError = reply->property("diskError").toString();
        const bool received = reply->error() == QNetworkReply::NoError && code == 200 &&
                              reply->rawHeader("Content-Length").toLongLong() == size;
        reply->deleteLater();
        if (!received) {
            m_inbox.abort(local);
            retry(diskError.isEmpty() ? requestError(code == 200 ? 0 : code) : diskError);
            return;
        }
        setStatus("正在校验审阅包");
        const auto generation = m_generation;
        m_inbox.finishChecked(local, [guard = QPointer(this), generation, id](ReceiveResult result, QString error) {
            if (!guard || guard->m_generation != generation) return;
            if (result == ReceiveResult::Retry) { guard->retry(error); return; }
            guard->confirm(id, result == ReceiveResult::Delivered);
        });
    });
}

void ReviewExchange::confirm(const QString &id, bool accepted) {
    jsonRequest("/v1/inbox/" + id + (accepted ? "/ack" : "/reject"), true,
                [this](int, const QJsonObject &) { idle(0); });
}
} // namespace fv
