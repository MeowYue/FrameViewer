#include "ExchangeSend.h"
#include "ReviewExchange.h"
#include "ReviewPackage.h"
#include "Scene.h"

#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkProxy>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <memory>

namespace fv {
namespace {
using Done = std::function<void(QJsonObject)>;

QJsonObject failure(const QString &message) {
    return {{"ok", false}, {"error", message}};
}

class Delivery final : public QObject {
public:
    Delivery(QObject &owner, QUrl origin, QByteArray token, QString target, QString title, QString requestId, Done done)
        : QObject(&owner), origin(std::move(origin)), token(std::move(token)), target(std::move(target)),
          title(std::move(title)), requestId(std::move(requestId)), done(std::move(done)) {
        network.setProxy(QNetworkProxy::NoProxy);
    }

    ~Delivery() override {
        if (worker && worker->isRunning()) {
            worker->requestInterruption();
            worker->wait();
        }
    }

    void start(Scene scene) {
        if (!folder.isValid()) { fail("Could not create a temporary package directory."); return; }
        package.setFileName(folder.filePath("review.frameviewpkg"));
        const auto result = std::make_shared<QString>();
        worker = QThread::create([path = package.fileName(), scene = std::move(scene), result] {
            if (!saveReviewPackage(path, scene, *result) && result->isEmpty()) *result = "Could not package the review.";
        });
        worker->setParent(this);
        connect(worker, &QThread::finished, this, [this, result] {
            if (!result->isEmpty()) { fail(*result); return; }
            if (!package.open(QIODevice::ReadOnly)) { fail(package.errorString()); return; }
            initialize();
        });
        worker->start();
    }

private:
    const QUrl origin;
    const QByteArray token;
    const QString target, title, requestId;
    Done done;
    QThread *worker = nullptr;
    QTemporaryDir folder;
    QFile package;
    QNetworkAccessManager network;

    void fail(const QString &message) {
        done(failure(message + " (request_id " + requestId + ")"));
        deleteLater();
    }
    void finish(const QString &reviewId, const QString &status) {
        done({{"ok", true}, {"result", QJsonObject{{"review_id", reviewId}, {"request_id", requestId},
              {"status", status}, {"target_ip", target}, {"size_bytes", package.size()}}}});
        deleteLater();
    }
    QNetworkRequest request(const QString &path, const QByteArray &type) const {
        auto url = origin;
        url.setPath(path);
        QNetworkRequest req(url);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setTransferTimeout(60000);
        req.setRawHeader("Authorization", "Bearer " + token);
        req.setRawHeader("Content-Type", type);
        req.setRawHeader("Accept", "application/json, text/event-stream");
        return req;
    }
    void readResponse(QNetworkReply *reply, std::function<void(const QJsonObject &)> next) {
        constexpr qsizetype maxReply = 64 * 1024;
        reply->setReadBufferSize(maxReply + 1);
        connect(reply, &QNetworkReply::readyRead, this, [reply] {
            if (reply->bytesAvailable() > maxReply) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, next = std::move(next)] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
                fail(status ? QString("Exchange request failed (HTTP %1).").arg(status) : reply->errorString());
                return;
            }
            const auto object = QJsonDocument::fromJson(reply->readAll()).object();
            if (object.isEmpty()) { fail("The exchange returned an invalid JSON response."); return; }
            next(object);
        });
    }
    void initialize() {
        QJsonObject params{{"protocolVersion", "2025-11-25"}, {"capabilities", QJsonObject{}},
                           {"clientInfo", QJsonObject{{"name", "FrameViewer"}, {"version", FRAMEVIEWER_VERSION}}}};
        QJsonObject message{{"jsonrpc","2.0"}, {"id",0}, {"method","initialize"}, {"params", params}};
        auto *hello = network.post(request("/mcp", "application/json"), QJsonDocument(message).toJson(QJsonDocument::Compact));
        readResponse(hello, [this](const QJsonObject &rpc) {
            const auto result = rpc["result"].toObject();
            if (result["protocolVersion"] != "2025-11-25" || result["serverInfo"].toObject()["name"] != "frameviewer-exchange") {
                fail("The destination is not a compatible FrameViewer exchange server."); return;
            }
            auto req = request("/mcp", "application/json");
            req.setRawHeader("MCP-Protocol-Version", "2025-11-25");
            auto *notice = network.post(req, R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
            notice->setReadBufferSize(1);
            connect(notice, &QNetworkReply::readyRead, notice, &QNetworkReply::abort);
            connect(notice, &QNetworkReply::finished, this, [this, notice] {
                notice->deleteLater();
                if (notice->error() != QNetworkReply::NoError ||
                    notice->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 202) {
                    fail("The exchange did not accept MCP initialization."); return;
                }
                reserve();
            });
        });
    }
    void reserve() {
        QJsonObject args{{"title", title}, {"target_ip", target}, {"size_bytes", package.size()}, {"request_id", requestId}};
        QJsonObject call{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                         {"params", QJsonObject{{"name", "submit_review"}, {"arguments", args}}}};
        auto req = request("/mcp", "application/json");
        req.setRawHeader("MCP-Protocol-Version", "2025-11-25");
        auto *reply = network.post(req, QJsonDocument(call).toJson(QJsonDocument::Compact));
        readResponse(reply, [this](const QJsonObject &rpc) {
            const auto result = rpc.value("result").toObject();
            const auto blocks = result.value("content").toArray();
            if (rpc.value("id").toInt() != 1 || result.value("isError").toBool() || blocks.isEmpty()) {
                fail("The exchange declined the reservation. Check the target, request ID and server storage.");
                return;
            }
            const auto receipt = QJsonDocument::fromJson(blocks.first().toObject().value("text").toString().toUtf8()).object();
            const QString id = receipt.value("review_id").toString();
            const QString path = "/v1/uploads/" + id;
            if (QUuid(id).isNull() || id != QUuid(id).toString(QUuid::WithoutBraces)) {
                fail("The exchange returned an invalid review ID."); return;
            }
            // On retry the exchange checks the streamed digest against the first
            // committed package, even if a changed snapshot has exactly the same size.
            if (receipt.value("upload_path").toString() != path || receipt.value("method") != "PUT") {
                fail("The exchange did not return a valid upload reservation."); return;
            }
            auto upload = request(path, "application/octet-stream");
            upload.setHeader(QNetworkRequest::ContentLengthHeader, package.size());
            auto *reply = network.put(upload, &package);
            readResponse(reply, [this, id](const QJsonObject &receipt) {
                const auto status = receipt.value("status").toString();
                if (receipt.value("review_id") != id || (status != "queued" && status != "delivered")) {
                    fail("The exchange did not confirm storage of the package."); return;
                }
                finish(id, status);
            });
        });
    }
};
}

void sendExchangeReview(QObject &owner, const Scene &scene, const QString &name, const QJsonObject &args, Done done) {
    const auto origin = exchangeOrigin(args.value("server_ip").toString());
    if (!origin.isValid() || origin.host().isEmpty()) {
        done(failure("Supply the IP or HTTP(S) origin of the exchange server.")); return;
    }
    const auto tokenText = args.value("server_token").toString();
    auto token = tokenText.toUtf8();
    if (!args.contains("server_token")) {
        auto *configured = ReviewExchange::instance();
        if (configured && configured->origin() == origin) token = configured->token();
    }
    if (!validExchangeToken(token)) {
        done(failure("Supply a valid exchange token or configure this server in About.")); return;
    }
    QHostAddress target(args.value("target_ip").toString());
    bool mapsToIPv4 = false;
    const auto ipv4 = target.toIPv4Address(&mapsToIPv4);
    if (mapsToIPv4 && target.scopeId().isEmpty()) target.setAddress(ipv4);
    if (target.isNull() || target.isMulticast() || target.isBroadcast() || target == QHostAddress::Any ||
        target == QHostAddress::AnyIPv4 || target == QHostAddress::AnyIPv6 || !target.scopeId().isEmpty()) {
        done(failure("Supply one unicast target IP address.")); return;
    }
    const auto title = args.contains("title") ? args.value("title").toString().trimmed() : name;
    if (title.isEmpty() || title.size() > 256) { done(failure("Supply a title of 1 to 256 characters.")); return; }
    Scene snapshot = scene;
    if (args.contains("note")) {
        const auto note = args.value("note");
        if (!note.isString() || note.toString().size() > Scene::maxNoteLength) {
            done(failure("note must be a string of at most 4096 UTF-16 code units.")); return;
        }
        snapshot.metadata.insert("note", note);
    }
    const QUuid uuid = args.contains("request_id") ? QUuid(args.value("request_id").toString()) : QUuid::createUuid();
    if (uuid.isNull()) { done(failure("Supply a valid nonzero request_id UUID.")); return; }
    auto *delivery = new Delivery(owner, origin, token, target.toString(), title, uuid.toString(QUuid::WithoutBraces),
                                  std::move(done));
    delivery->start(std::move(snapshot));
}
}
