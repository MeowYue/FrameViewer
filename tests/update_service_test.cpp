#include "app/UpdateService.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <stdexcept>

using namespace fv;

namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

QJsonObject release(const QString &version, const QString &name, const QByteArray &bytes) {
    const auto link = "https://github.com/MeowYue/FrameViewer/releases/download/v" + version + "/" + name;
    const auto digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    QJsonObject asset{{"name", name}, {"state", "uploaded"}, {"size", bytes.size()},
                      {"digest", "sha256:" + QString::fromLatin1(digest)}, {"browser_download_url", link}};
    return {{"tag_name", "v" + version}, {"draft", false}, {"prerelease", false},
            {"assets", QJsonArray{QJsonObject{{"name","FrameViewer-exchange-windows-x64.zip"}}, asset}}};
}

class Reply final : public QNetworkReply {
public:
    Reply(const QNetworkRequest &request, QByteArray data, QObject *parent)
        : QNetworkReply(parent), body(std::move(data)) {
        setRequest(request);
        setUrl(request.url());
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
        open(QIODevice::ReadOnly);
        QTimer::singleShot(0, this, [this] {
            if (isFinished()) return;
            emit readyRead();
            if (!isFinished()) { setFinished(true); emit finished(); }
        });
    }
    void abort() override { setFinished(true); }
    qint64 bytesAvailable() const override { return body.size() - offset + QNetworkReply::bytesAvailable(); }
private:
    qint64 readData(char *data, qint64 capacity) override {
        const auto count = std::min<qint64>(capacity, body.size() - offset);
        if (!count) return -1;
        std::memcpy(data, body.constData() + offset, size_t(count));
        offset += count;
        return count;
    }
    QByteArray body;
    qint64 offset = 0;
};

class Network final : public QNetworkAccessManager {
public:
    QJsonObject metadata;
    QByteArray archive;
    int requests = 0;
private:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &req, QIODevice *) override {
        ++requests;
        check(op == GetOperation && !req.hasRawHeader("Authorization"), "Unexpected update request");
        if (req.url().host() == "api.github.com") {
            check(req.url().path() == "/repos/MeowYue/FrameViewer/releases/latest", "Wrong release endpoint");
            return new Reply(req, QJsonDocument(metadata).toJson(), this);
        }
        check(req.url().host() == "github.com" && req.url().fileName() == updateAssetName(), "Wrong asset");
        return new Reply(req, archive, this);
    }
};

void checkMetadata() {
    const auto name = QStringLiteral("FrameViewer-windows-x64.zip");
    auto info = release("0.12.0", name, "data");
    UpdateRelease found;
    QString error;
    const auto parse = [&](const QJsonObject &obj, const QString &current) {
        return parseUpdateRelease(QJsonDocument(obj).toJson(), current, name, found, error);
    };
    check(parse(info, "0.9.99") && found.version == "0.12.0" && found.size == 4, "Numeric version comparison");
    check(parse(info, "0.12.0") && found.version.isEmpty(), "Offered same release");
    check(parse(info, "1.0.0") && found.version.isEmpty(), "Offered downgrade");
    for (const auto &field : {"prerelease", "draft"}) {
        auto copy = info;
        copy[field] = true;
        check(!parse(copy, "0.11.0"), "Accepted draft or prerelease");
    }
    for (const auto &tag : {"v0.12.1-beta", "v1.2.3/../", "v2.2", "v10.00.1", "v2.0.0\n"}) {
        auto copy = info;
        copy["tag_name"] = tag;
        check(!parse(copy, "0.11.0"), "Accepted malformed version");
    }
    const auto asset = info["assets"].toArray().last().toObject();
    for (const auto &field : {"digest", "state", "browser_download_url", "name", "size"}) {
        auto broken = asset;
        broken[field] = "https://example.org/FrameViewer-windows-x64.zip";
        info["assets"] = QJsonArray{broken};
        check(!parse(info, "0.10.0"), "Accepted invalid asset");
    }
    info["assets"] = QJsonArray{asset,asset};
    check(!parse(info, "0.10.0"), "Ambiguous asset");
    check(trustedUpdateRedirect(QUrl("https://release-assets.githubusercontent.com/asset?token=opaque")) &&
          !trustedUpdateRedirect(QUrl("https://github.com.example.net/asset")) &&
          !trustedUpdateRedirect(QUrl("http://github.com/asset")) &&
          !trustedUpdateRedirect(QUrl("https://github.com:8443/asset")), "Redirect policy");
}

void exercise(const QStringList &args) {
    using State = UpdateService::State;
    QTemporaryDir root;
    check(root.isValid(), "No temporary directory");
    const auto install = root.filePath("My FrameViewer.app");
    Network network;
    UpdateService service(network, install, "0.0.1");
    auto wait = [&](State expected) {
        check(QTest::qWaitFor([&] { return service.state() == expected; }, 6000), "Unexpected update state");
    };
    network.metadata = release("0.0.1", updateAssetName(), "xxxx");
    service.check();
    service.check();
    wait(State::Current);
    check(network.requests == 1, "Multiple network requests or old version download");
    network.metadata = release("0.0.2", updateAssetName(), "abcd");
    service.check();
    service.cancel();
    QCoreApplication::processEvents();
    check(service.state() == State::Idle, "Cancel did not abort check");
    for (QByteArray wrong : {"abc", "abce", "abcde"}) {
        network.archive = wrong;
        service.check();
        wait(State::Failed);
        check(QDir(root.path()).entryList(QDir::Hidden | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(),
              "Failed download left a staging directory");
    }
    network.archive = "abcd";
    service.check();
    wait(State::Downloaded);
    check(service.received() == 4, "Wrong byte count");
    service.prepare();
    wait(State::Failed); // Hash correct but not a ZIP.
    QString error;
    check(!service.launchHelper(error), "Tried to launch invalid package");
    if (args.size() != 4) return;
    // Optional end-to-end test on the packaged ZIP, without installing it.
    QFile zip(args[1]);
    check(zip.open(QIODevice::ReadOnly), "Cannot open distribution archive");
    network.archive = zip.readAll();
    network.metadata = release(args[2], updateAssetName(), network.archive);
#ifdef Q_OS_MACOS
    const auto helpers = install + "/Contents/Helpers";
#else
    const auto helpers = install;
#endif
    check(QDir().mkpath(helpers) && QFile::copy(args[3], QDir(helpers).filePath(helperName())), "Cannot stage helper");
    service.check();
    wait(State::Downloaded);
    service.prepare();
    check(QTest::qWaitFor([&] { return service.state() != State::Preparing; }, 60000) &&
          service.state() == State::Prepared, "Packaged update failed its startup check");
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        checkMetadata();
        // Opt-in smoke test for the real release endpoint and its HTTPS redirects.
        // Do not extract, launch or install anything retrieved by this test.
        if (app.arguments().mid(1) == QStringList{"--download-latest"}) {
            QTemporaryDir root;
            check(root.isValid(), "No temporary directory");
            QNetworkAccessManager network;
            UpdateService service(network, root.filePath("test"), "0.0.0");
            service.check();
            using State = UpdateService::State;
            check(QTest::qWaitFor([&] { return service.state() == State::Downloaded ||
                                              service.state() == State::Failed; }, 240000) &&
                  service.state() == State::Downloaded, "Live release download failed");
            qInfo() << "Verified" << updateAssetName() << service.release().version << service.received();
            return 0;
        }
        if (!updateAssetName().isEmpty()) exercise(app.arguments());
    } catch (const std::exception &error) {
        qCritical("%s", error.what());
        return 1;
    }
    return 0;
}
