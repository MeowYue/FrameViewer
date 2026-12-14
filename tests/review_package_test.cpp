#include "app/ReviewInbox.h"
#include "app/ReviewPackage.h"
#include "app/Scene.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <cstdio>
#include <stdexcept>

namespace {
void check(bool ok, const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}
void put(const QString &path, const QByteArray &data) {
    QFile out(path);
    check(out.open(QIODevice::WriteOnly | QIODevice::Truncate) && out.write(data) == data.size(), path);
}
QByteArray get(const QString &path) {
    QFile in(path);
    check(in.open(QIODevice::ReadOnly), path);
    return in.readAll();
}
QByteArray malformed(const QByteArray &archive, bool changeReference) {
    const auto length = qFromLittleEndian<quint32>(archive.constData() + 12);
    auto manifest = QJsonDocument::fromJson(archive.mid(16, length)).object();
    if (changeReference) {
        auto scene = manifest["scene"].toObject();
        auto clips = scene["clips"].toArray();
        auto clip = clips[0].toObject();
        clip["path"] = "../other.frameview";
        clips[0] = clip;
        scene["clips"] = clips;
        manifest["scene"] = scene;
    } else {
        auto assets = manifest["assets"].toArray();
        auto asset = assets[0].toObject();
        asset["name"] = "../external.mp4";
        assets[0] = asset;
        manifest["assets"] = assets;
    }
    const auto json = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
    const auto size = qToLittleEndian<quint32>(quint32(json.size()));
    return archive.left(12) + QByteArray(reinterpret_cast<const char *>(&size), 4) + json +
           QCryptographicHash::hash(json, QCryptographicHash::Sha256) + archive.mid(16 + length + 32);
}
void run() {
    QTemporaryDir temp;
    QString error;
    const auto asset = temp.filePath("新版 镜头.mov");
    QByteArray contents(2200000, 'A');
    QRandomGenerator rng(42u);
    // Both stored and compressed blocks, plus the final partial block.
    for (int i = 0; i < 1048576; ++i) contents[i] = char(rng.generate() & 255);
    put(asset, contents);
    fv::Scene original;
    original.title = "猫 / Take 2";
    original.playbackSpeed = {1.25, {{-10, -5, 2.}, {2, 9, .5}}};
    original.metadata = {{"note", "按节奏检查\n尾帧 <节奏> 🐈"}, {"production", QJsonObject{{"take", 2}}}};
    fv::ClipSettings first;
    first.path = asset;
    first.offset = -15;
    original.clips = {first, first};
    original.clips[1].in = 4;
    original.annotations.referenceSize = QSizeF(1280, 720);
    original.annotations.settings.markerWidth = 35.;
    fv::PencilStroke marker{Qt::cyan, 16., {{150., 72.}, {240., 72.}}};
    marker.setMarker();
    original.annotations.frames[-3] = {fv::PencilText{Qt::yellow, 16, QPointF(180., 72.), "回转", -37.25}, marker};
    const auto package = temp.filePath("scene.frameviewpkg");
    check(fv::saveReviewPackage(package, original, error), error);
    const auto bytes = get(package);
    const auto manifestSize = qFromLittleEndian<quint32>(bytes.constData() + 12);
    const auto manifest = QJsonDocument::fromJson(bytes.mid(16, manifestSize)).object();
    check(manifest["assets"].toArray().size() == 1, "duplicate source copied");
    check(qFromLittleEndian<quint32>(bytes.constData() + 8) == 1 &&
          manifest["scene"].toObject()["version"].toInt() == 4, "wrong package or playback-speed scene version");
    QFile::remove(asset);
    check(!fv::saveReviewPackage(package, original, error) && get(package) == bytes,
          "failed export damaged prior package");
    QTemporaryDir extracted;
    QByteArray digest;
    const QString project = extracted.filePath("work.frameview");
    check(fv::extractReviewPackage(package, project, digest, error), error);
    fv::Scene rebound;
    check(fv::loadScene(project, rebound, error), error);
    const auto annotations = rebound.annotations.frames.value(-3);
    check(annotations.size() == 2 && std::holds_alternative<fv::PencilText>(annotations.first()) &&
          std::get<fv::PencilText>(annotations.first()).text == "回转" &&
          std::get<fv::PencilText>(annotations.first()).rotation == -37.25,
          "text or rotation changed in the review package");
    const auto *highlight = std::get_if<fv::PencilStroke>(&annotations.last());
    check(highlight && highlight->marker && highlight->color == marker.color && highlight->width == marker.width &&
          highlight->points == marker.points && rebound.annotations.settings.markerWidth == 35.,
          "marker changed in the review package");
    check(rebound.title == original.title && rebound.metadata == original.metadata &&
          rebound.playbackSpeed == original.playbackSpeed && rebound.clips.size() == 2 &&
          rebound.clips[0].path == rebound.clips[1].path && rebound.clips[1].in == 4 &&
          rebound.clips[0].offset == -15 && get(rebound.clips[0].path) == contents,
          "media or scene changed in transit");
    const auto inboxDir = temp.filePath("inbox");
    QString received;
    qint64 submitted = -1;
    {
        fv::ReviewInbox inbox(nullptr, inboxDir);
        int deliveries = 0;
        QObject::connect(&inbox, &fv::ReviewInbox::reviewReceived, &inbox, [&](const QString &) { ++deliveries; });
        const auto cancel = inbox.reserve("cancel", bytes.size(), error);
        check(inbox.items().isEmpty() && inbox.start(cancel, bytes.size(), error), error);
        check(inbox.append(cancel, "abc", error), error);
        inbox.abort(cancel);
        check(inbox.items().isEmpty(), "cancelled transfer remained visible");
        auto send = [&](const QByteArray &data, bool valid) {
            const auto before = QDateTime::currentSecsSinceEpoch();
            const auto id = inbox.reserve("动作复核", data.size(), error);
            const auto after = QDateTime::currentSecsSinceEpoch();
            check(!id.isEmpty() && inbox.start(id, data.size(), error), error);
            const auto half = data.size() / 2;
            check(inbox.append(id, QByteArrayView(data).first(half), error), error);
            auto pending = inbox.items().front();
            check(pending.submittedAt.isValid() && pending.submittedAt.toSecsSinceEpoch() >= before &&
                  pending.submittedAt.toSecsSinceEpoch() <= after, "direct submit time was not recorded at reservation");
            check(pending.id == id && pending.received == half && pending.total == data.size() &&
                  !pending.ready && !pending.unread, "partial transfer marked ready");
            check(inbox.append(id, QByteArrayView(data).sliced(half), error), error);
            bool finished = false, accepted = false;
            inbox.finish(id, [&](bool ok, QString message) { finished = true; accepted = ok; error = message; });
            check(QTest::qWaitFor([&] { return finished; }, 10000), "verification timeout");
            check(accepted == valid, error);
            return id;
        };
        send(malformed(bytes, false), false);
        send(malformed(bytes, true), false);
        send(bytes.left(bytes.size() - 1), false);
        auto damaged = bytes;
        damaged[damaged.size() - 1] = char(damaged.back() ^ 1);
        send(damaged, false);
        check(deliveries == 0 && inbox.items().isEmpty() && inbox.unreadCount() == 0, "invalid delivery marked unread");
        received = send(bytes, true);
        const auto row = inbox.items().front();
        submitted = row.submittedAt.toSecsSinceEpoch();
        check(deliveries == 1 && inbox.unreadCount() == 1 && row.id == received && row.ready && row.unread, "missing receipt");
        check(fv::loadScene(row.projectPath, rebound, error) && get(rebound.clips[0].path) == contents, error);
        check(get(QFileInfo(row.projectPath).absoluteDir().filePath("original.frameviewpkg")) == bytes, "original archive missing");
    }
    fv::ReviewInbox reopened(nullptr, inboxDir);
    check(reopened.items().size() == 1 && reopened.unreadCount() == 1 && reopened.markRead(received, error), error);
    fv::ReviewInbox saved(nullptr, inboxDir);
    check(saved.items().size() == 1 && saved.unreadCount() == 0, "read status did not persist");
    check(saved.items().front().submittedAt.toSecsSinceEpoch() == submitted, "direct submission time changed on reopen");
    const auto receiptFile = QDir(inboxDir).filePath(received + "/receipt.json");
    auto receipt = QJsonDocument::fromJson(get(receiptFile)).object();
    check(receipt["submitted_at"].toInteger(-1) == submitted, "missing submission time in receipt");
    receipt.remove("submitted_at");
    put(receiptFile, QJsonDocument(receipt).toJson());
    fv::ReviewInbox legacy(nullptr, inboxDir);
    check(legacy.items().size() == 1 && !legacy.items().front().submittedAt.isValid(), "invented time for a legacy receipt");
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try { run(); }
    catch (const std::exception &e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
    return 0;
}
