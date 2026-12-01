#include "ReviewControl.h"
#include "ReviewWindow.h"
#include "mcp/ReviewEndpoint.h"

#include <QApplication>
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMap>
#include <QStandardPaths>
#include <QTimer>
#include <cmath>
#include <limits>
#include <optional>

namespace fv {
namespace {
const QStringList modes{"single", "tiles", "wipe", "overlay"};
constexpr int maxRequestBytes = 256 * 1024;

QJsonObject success(const QJsonObject &result) { return {{"ok", true}, {"result", result}}; }
QJsonObject failure(const QString &error) { return {{"ok", false}, {"error", error}}; }

void finish(QLocalSocket &s, const QJsonObject &reply) {
    s.write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
#ifdef Q_OS_WIN
    // DisconnectNamedPipe can discard unread bytes even after the write completes.
    // The helper closes after reading the newline. Reclaim abandoned requests too.
    QTimer::singleShot(45000, &s, &QLocalSocket::abort);
#else
    s.disconnectFromServer();
#endif
}

bool validFile(const QString &path) {
    const QFileInfo info(path);
    return info.isAbsolute() && info.isFile() && info.isReadable();
}

std::optional<int> integer(const QJsonValue &value) {
    if (!value.isDouble()) return {};
    const int n = value.toInt();
    if (double(n) != value.toDouble()) return {};
    return n;
}

QJsonObject transformState(const ClipTransform &t) {
    return {{"x_percent", t.translation.x() * 100.}, {"y_percent", t.translation.y() * 100.},
            {"rotation_degrees", t.rotation}, {"scale_percent", t.scale * 100.}};
}

QString stageTransforms(const QJsonObject &args, const Scene &scene, QMap<int, ClipTransform> &updates) {
    const auto clips = args.value("clips").toArray();
    if (args.size() != 1 || clips.isEmpty() || clips.size() > scene.clips.size())
        return QStringLiteral("Supply a nonempty clips array with at most one update per project clip.");

    for (const auto &entry : clips) {
        auto fields = entry.toObject();
        const auto index = integer(fields.take("index"));
        if (!index || *index < 0 || *index >= scene.clips.size() || updates.contains(*index))
            return QStringLiteral("Each transform needs a distinct, valid zero-based clip index.");
        if (fields.isEmpty())
            return QStringLiteral("Specify at least one transform field for clip %1.").arg(*index);

        auto t = scene.clips[*index].transform;
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
            const auto key = it.key();
            const double value = it.value().toDouble(std::numeric_limits<double>::quiet_NaN());
            if (key == "x_percent" && value >= -1.e6 && value <= 1.e6)
                t.translation.setX(value / 100.);
            else if (key == "y_percent" && value >= -1.e6 && value <= 1.e6)
                t.translation.setY(value / 100.);
            else if (key == "rotation_degrees" && value >= -360. && value <= 360.)
                t.rotation = std::fmod(value, 360.);
            else if (key == "scale_percent" && value >= 100. * ClipTransform::minScale &&
                     value <= 100. * ClipTransform::maxScale)
                t.scale = value / 100.;
            else
                return QStringLiteral("Unknown transform field or invalid numeric range for '%1' on clip %2.").arg(key).arg(*index);
        }
        updates.insert(*index, t);
    }
    return {};
}
} // namespace

ReviewControl::ReviewControl(ReviewWindow &view) : window(view) {
    connect(&server, &QLocalServer::newConnection, this, &ReviewControl::accept);
    listen();
}

void ReviewControl::listen() {
    QString error;
    if (!prepareReviewEndpoint(error)) {
        qWarning() << "FrameViewer MCP unavailable:" << error;
        return;
    }
    const auto name = reviewEndpointName();
    // Windows permits multiple servers on the same pipe. Elect one owner on
    // both platforms; removing a stale Unix socket is safe only under the lease.
#ifdef Q_OS_WIN
    const QDir dir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    const auto key = QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256).toHex().left(20);
    if (!dir.mkpath(".")) {
        qWarning() << "FrameViewer MCP cannot create the local data directory";
        return;
    }
    const auto lockPath = dir.filePath("review-" + QString::fromLatin1(key) + ".lock");
#else
    const auto lockPath = name + ".lock";
#endif
    lease = std::make_unique<QLockFile>(lockPath);
    lease->setStaleLockTime(0);
    if (!lease->tryLock()) {
        if (lease->error() == QLockFile::LockFailedError)
            QTimer::singleShot(2000, this, &ReviewControl::listen);
        else
            qWarning() << "FrameViewer MCP cannot acquire its local instance lock";
        return;
    }
#ifndef Q_OS_WIN
    QLocalServer::removeServer(name);
#endif
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(name)) {
        qWarning() << "FrameViewer MCP cannot listen:" << server.errorString();
        lease.reset();
    }
}

void ReviewControl::accept() {
    while (auto *s = server.nextPendingConnection()) {
        connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
        s->setReadBufferSize(maxRequestBytes + 1);
        auto *deadline = new QTimer(s);
        deadline->setSingleShot(true);
        connect(deadline, &QTimer::timeout, s, &QLocalSocket::abort);
        deadline->start(5000);
        auto readRequest = [this, s, deadline] {
            if (!deadline->isActive()) return;
            if (s->bytesAvailable() > maxRequestBytes) {
                deadline->stop();
                finish(*s, failure("Request exceeds 256 KiB."));
                return;
            }
            if (!s->canReadLine()) return;
            deadline->stop();
            const auto json = QJsonDocument::fromJson(s->readLine()).object();
            if (!json["tool"].isString() || !json["arguments"].isObject()) {
                finish(*s, failure("Expected a tool name and arguments object."));
                return;
            }
            dispatch(*s, json["tool"].toString(), json["arguments"].toObject());
        };
        connect(s, &QLocalSocket::readyRead, s, readRequest);
        readRequest();
    }
}

QJsonObject ReviewControl::state() const {
    const auto &v = window;
    const auto &sc = v.scene();
    QJsonArray clips;
    for (int i = 0; i < sc.clips.size(); ++i) {
        const auto &info = v.m_sources[i].info;
        const int shown = v.m_annotationFrame ? v.displayFrame(i, *v.m_annotationFrame) : -1;
        clips.append(QJsonObject{{"index", i}, {"path", sc.clips[i].path}, {"ready", info.ready},
            {"error", info.error}, {"fps", info.fps}, {"frame_count", info.frameCount},
            {"transform", transformState(sc.clips[i].transform)},
            {"source_frame", shown >= 0 ? QJsonValue(shown) : QJsonValue::Null}});
    }
    return {{"project", v.m_path.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(v.m_path)},
        {"dirty", v.m_dirty}, {"fps", sc.fps}, {"frame", sc.frame},
        {"presented_frame", v.m_annotationFrame ? QJsonValue(*v.m_annotationFrame) : QJsonValue::Null},
        {"first_frame", v.m_first}, {"last_frame", v.m_last}, {"playing", v.m_direction},
        {"mode", modes.at(sc.mode)}, {"primary", sc.primary}, {"reference", sc.reference},
        {"mix", sc.mix}, {"clips", clips}};
}

void ReviewControl::dispatch(QLocalSocket &socket, const QString &tool, const QJsonObject &args) {
    auto reject = [&](const QString &error) { finish(socket, failure(error)); };
    auto &v = window;
    if (tool == "get_state") {
        finish(socket, success(state()));
        return;
    }
    if (positioning || QApplication::activeModalWidget()) {
        reject("The viewer is busy. Finish the open dialog or pending frame request and retry.");
        return;
    }
    if (tool == "open_project") {
        const auto path = args["path"].toString();
        if (v.m_dirty) {
            reject("The current project has unsaved changes. Save or close it in FrameViewer first.");
            return;
        }
        if (!validFile(path) || !path.endsWith(".frameview", Qt::CaseInsensitive)) {
            reject("Expected a readable absolute .frameview file path.");
            return;
        }
        QString error;
        if (!v.openProject(path, error)) { reject(error); return; }
    } else if (tool == "add_media") {
        const auto paths = args["paths"].toArray();
        if (paths.isEmpty() || paths.size() > 64) { reject("Supply 1 to 64 video paths."); return; }
        QStringList files;
        for (const auto &item : paths) {
            const auto path = item.toString();
            if (!validFile(path) || path.endsWith(".frameview", Qt::CaseInsensitive)) {
                reject("Expected a readable absolute video file path: " + path);
                return;
            }
            files << path;
        }
        v.addMedia(files);
    } else if (tool == "set_compare") {
        const int mode = modes.indexOf(args["mode"].toString());
        auto indexOr = [&](const QString &key, int fallback) {
            return args.contains(key) ? integer(args[key]) : std::optional<int>(fallback);
        };
        const auto primary = indexOr("primary", v.m_scene.primary);
        const int count = int(v.m_sources.size());
        if (mode < 0 || !primary || *primary < 0 || *primary >= count) {
            reject("Select a valid comparison mode and primary clip index.");
            return;
        }
        int fallback = v.m_scene.reference;
        if (count > 1 && fallback == *primary)
            fallback = v.m_scene.primary != *primary ? v.m_scene.primary : (*primary == 0 ? 1 : 0);
        const auto reference = indexOr("reference", fallback);
        const double mix = args.contains("mix") ? args["mix"].toDouble(-1) : v.m_scene.mix;
        if (!reference || *reference < 0 || *reference >= count || mix < 0 || mix > 1 ||
            (count > 1 && *primary == *reference) || (count < 2 && mode >= int(CompareMode::Wipe))) {
            reject("Choose distinct comparison clips and a mix value between 0 and 1.");
            return;
        }
        v.setPlayback(0);
        if (v.m_scene.mode != mode || v.m_scene.primary != *primary || v.m_scene.reference != *reference || v.m_scene.mix != mix) {
            v.m_scene.mode = mode;
            v.m_scene.primary = *primary;
            v.m_scene.reference = *reference;
            v.m_scene.mix = mix;
            v.m_editReference = false;
            v.markDirty();
            v.updateRange();
            v.updateEditor();
            v.invalidate();
        }
    } else if (tool == "set_transforms") {
        if (v.m_canvas->gestureActive()) {
            reject("Finish the current viewport gesture and retry.");
            return;
        }
        QMap<int, ClipTransform> updates;
        const auto error = stageTransforms(args, v.scene(), updates);
        if (!error.isEmpty()) { reject(error); return; }
        for (auto it = updates.cbegin(); it != updates.cend(); ++it)
            v.applyTransform(it.key(), it.value());
    } else if (tool == "seek_frame" || tool == "capture_viewport") {
        positionForRequest(socket, args, tool == "capture_viewport");
        return;
    } else {
        reject("Unknown review tool: " + tool);
        return;
    }
    finish(socket, success(state()));
}

QJsonObject ReviewControl::captureViewport(int frame, int maxWidth, const QString &pencilMode) const {
    auto &canvas = *window.m_canvas;
    QImage image = canvas.captureFrame(pencilMode == "overlay");
    if (image.isNull()) return failure("Could not capture the viewport.");
    if (image.width() > maxWidth || image.height() > 2048)
        image = image.scaled(maxWidth, 2048, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG")) return failure("PNG encoding failed.");
    auto pencil = canvas.pencilMetadata(image.size(), pencilMode != "omit");
    pencil.insert("mode", pencilMode);
    return success({{"frame", frame}, {"width", image.width()}, {"height", image.height()}, {"grease_pencil", pencil},
                    {"mimeType", "image/png"}, {"data", QString::fromLatin1(png.toBase64())}});
}

void ReviewControl::positionForRequest(QLocalSocket &socket, const QJsonObject &args, bool capture) {
    auto &v = window;
    const auto frame = capture && !args.contains("frame")
        ? std::optional<int>(v.m_annotationFrame.value_or(v.currentFrame()))
        : integer(args["frame"]);
    const auto width = args.contains("max_width") ? integer(args["max_width"]) : std::optional<int>(1280);
    const QString pencilMode = args.contains("grease_pencil") ? args["grease_pencil"].toString() : QStringLiteral("overlay");
    if (capture && pencilMode != "overlay" && pencilMode != "separate" && pencilMode != "omit") {
        finish(socket, failure("grease_pencil must be overlay, separate, or omit."));
        return;
    }
    if (v.m_canvas->pencilGestureActive()) {
        finish(socket, failure("Finish the current Grease Pencil stroke and retry."));
        return;
    }
    if (!frame || !width || *width < 64 || *width > 2048 || v.m_sources.empty()) {
        finish(socket, failure("Open media and supply an integer frame and a max_width of 64 to 2048 pixels."));
        return;
    }

    v.setPlayback(0);
    positioning = &socket;
    auto *poll = new QTimer(&socket);
    poll->setInterval(12);
    QElapsedTimer elapsed;
    elapsed.start();
    // Defer seeking until metadata fixes the true mixed-rate timeline range.
    auto advance = [this, poll, &socket, capture, frame = *frame, width = *width, pencilMode, elapsed,
                    revision = v.m_reviewRevision, sought = false]() mutable {
        auto done = [&](const QJsonObject &reply) {
            poll->stop();
            positioning = nullptr;
            finish(socket, reply);
        };
        auto &v = window;
        if (elapsed.elapsed() >= 30000) { done(failure("Timed out waiting for the requested frame.")); return; }
        if (v.m_reviewRevision != revision || v.m_direction || v.m_canvas->pencilGestureActive() ||
            QApplication::activeModalWidget()) {
            done(failure("The review session changed while waiting for the frame."));
            return;
        }
        for (const auto &s : v.m_sources) if (!s.info.ready && s.info.error.isEmpty()) return;
        for (int i : v.visibleIndices()) {
            const auto &s = v.m_sources[i];
            if (!s.info.error.isEmpty()) { done(failure(s.info.error)); return; }
        }
        if (frame < v.m_first || frame > v.m_last) {
            done(failure(QString("Frame %1 is outside the project range [%2, %3].").arg(frame).arg(v.m_first).arg(v.m_last)));
            return;
        }
        if (!sought) {
            sought = true;
            v.seek(frame);
        }
        if (v.currentFrame() != frame) { done(failure("The playhead moved during the request.")); return; }
        if (v.m_renderDirty || v.m_annotationFrame != frame) return;
        done(capture ? captureViewport(frame, width, pencilMode) : success(state()));
    };
    connect(poll, &QTimer::timeout, &socket, std::move(advance));
    poll->start();
}
} // namespace fv
