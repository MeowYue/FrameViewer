#include "ReviewControl.h"
#include "ExchangeSend.h"
#include "ReviewWindow.h"
#include "ProjectTabs.h"
#include "ReviewPackage.h"
#include "Timeline.h"

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace fv {
namespace {
const QStringList modes{"single", "tiles", "wipe", "overlay"};

QJsonObject success(const QJsonObject &result) { return {{"ok", true}, {"result", result}}; }
QJsonObject failure(const QString &error) { return {{"ok", false}, {"error", error}}; }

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
            {"rotation_degrees", t.rotation}, {"scale_percent", t.scale * 100.},
            {"pivot_x_percent", t.pivot.x() * 100.}, {"pivot_y_percent", t.pivot.y() * 100.},
            {"pivot_angle_degrees", t.pivotAngle}, {"pivot_anchor_x_percent", t.pivotAnchor.x() * 100.},
            {"pivot_anchor_y_percent", t.pivotAnchor.y() * 100.}};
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
        auto pivot = t.pivot;
        std::optional<double> anchorX, anchorY;
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
            const auto key = it.key();
            const double value = it.value().toDouble(std::numeric_limits<double>::quiet_NaN());
            if (key == "x_percent" && value >= -1.e6 && value <= 1.e6)
                t.translation.setX(value / 100.);
            else if (key == "y_percent" && value >= -1.e6 && value <= 1.e6)
                t.translation.setY(value / 100.);
            else if (key == "rotation_degrees" && value >= -360. && value <= 360.)
                t.rotation = std::fmod(value, 360.);
            else if (key == "pivot_x_percent" && value >= -1.e6 && value <= 1.e6)
                pivot.setX(value / 100.);
            else if (key == "pivot_y_percent" && value >= -1.e6 && value <= 1.e6)
                pivot.setY(value / 100.);
            else if (key == "pivot_anchor_x_percent" && value >= -1.e9 && value <= 1.e9)
                anchorX = value / 100.;
            else if (key == "pivot_anchor_y_percent" && value >= -1.e9 && value <= 1.e9)
                anchorY = value / 100.;
            else if (key == "pivot_angle_degrees" && value >= -360. && value <= 360.)
                t.pivotAngle = std::remainder(value, 360.);
            else if (key == "scale_percent" && value >= 100. * ClipTransform::minScale &&
                     value <= 100. * ClipTransform::maxScale)
                t.scale = value / 100.;
            else
                return QStringLiteral("Unknown transform field or invalid numeric range for '%1' on clip %2.").arg(key).arg(*index);
        }
        // First relocate the pivot on the pre-edit image, then apply the
        // requested rotation and scale about it, independent of JSON key order.
        auto original = scene.clips[*index].transform;
        if (!original.repositionPivot(pivot))
            return QStringLiteral("The relocated pivot exceeds the supported coordinate range on clip %1.").arg(*index);
        t.pivot = pivot;
        t.pivotAnchor = {anchorX.value_or(original.pivotAnchor.x()), anchorY.value_or(original.pivotAnchor.y())};
        updates.insert(*index, t);
    }
    return {};
}
} // namespace

ReviewControl::ReviewControl(ProjectTabs &host) : tabs(host) {}

QJsonObject ReviewControl::tabList() const {
    QJsonArray items;
    for (const auto *v : tabs.projects()) {
        items.append(QJsonObject{{"tab_id", tabs.idFor(v)}, {"name", v->projectName()},
                                 {"project", v->projectPath().isEmpty() ? QJsonValue::Null : QJsonValue(v->projectPath())},
                                 {"dirty", v->isDirty()}, {"clip_count", v->scene().clips.size()}});
    }
    return {{"active_tab_id", tabs.idFor(tabs.activeProject())}, {"tabs", items}};
}

QJsonObject ReviewControl::state(const ReviewWindow &v) const {
    const auto &sc = v.scene();
    const auto focus = v.m_timeline->focusRange();
    QJsonArray clips;
    for (int i = 0; i < sc.clips.size(); ++i) {
        const auto &info = v.m_sources[i].info;
        const int shown = v.m_annotationFrame ? v.displayFrame(i, *v.m_annotationFrame) : -1;
        clips.append(QJsonObject{{"index", i}, {"path", sc.clips[i].path}, {"ready", info.ready},
            {"error", info.error}, {"fps", info.fps}, {"frame_count", info.frameCount},
            {"index_complete", info.indexComplete}, {"still_image", info.stillImage},
            {"transform", transformState(sc.clips[i].transform)},
            {"source_frame", shown >= 0 ? QJsonValue(shown) : QJsonValue::Null}});
    }
    return {{"tab_id", tabs.idFor(&v)}, {"name", v.projectName()}, {"active", tabs.activeProject() == &v},
        {"project", v.m_path.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(v.m_path)},
        {"project_note", sc.note()},
        {"playback_speed", sc.playbackSpeed.toJson()}, {"effective_playback_rate", sc.playbackSpeed.effectiveAt(sc.frame)},
        {"dirty", v.m_dirty}, {"fps", sc.fps}, {"frame", sc.frame},
        {"presented_frame", v.m_annotationFrame ? QJsonValue(*v.m_annotationFrame) : QJsonValue::Null},
        {"first_frame", v.m_first}, {"last_frame", v.m_last}, {"playing", v.m_direction},
        {"focus_range", QJsonObject{{"first", focus.first}, {"last", focus.last}}},
        {"isolated_clip", v.m_isolatedSource >= 0 ? QJsonValue(v.m_isolatedSource) : QJsonValue(QJsonValue::Null)},
        {"mode", modes.at(sc.mode)}, {"primary", sc.primary}, {"reference", sc.reference},
        {"mix", sc.mix}, {"clips", clips}};
}

void ReviewControl::dispatch(QObject &request, const QString &tool, const QJsonObject &arguments, Reply reply) {
    auto reject = [&](const QString &error) { reply(failure(error)); };
    if (tool == "list_receivers") {
        listExchangeReceivers(request, arguments, std::move(reply));
        return;
    }
    if (tool == "list_tabs") {
        reply(success(tabList()));
        return;
    }
    auto args = arguments;
    const auto targetId = args.take("tab_id");
    ReviewWindow *project = targetId.isUndefined() ? tabs.activeProject() : tabs.findProject(targetId.toString());
    if (!project || ((tool == "switch_tab" || tool == "close_tab") && targetId.isUndefined())) {
        reject("Supply a valid tab_id from list_tabs.");
        return;
    }
    if (tool == "get_state") {
        reply(success(state(*project)));
        return;
    }
    if (tool == "list_annotations") {
        QJsonArray frames;
        const auto &marks = project->scene().annotations.frames;
        for (auto it = marks.cbegin(); it != marks.cend(); ++it) {
            if (!it.value().isEmpty())
                frames.append(QJsonObject{{"frame", it.key()}, {"stroke_count", it.value().size() - pencilTextCount(it.value())},
                                          {"text_count", pencilTextCount(it.value())}});
        }
        reply(success({{"tab_id", tabs.idFor(project)}, {"frames", frames}}));
        return;
    }
    if (QApplication::activeModalWidget()) {
        reject("Finish the open dialog in FrameViewer and retry.");
        return;
    }
    if (tool == "new_tab") {
        const auto activate = args.value("activate");
        if (!activate.isUndefined() && !activate.isBool()) { reject("activate must be a boolean."); return; }
        reply(success(state(*tabs.newTab(activate.toBool(true)))));
        return;
    }
    if (tool == "switch_tab") {
        tabs.activateTab(targetId.toString());
        reply(success(state(*project)));
        return;
    }
    if (positioning.value(tabs.idFor(project)) || project->m_canvas->gestureActive()) {
        reject("Finish the pending frame request or viewport gesture in this tab and retry.");
        return;
    }
    if (tool == "close_tab") {
        QString error;
        if (!tabs.closeTab(targetId.toString(), false, error)) { reject(error); return; }
        reply(success(tabList()));
        return;
    }
    if (tool == "open_project") {
        const auto path = args["path"].toString();
        if (!validFile(path) || !isProjectFile(path)) {
            reject("Expected a readable absolute .frameview or .frameviewpkg file path.");
            return;
        }
        QString error;
        project = tabs.openInTab(path, targetId.isUndefined() ? nullptr : project, error);
        if (!project) { reject(error); return; }
        reply(success(state(*project)));
        return;
    }
    auto &v = *project;
    if (tool == "send_review") {
        if (pendingDeliveries >= 2) { reject("Two uploads are already in progress. Retry when one finishes."); return; }
        ++pendingDeliveries;
        sendExchangeReview(*this, v.scene(), v.projectName(), args,
                           [this, context = QPointer(&request), reply = std::move(reply)](QJsonObject outcome) {
            --pendingDeliveries;
            if (context) reply(std::move(outcome));
        });
        return;
    }
    if (tool == "rename_tab") {
        const auto name = args["name"].toString().trimmed();
        if (name.isEmpty() || name.size() > 160) { reject("Supply a tab name of 1 to 160 characters."); return; }
        v.renameProject(name);
    } else if (tool == "add_text_annotation" || tool == "add_stroke_annotation") {
        QString error;
        if (!v.addAnnotation(tool, args, error)) { reject(error); return; }
    } else if (tool == "save_project") {
        const QString path = args.contains("path") ? args.value("path").toString() :
                             (v.m_suggestRenamedPath ? v.suggestedProjectPath() : v.projectPath());
        const QFileInfo file(path);
        if (!file.isAbsolute() || !isProjectFile(path)) {
            reject("Supply an absolute .frameview or .frameviewpkg path for the first save or Save As.");
            return;
        }
        for (const auto *other : tabs.projects()) {
            if (other != project && !other->projectPath().isEmpty() && QFileInfo(other->projectPath()) == file) {
                reject("This destination belongs to another open tab.");
                return;
            }
        }
        if (file.exists() && (v.projectPath().isEmpty() || QFileInfo(v.projectPath()) != file)) {
            reject("Choose a new path for Save As. A different project already exists at this path.");
            return;
        }
        if (isReviewPackage(path)) {
            v.writePackageAsync(path, [control = QPointer(this), context = QPointer(&request),
                                       window = QPointer(&v), path, reply = std::move(reply)](bool ok, const QString &error) {
                if (!control || !context) return;
                if (!ok) reply(failure(error));
                else if (window) reply(success(control->state(*window)));
                else reply(success({{"project", path}, {"closed", true}}));
            });
            return;
        }
        QString error;
        if (!v.writeProject(path, error)) { reject(error); return; }
    } else if (tool == "remove_media") {
        const auto index = integer(args["index"]);
        if (!index || !v.removeClip(*index)) { reject("Supply a valid zero-based clip index from get_state."); return; }
    } else if (tool == "reload_media") {
        const auto index = integer(args["index"]);
        if (!index || !v.source(*index)) { reject("Supply a valid clip index from get_state."); return; }
        const auto path = v.scene().clips[*index].path;
        if (!validFile(path)) { reject("The clip source file is missing or unreadable."); return; }
        v.replaceMedia(*index, path);
    } else if (tool == "add_media") {
        const auto paths = args["paths"].toArray();
        if (paths.isEmpty() || paths.size() > 64) { reject("Supply 1 to 64 video or image paths."); return; }
        QStringList files;
        for (const auto &item : paths) {
            const auto path = item.toString();
            if (!validFile(path) || isProjectFile(path)) {
                reject("Expected a readable absolute video or image file path: " + path);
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
        if (v.m_isolatedSource >= 0) v.setIsolation(-1);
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
        positionForRequest(v, request, args, tool == "capture_viewport", std::move(reply));
        return;
    } else {
        reject("Unknown review tool: " + tool);
        return;
    }
    reply(success(state(v)));
}

QJsonObject ReviewControl::captureViewport(ReviewWindow &window, int frame, int maxWidth, const QString &pencilMode) const {
    window.prepareCaptureLayout();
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
    const auto &speed = window.scene().playbackSpeed;
    return success({{"tab_id", tabs.idFor(&window)}, {"frame", frame}, {"width", image.width()}, {"height", image.height()},
                    {"playback_speed", speed.toJson()}, {"effective_playback_rate", speed.effectiveAt(frame)}, {"grease_pencil", pencil},
                    {"mimeType", "image/png"}, {"data", QString::fromLatin1(png.toBase64())}});
}

void ReviewControl::positionForRequest(ReviewWindow &v, QObject &request, const QJsonObject &args, bool capture, Reply reply) {
    const auto frame = capture && !args.contains("frame")
        ? std::optional<int>(v.m_annotationFrame.value_or(v.currentFrame()))
        : integer(args["frame"]);
    const auto width = args.contains("max_width") ? integer(args["max_width"]) : std::optional<int>(1280);
    const QString pencilMode = args.contains("grease_pencil") ? args["grease_pencil"].toString() : QStringLiteral("overlay");
    if (capture && pencilMode != "overlay" && pencilMode != "separate" && pencilMode != "omit") {
        reply(failure("grease_pencil must be overlay, separate, or omit."));
        return;
    }
    if (v.m_canvas->pencilGestureActive()) {
        reply(failure("Finish the current Grease Pencil stroke and retry."));
        return;
    }
    if (!frame || !width || *width < 64 || *width > 2048 || v.m_sources.empty()) {
        reply(failure("Open media and supply an integer frame and a max_width of 64 to 2048 pixels."));
        return;
    }

    v.setPlayback(0);
    const auto tabId = tabs.idFor(&v);
    positioning.insert(tabId, &request);
    auto *poll = new QTimer(&request);
    poll->setInterval(12);
    QElapsedTimer elapsed;
    elapsed.start();
    // A container without a duration can grow its provisional project range.
    auto advance = [this, poll, reply = std::move(reply), tabId, capture, frame = *frame, width = *width, pencilMode, elapsed,
                    revision = v.m_reviewRevision, sought = false]() mutable {
        auto done = [&](const QJsonObject &result) {
            poll->stop();
            positioning.remove(tabId);
            reply(result);
        };
        auto *project = tabs.findProject(tabId);
        if (!project) { done(failure("The requested tab was closed.")); return; }
        auto &v = *project;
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
            if (frame > v.m_last && std::any_of(v.m_sources.cbegin(), v.m_sources.cend(), [](const auto &s) {
                    return !s.info.indexComplete && s.info.error.isEmpty();
                }))
                return;
            done(failure(QString("Frame %1 is outside the project range [%2, %3].").arg(frame).arg(v.m_first).arg(v.m_last)));
            return;
        }
        if (!sought) {
            sought = true;
            v.seek(frame);
        }
        if (v.currentFrame() != frame) { done(failure("The playhead moved during the request.")); return; }
        if (v.m_renderDirty || v.m_annotationFrame != frame) return;
        done(capture ? captureViewport(v, frame, width, pencilMode) : success(state(v)));
    };
    connect(poll, &QTimer::timeout, &request, std::move(advance));
    poll->start();
}
} // namespace fv
