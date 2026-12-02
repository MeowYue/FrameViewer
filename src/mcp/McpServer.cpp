#include "McpServer.h"
#include "McpProtocol.h"
#include "app/ReviewControl.h"
#include "app/ReviewInbox.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHostInfo>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QPointer>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <array>
#include <utility>

namespace fv {
namespace {
McpServer *running = nullptr;
constexpr qsizetype headerLimit = 16 * 1024;
constexpr qsizetype messageLimit = 2 * 1024 * 1024;
constexpr qsizetype readWindow = 256 * 1024;

QString loadBearer(QString &error) {
    if (qEnvironmentVariableIsSet("FRAMEVIEWER_MCP_TOKEN")) {
        auto value = qEnvironmentVariable("FRAMEVIEWER_MCP_TOKEN");
        if (value.isEmpty() || value.size() > 1024 ||
            std::any_of(value.cbegin(), value.cend(), [](QChar c) { return c.unicode() < 33 || c.unicode() > 126; })) {
            error = "FRAMEVIEWER_MCP_TOKEN must be a nonempty printable ASCII bearer token.";
            return {};
        }
        return value;
    }
    const QString profile = qEnvironmentVariable("FRAMEVIEWER_PROFILE_DIR");
    QDir dir(profile.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) : profile);
    if (!dir.mkpath(".")) {
        error = "Cannot create the MCP configuration directory.";
        return {};
    }
    const auto path = dir.filePath("mcp.token");
    QFile existing(path);
    if (existing.exists()) {
        if (!existing.open(QIODevice::ReadOnly)) {
            error = "Cannot read the saved MCP token.";
            return {};
        }
        const auto value = existing.read(128).trimmed();
        if (!existing.atEnd() || value.size() != 43 || std::any_of(value.cbegin(), value.cend(), [](char c) {
                return !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '-' &&
                       c != '_';
            })) {
            error = "The saved MCP token file is invalid.";
            return {};
        }
        return QString::fromLatin1(value);
    }
    std::array<quint32, 8> bytes;
    QRandomGenerator::system()->fillRange(bytes.data(), bytes.size());
    const auto value = QByteArray(reinterpret_cast<const char *>(bytes.data()), sizeof(bytes))
                           .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
        file.write(value) != value.size() || !file.commit()) {
        error = "Cannot store the MCP token in the configuration directory.";
        return {};
    }
    return QString::fromLatin1(value);
}

bool allowedOrigin(const QByteArray &origin, const QTcpSocket &socket) {
    const QUrl url = QUrl::fromEncoded(origin, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != "http" || url.port(80) != socket.localPort() || !url.userInfo().isEmpty() ||
        url.hasQuery() || url.hasFragment() || !url.path().isEmpty())
        return false;
    const auto host = url.host().toLower();
    const auto localHost = QHostInfo::localHostName().toLower();
    if (host == "localhost" || (!localHost.isEmpty() && (host == localHost || host == localHost + ".local")))
        return true;
    const QHostAddress address(host);
    return !address.isNull() &&
           (address.isLoopback() || address.isEqual(socket.localAddress(), QHostAddress::ConvertV4MappedToIPv4));
}

bool authenticated(const QByteArray &header, const QByteArray &tokenDigest) {
    if (header.left(7).compare("Bearer ", Qt::CaseInsensitive) != 0) return false;
    const auto digest = QCryptographicHash::hash(header.mid(7), QCryptographicHash::Sha256);
    return digest == tokenDigest;
}

bool digits(QByteArrayView value, bool hex = false) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [hex](char c) {
        return (c >= '0' && c <= '9') || (hex && ((c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')));
    });
}

QByteArray reasonPhrase(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 201:
        return "Created";
    case 202:
        return "Accepted";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 409:
        return "Conflict";
    case 411:
        return "Length Required";
    case 413:
        return "Content Too Large";
    case 415:
        return "Unsupported Media Type";
    case 417:
        return "Expectation Failed";
    case 422:
        return "Unprocessable Content";
    case 431:
        return "Request Header Fields Too Large";
    default:
        return "Error";
    }
}

// One request per connection. The socket's bounded read buffer applies backpressure
// to uploaders while the GUI event loop writes successive slices to the inbox.
class Connection final : public QObject {
  public:
    Connection(QTcpSocket *s, const QByteArray &tokenDigest, ReviewControl &control, ReviewInbox &inbox,
               QObject *parent)
        : QObject(parent), socket(s), expectedDigest(tokenDigest), control(control), inbox(inbox) {
        socket->setParent(this);
        socket->setReadBufferSize(readWindow);
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, this, [this] { socket->abort(); });
        connect(socket, &QTcpSocket::disconnected, this, &QObject::deleteLater);
        connect(socket, &QTcpSocket::readyRead, this, &Connection::receive);
        timer.start(10000);
        receive();
    }
    ~Connection() override {
        if (!writingId.isEmpty()) inbox.abort(writingId);
    }

  private:
    enum class State { Headers, Body, Awaiting, Closing };
    enum class Chunk { Size, Data, Terminator, Trailers };
    QTcpSocket *socket;
    QByteArray expectedDigest;
    ReviewControl &control;
    ReviewInbox &inbox;
    QTimer timer;
    State state = State::Headers;
    QByteArray method, path, json;
    QHash<QByteArray, QByteArray> headers;
    qsizetype headerBytes = 0;
    qint64 remaining = 0;
    QString writingId;
    bool chunked = false;
    Chunk chunk = Chunk::Size;
    qint64 chunkLeft = 0;

    void respond(int code, const QJsonObject &data, const QByteArray &extra = {}) {
        if (state == State::Closing) return;
        state = State::Closing;
        if (!writingId.isEmpty()) {
            inbox.abort(writingId);
            writingId.clear();
        }
        const auto body = data.isEmpty() ? QByteArray{} : QJsonDocument(data).toJson(QJsonDocument::Compact);
        QByteArray response = "HTTP/1.1 " + QByteArray::number(code) + ' ' + reasonPhrase(code) +
                              "\r\nConnection: close\r\nCache-Control: no-store\r\n";
        if (!body.isEmpty()) response += "Content-Type: application/json\r\n";
        response += extra + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n";
        timer.start(30000);
        if (socket->state() == QAbstractSocket::ConnectedState) {
            socket->write(response);
            socket->write(body);
            socket->disconnectFromHost();
        }
    }

    bool fail(int code, const QString &detail, const QByteArray &extra = {}) {
        respond(code, {{"error", detail}}, extra);
        return false;
    }

    bool readHeaders() {
        while (socket->canReadLine()) {
            const auto line = socket->readLine(headerLimit + 1);
            headerBytes += line.size();
            if (headerBytes > headerLimit) return fail(431, "HTTP headers too large.");
            if (!line.endsWith("\r\n") || line.contains('\0')) return fail(400, "Malformed HTTP header.");
            const auto field = line.chopped(2);
            if (method.isEmpty()) {
                const auto parts = field.split(' ');
                if (parts.size() != 3 || parts[0].isEmpty() || !parts[1].startsWith('/') ||
                    (parts[2] != "HTTP/1.1" && parts[2] != "HTTP/1.0"))
                    return fail(400, "Malformed HTTP request line.");
                method = parts[0];
                path = parts[1];
            } else if (field.isEmpty()) {
                return beginBody();
            } else {
                const auto colon = field.indexOf(':');
                if (colon < 1) return fail(400, "Malformed HTTP header.");
                const auto key = field.left(colon).toLower();
                // Reject ambiguous framing, authorization, and origin fields.
                if (headers.contains(key) || std::any_of(key.cbegin(), key.cend(), [](char c) {
                        return !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-';
                    }))
                    return fail(400, "Invalid or repeated HTTP header.");
                headers.insert(key, field.mid(colon + 1).trimmed());
            }
        }
        if (headerBytes + socket->bytesAvailable() > headerLimit) return fail(431, "HTTP headers too large.");
        return false;
    }

    bool beginBody() {
        if (headers.contains("origin") && !allowedOrigin(headers["origin"], *socket))
            return fail(403, "Origin not allowed.");
        if (!authenticated(headers.value("authorization"), expectedDigest))
            return fail(401, "Bearer token required.", "WWW-Authenticate: Bearer realm=\"FrameViewer\"\r\n");

        const bool rpc = path == "/mcp";
        const QByteArray uploadPrefix = "/reviews/upload/";
        if (rpc) {
            if (method != "POST") return fail(405, "Use POST for MCP requests.", "Allow: POST\r\n");
        } else {
            if (!path.startsWith(uploadPrefix) || path.size() <= uploadPrefix.size() ||
                path.size() > uploadPrefix.size() + 64)
                return fail(404, "Unknown endpoint.");
            if (method != "PUT") return fail(405, "Use PUT for a reserved review upload.", "Allow: PUT\r\n");
        }
        const auto type = headers.value("content-type").split(';').front().trimmed().toLower();
        if (rpc && type != "application/json") return fail(415, "Use application/json for MCP.");
        if (!rpc && type != "application/octet-stream")
            return fail(415, "Use application/octet-stream for review uploads.");

        if (headers.contains("transfer-encoding")) {
            if (!rpc || headers.contains("content-length") || headers.value("transfer-encoding").toLower() != "chunked")
                return fail(400, "Unsupported or ambiguous transfer encoding.");
            chunked = true;
        } else {
            const auto length = headers.value("content-length");
            if (length.isEmpty()) return fail(411, "A Content-Length is required.");
            bool ok;
            remaining = length.toLongLong(&ok);
            if (!ok || !digits(length)) return fail(400, "Invalid Content-Length.");
            if (rpc && remaining > messageLimit) return fail(413, "MCP request exceeds 2 MiB.");
        }
        const auto expectation = headers.value("expect").toLower();
        if (!expectation.isEmpty() && expectation != "100-continue") return fail(417, "Unsupported expectation.");
        if (!rpc) {
            const auto id = QString::fromLatin1(path.mid(uploadPrefix.size()));
            QString error;
            if (!inbox.start(id, remaining, error)) return fail(409, error);
            writingId = id;
        }
        if (!expectation.isEmpty()) socket->write("HTTP/1.1 100 Continue\r\n\r\n");
        timer.start(30000);
        state = State::Body;
        return true;
    }

    void finishBody() {
        state = State::Awaiting;
        timer.stop();
        if (!writingId.isEmpty()) {
            // Once all bytes arrived, commit even if the client stops waiting.
            const QString id = std::exchange(writingId, {});
            inbox.finish(id, [guard = QPointer<Connection>(this), id](bool ok, const QString &error) {
                if (!guard) return;
                if (ok)
                    guard->respond(201, {{"review_id", id}, {"status", "received"}});
                else
                    guard->fail(422, error);
            });
        } else {
            processMcpMessage(*this, json, headers, control, inbox,
                              [guard = QPointer<Connection>(this)](int code, const QJsonObject &result) {
                                  if (guard) guard->respond(code, result);
                              });
        }
    }

    void readChunks() {
        while (socket->bytesAvailable() && state == State::Body) {
            if (chunk == Chunk::Size || chunk == Chunk::Trailers) {
                if (!socket->canReadLine()) {
                    if (socket->bytesAvailable() > headerLimit) fail(400, "Malformed chunk line.");
                    return;
                }
                const auto line = socket->readLine(headerLimit + 1);
                if (!line.endsWith("\r\n")) {
                    fail(400, "Malformed chunk line.");
                    return;
                }
                if (chunk == Chunk::Trailers) {
                    headerBytes += line.size();
                    if (headerBytes > headerLimit) {
                        fail(431, "HTTP trailers too large.");
                        return;
                    }
                    if (line == "\r\n") finishBody();
                } else {
                    const auto size = line.chopped(2).split(';').front();
                    bool ok;
                    chunkLeft = size.toLongLong(&ok, 16);
                    if (!ok || !digits(size, true)) {
                        fail(400, "Invalid chunk length.");
                        return;
                    }
                    if (chunkLeft > messageLimit - json.size()) {
                        fail(413, "MCP request exceeds 2 MiB.");
                        return;
                    }
                    chunk = chunkLeft ? Chunk::Data : Chunk::Trailers;
                }
            } else if (chunk == Chunk::Data) {
                const auto bytes = socket->read(qMin(chunkLeft, socket->bytesAvailable()));
                json.append(bytes);
                chunkLeft -= bytes.size();
                if (!chunkLeft) chunk = Chunk::Terminator;
            } else {
                if (socket->bytesAvailable() < 2) return;
                if (socket->read(2) != "\r\n") {
                    fail(400, "Malformed chunk terminator.");
                    return;
                }
                chunk = Chunk::Size;
            }
        }
    }

    void receive() {
        if (state == State::Headers && !readHeaders()) return;
        if (state != State::Body) return;
        timer.start(30000);
        if (chunked) {
            readChunks();
            return;
        }
        if (remaining && socket->bytesAvailable()) {
            const auto bytes = socket->read(qMin(remaining, socket->bytesAvailable()));
            remaining -= bytes.size();
            if (writingId.isEmpty())
                json.append(bytes);
            else {
                QString error;
                if (!inbox.append(writingId, bytes, error)) {
                    fail(409, error);
                    return;
                }
            }
        }
        if (!remaining) finishBody();
    }
};
} // namespace

McpServer::McpServer(ReviewControl &control, ReviewInbox &inbox) {
    running = this;
    bearer = loadBearer(error);
    if (!error.isEmpty()) {
        qWarning() << "MCP unavailable:" << error;
        return;
    }
    bool ok;
    const int port = qEnvironmentVariable("FRAMEVIEWER_MCP_PORT", "45781").toInt(&ok);
    const auto bind = qEnvironmentVariableIsSet("FRAMEVIEWER_MCP_BIND")
                          ? QHostAddress(qEnvironmentVariable("FRAMEVIEWER_MCP_BIND"))
                          : QHostAddress(QHostAddress::Any);
    if (!ok || port < 0 || port > 65535 || bind.isNull() || !listener.listen(bind, quint16(port))) {
        error = "Cannot listen on the configured MCP address and port. " + listener.errorString();
        qWarning() << "MCP unavailable:" << error;
        return;
    }
    const auto digest = QCryptographicHash::hash(bearer.toLatin1(), QCryptographicHash::Sha256);
    connect(&listener, &QTcpServer::newConnection, this, [this, &control, &inbox, digest] {
        while (auto *socket = listener.nextPendingConnection()) {
            if (listener.children().size() > 120) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            new Connection(socket, digest, control, inbox, &listener);
        }
    });
    const QString ready = qEnvironmentVariable("FRAMEVIEWER_MCP_READY_FILE");
    if (!ready.isEmpty()) {
        QSaveFile file(ready);
        const auto data =
            QJsonDocument(QJsonObject{{"port", listener.serverPort()}, {"pid", QCoreApplication::applicationPid()}})
                .toJson(QJsonDocument::Compact);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
            qWarning() << "Could not publish MCP readiness.";
    }
}

McpServer::~McpServer() { running = nullptr; }
McpServer *McpServer::instance() { return running; }

QStringList McpServer::urls() const {
    if (!listener.isListening()) return {};
    const auto bound = listener.serverAddress();
    QList<QHostAddress> addresses{bound};
    if (bound == QHostAddress::AnyIPv4 || bound == QHostAddress::AnyIPv6 || bound == QHostAddress::Any) {
        addresses = {
            QHostAddress(bound == QHostAddress::AnyIPv6 ? QHostAddress::LocalHostIPv6 : QHostAddress::LocalHost)};
        for (const auto &address : QNetworkInterface::allAddresses()) {
            if (address.isLoopback() || address.isLinkLocal() || address.isNull()) continue;
            if (bound == QHostAddress::AnyIPv4 && address.protocol() != QAbstractSocket::IPv4Protocol) continue;
            if (bound == QHostAddress::AnyIPv6 && address.protocol() != QAbstractSocket::IPv6Protocol) continue;
            if (!addresses.contains(address)) addresses.append(address);
        }
    }
    QStringList result;
    for (const auto &address : addresses) {
        QUrl url;
        url.setScheme("http");
        url.setHost(address.toString());
        url.setPort(listener.serverPort());
        url.setPath("/mcp");
        result.append(url.toString());
    }
    return result;
}
} // namespace fv
