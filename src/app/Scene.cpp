#include "Scene.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace fv {
bool isValidProjectRate(double fps) {
    return std::isfinite(fps) && fps >= 0.001 && fps <= 1000.;
}

double snapTick(double tick, double magnitude) {
    const double whole = std::round(tick);
    const double tolerance = 4. * std::numeric_limits<double>::epsilon() *
                             std::max({1., std::abs(tick), std::abs(magnitude)});
    return std::abs(tick - whole) <= tolerance ? whole : tick;
}

bool isValidPlaybackSpeed(double speed) {
    return speed >= PlaybackSpeed::minRate && speed <= PlaybackSpeed::maxRate;
}

bool PlaybackSpeed::isValid() const {
    if (!isValidPlaybackSpeed(global) || ranges.size() > maxRanges) return false;
    for (qsizetype i = 0; i < ranges.size(); ++i) {
        const auto &r = ranges[i];
        if (!isValidPlaybackSpeed(r.rate) || r.first > r.last || (i > 0 && ranges[i - 1].last >= r.first))
            return false;
    }
    return true;
}

static auto rangeAtOrAfter(const QVector<SpeedRange> &ranges, int frame) {
    return std::lower_bound(ranges.cbegin(), ranges.cend(), frame,
                            [](const SpeedRange &r, int f) { return r.last < f; });
}

double PlaybackSpeed::effectiveAt(int frame) const {
    const auto it = rangeAtOrAfter(ranges, frame);
    return it != ranges.cend() && it->first <= frame ? global * it->rate : global;
}

int PlaybackSpeed::nextBoundary(int frame, int direction, int limit) const {
    const auto it = rangeAtOrAfter(ranges, frame);
    if (direction > 0) {
        if (it == ranges.cend()) return limit;
        if (frame < it->first) return std::min(limit, it->first);
        return it->last >= limit ? limit : it->last + 1;
    }
    if (direction < 0) {
        if (it != ranges.cend() && it->first <= frame)
            return it->first <= limit ? limit : it->first - 1;
        return it == ranges.cbegin() ? limit : std::max(limit, std::prev(it)->last);
    }
    return frame;
}

QJsonObject PlaybackSpeed::toJson() const {
    QJsonArray entries;
    for (const auto &r : ranges)
        entries.append(QJsonObject{{"first", r.first}, {"last", r.last}, {"rate", r.rate}});
    return {{"global", global}, {"ranges", entries}};
}

bool PlaybackSpeed::retime(double oldFps, double newFps) {
    if (!isValidProjectRate(oldFps) || !isValidProjectRate(newFps)) return false;
    if (oldFps == newFps || ranges.isEmpty()) return true;
    const double scale = newFps / oldFps;
    QVector<SpeedRange> converted;
    converted.reserve(ranges.size());
    for (const auto &r : ranges) {
        // Use the same half-open time boundary for adjacent ranges. A range
        // shorter than a new tick disappears if it contains no new frame start.
        const double first = std::ceil(snapTick(r.first * scale));
        const double end = std::ceil(snapTick((double(r.last) + 1.) * scale));
        if (first == end) continue;
        if (first < -1000000000. || end - 1. > 1000000000.) return false;
        converted.append({int(first), int(end - 1.), r.rate});
    }
    ranges = std::move(converted);
    return true;
}

void Annotations::retime(double oldRate, double newRate) {
    if (oldRate == newRate || frames.isEmpty() || !isValidProjectRate(oldRate) || !isValidProjectRate(newRate))
        return;
    const double scale = newRate / oldRate;
    QMap<int, PencilMarks> converted;
    for (auto it = frames.begin(); it != frames.end(); ++it) {
        const double frame = std::round(it.key() * scale);
        const int key = int(std::clamp(frame, double(std::numeric_limits<int>::min()),
                                       double(std::numeric_limits<int>::max())));
        // When several source frames land on one tick, retain all strokes in time order.
        converted[key] += std::move(it.value());
    }
    frames = std::move(converted);
}

qsizetype pencilTextCount(const PencilMarks &marks) {
    return std::count_if(marks.cbegin(), marks.cend(), [](const auto &mark) {
        return std::holds_alternative<PencilText>(mark);
    });
}

QJsonObject pencilMarksJson(const PencilMarks &marks) {
    QJsonArray strokes, texts;
    for (qsizetype index = 0; index < marks.size(); ++index) {
        if (const auto *stroke = std::get_if<PencilStroke>(&marks[index])) {
            QJsonArray points;
            for (const auto &point : stroke->points) {
                points.append(point.x());
                points.append(point.y());
            }
            auto color = stroke->color;
            if (stroke->marker) color.setAlpha(PencilStroke::markerAlpha);
            QJsonObject line{{"color", color.name(QColor::HexArgb)}, {"width", stroke->width}, {"points", points}};
            if (stroke->marker) line.insert("marker", true);
            strokes.append(line);
        } else {
            const auto &note = std::get<PencilText>(marks[index]);
            QJsonObject text{{"index", index}, {"color", note.color.name(QColor::HexArgb)},
                             {"x", note.position.x()}, {"y", note.position.y()},
                             {"font_size", note.fontSize}, {"text", note.text}};
            if (note.rotation != 0.) text.insert("rotation_degrees", note.rotation);
            texts.append(text);
        }
    }
    QJsonObject result{{"strokes", strokes}};
    if (!texts.isEmpty()) result.insert("texts", texts);
    return result;
}

namespace {
bool readPlaybackSpeed(const QJsonValue &value, PlaybackSpeed &speed) {
    const auto obj = value.toObject();
    const auto list = obj.value("ranges");
    if (!list.isArray() || list.toArray().size() > PlaybackSpeed::maxRanges) return false;
    speed.global = obj.value("global").toDouble(0.);
    for (const auto &entry : list.toArray()) {
        const auto range = entry.toObject();
        const auto invalid = std::numeric_limits<qint64>::max();
        const auto first = range.value("first").toInteger(invalid);
        const auto last = range.value("last").toInteger(invalid);
        if (first < std::numeric_limits<int>::min() || first > std::numeric_limits<int>::max() ||
            last < std::numeric_limits<int>::min() || last > std::numeric_limits<int>::max())
            return false;
        speed.ranges.append({int(first), int(last), range.value("rate").toDouble(0.)});
    }
    return speed.isValid();
}

bool validMetadata(const QJsonObject &metadata, QString &error) {
    const auto note = metadata.value("note");
    if (note.isUndefined() || (note.isString() && note.toString().size() <= Scene::maxNoteLength))
        return true;
    error = QStringLiteral("工程备注必须是文本，长度不能超过 4096 个 UTF-16 码元。");
    return false;
}

QJsonObject writeAnnotations(const Annotations &annotations) {
    const auto &settings = annotations.settings;
    QJsonObject object{{"color", settings.color.name(QColor::HexArgb)}, {"width", settings.width},
                       {"ghosting", settings.ghosting}, {"before", settings.before},
                       {"after", settings.after}, {"fade", settings.fade}};
    if (settings.fontSize != PencilSettings{}.fontSize) object.insert("font_size", settings.fontSize);
    if (settings.markerWidth != PencilSettings{}.markerWidth) object.insert("marker_width", settings.markerWidth);
    if (!annotations.referenceSize.isEmpty())
        object.insert("referenceSize", QJsonArray{annotations.referenceSize.width(), annotations.referenceSize.height()});
    QJsonArray frames;
    for (auto it = annotations.frames.cbegin(); it != annotations.frames.cend(); ++it) {
        if (it.value().isEmpty())
            continue;
        auto frame = pencilMarksJson(it.value());
        frame.insert("frame", it.key());
        frames.append(frame);
    }
    object.insert("frames", frames);
    return object;
}

bool readBrush(const QJsonObject &item, QColor &color, double &width) {
    color = QColor::fromString(item["color"].toString());
    width = item["width"].toDouble(-1);
    return color.isValid() && width >= PencilSettings::minWidth && width <= PencilSettings::maxWidth;
}

bool readMarks(const QJsonObject &item, PencilMarks &marks) {
    if (!item["strokes"].isArray() || (item.contains("texts") && !item["texts"].isArray())) return false;
    const auto strokes = item["strokes"].toArray();
    const auto texts = item["texts"].toArray();
    const qsizetype total = strokes.size() + texts.size();
    marks.reserve(total);
    qsizetype line = 0, text = 0;
    for (qsizetype i = 0; i < total; ++i) {
        if (text < texts.size()) {
            const auto json = texts[text].toObject();
            const auto position = json["index"].toInteger(-1);
            if (position < i || position >= total) return false;
            if (position == i) {
                const auto color = QColor::fromString(json["color"].toString());
                const auto fontSize = json["font_size"].toDouble(-1);
                const auto value = json["text"].toString();
                if (!color.isValid() || !json["x"].isDouble() || !json["y"].isDouble() ||
                    !(fontSize > 0) || value.trimmed().isEmpty() ||
                    value.size() > PencilSettings::maxTextLength) return false;
                const auto rotation = json["rotation_degrees"];
                if (!rotation.isUndefined() && !rotation.isDouble()) return false;
                marks.append(PencilText{color, fontSize, {json["x"].toDouble(), json["y"].toDouble()}, value,
                                        std::fmod(rotation.toDouble(), 360.)});
                ++text;
                continue;
            }
        }
        if (line >= strokes.size()) return false;
        const auto json = strokes[line++].toObject();
        PencilStroke stroke;
        const auto xy = json["points"].toArray();
        stroke.color = QColor::fromString(json["color"].toString());
        stroke.width = json["width"].toDouble(-1);
        if (!stroke.color.isValid() || !(stroke.width > 0) || xy.isEmpty() || xy.size() % 2 != 0)
            return false;
        const auto marker = json["marker"];
        if (!marker.isUndefined() && !marker.isBool()) return false;
        if (marker.toBool()) stroke.setMarker();
        stroke.points.reserve(xy.size() / 2);
        for (qsizetype p = 0; p < xy.size(); p += 2) {
            if (!xy[p].isDouble() || !xy[p + 1].isDouble()) return false;
            stroke.points.append({xy[p].toDouble(), xy[p + 1].toDouble()});
        }
        marks.append(std::move(stroke));
    }
    return true;
}

bool readAnnotations(const QJsonObject &object, Annotations &annotations) {
    auto &settings = annotations.settings;
    if (object.contains("marker_width")) {
        settings.markerWidth = object["marker_width"].toDouble(-1);
        if (settings.markerWidth < PencilSettings::minWidth || settings.markerWidth > PencilSettings::maxWidth)
            return false;
    }
    if (object.contains("font_size")) {
        settings.fontSize = object["font_size"].toDouble(-1);
        if (settings.fontSize < PencilSettings::minFontSize || settings.fontSize > PencilSettings::maxFontSize)
            return false;
    }
    settings.before = object["before"].toInt(-1);
    settings.after = object["after"].toInt(-1);
    if (!readBrush(object, settings.color, settings.width) ||
        settings.before < 0 || settings.before > PencilSettings::maxGhostFrames ||
        settings.after < 0 || settings.after > PencilSettings::maxGhostFrames ||
        !object["ghosting"].isBool() || !object["fade"].isBool() || !object["frames"].isArray())
        return false;
    settings.ghosting = object["ghosting"].toBool();
    settings.fade = object["fade"].toBool();
    if (object.contains("referenceSize")) {
        const auto size = object["referenceSize"].toArray();
        if (size.size() != 2 || size[0].toDouble() < 1 || size[1].toDouble() < 1)
            return false;
        annotations.referenceSize = {size[0].toDouble(), size[1].toDouble()};
    }
    const auto frames = object["frames"].toArray();
    if (!frames.isEmpty() && annotations.referenceSize.isEmpty())
        return false;
    for (const auto &entry : frames) {
        const auto item = entry.toObject();
        const auto key = item["frame"].toInteger(std::numeric_limits<qint64>::max());
        if (key < std::numeric_limits<int>::min() || key > std::numeric_limits<int>::max() ||
            !item["strokes"].isArray() || annotations.frames.contains(int(key)))
            return false;
        if (!readMarks(item, annotations.frames[int(key)])) return false;
    }
    return true;
}
} // namespace

QString sourceTag(int index) {
    QString result;
    for (++index; index > 0; index = (index - 1) / 26)
        result.prepend(QChar(u'A' + (index - 1) % 26));
    return result;
}

bool saveScene(const QString &path, const Scene &scene, QString &error) {
    if (!validMetadata(scene.metadata, error)) return false;
    if (!scene.playbackSpeed.isValid()) {
        error = QStringLiteral("工程中的播放倍速或倍速区间无效。");
        return false;
    }
    const QDir directory = QFileInfo(path).absoluteDir();
    QJsonArray clips;
    for (const auto &clip : scene.clips) {
        const auto &t = clip.transform;
        QJsonObject placement{{"x", t.translation.x()}, {"y", t.translation.y()},
                              {"rotation", t.rotation}, {"scale", t.scale}};
        if (!t.pivot.isNull() || !t.pivotAnchor.isNull() || t.pivotAngle != 0.) {
            placement.insert("pivot", QJsonArray{t.pivot.x(), t.pivot.y()});
            placement.insert("pivotAnchor", QJsonArray{t.pivotAnchor.x(), t.pivotAnchor.y()});
            placement.insert("pivotAngle", t.pivotAngle);
        }
        clips.append(QJsonObject{
            {"path", directory.relativeFilePath(clip.path)},
            {"in", clip.in},
            {"out", clip.out},
            {"offset", clip.offset},
            {"phaseSeconds", clip.phaseSeconds},
            {"crop", QJsonArray{clip.crop.left(), clip.crop.top(), clip.crop.right(), clip.crop.bottom()}},
            {"transform", placement}});
    }
    const bool withAnnotations = !scene.annotations.frames.isEmpty() || !scene.annotations.referenceSize.isEmpty() ||
                                 scene.annotations.settings != PencilSettings{};
    const bool withSpeed = scene.playbackSpeed != PlaybackSpeed{};
    const bool needsVersion3 = !withSpeed && std::any_of(scene.annotations.frames.cbegin(), scene.annotations.frames.cend(),
        [](const PencilMarks &marks) {
            return std::any_of(marks.cbegin(), marks.cend(), [](const PencilMark &mark) {
                const auto *stroke = std::get_if<PencilStroke>(&mark);
                // MCP widths are in captured image pixels, so reference widths can exceed the old brush limits.
                return !stroke || stroke->width < PencilSettings::minWidth || stroke->width > PencilSettings::maxWidth;
            });
        });
    QJsonObject object{{"format", "FrameViewer"},
                       {"version", withSpeed ? 4 : needsVersion3 ? 3 : withAnnotations ? 2 : 1},
                       {"clips", clips},
                       {"fps", scene.fps},
                       {"frame", scene.frame},
                       {"timelineStart", scene.timelineStart},
                       {"primary", scene.primary},
                       {"reference", scene.reference},
                       {"mode", scene.mode},
                       {"mix", scene.mix},
                       {"loop", scene.loop},
                       {"sound", scene.sound},
                       {"overlapOnly", scene.overlapOnly}};
    if (!scene.title.isEmpty()) object.insert("title", scene.title);
    if (!scene.metadata.isEmpty()) object.insert("metadata", scene.metadata);
    if (withSpeed) object.insert("playback_speed", scene.playbackSpeed.toJson());
    if (withAnnotations)
        object.insert("annotations", writeAnnotations(scene.annotations));
    QSaveFile file(path);
    // Keep long freehand paths compact. A pair of adjacent numbers stores each point.
    const auto data = QJsonDocument(object).toJson(withAnnotations ? QJsonDocument::Compact : QJsonDocument::Indented);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

bool loadScene(const QString &path, Scene &scene, QString &error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        error = file.errorString();
        return false;
    }
    return readSceneDocument(QJsonDocument::fromJson(bytes).object(), path, scene, error);
}

bool readSceneDocument(const QJsonObject &object, const QString &path, Scene &scene, QString &error) {
    const int version = object.value("version").toInt();
    if (object.value("format") != "FrameViewer" ||
        (version < 1 || version > 4) || !object.value("clips").isArray()) {
        error = QStringLiteral("无法识别此工程文件或工程版本。");
        return false;
    }
    Scene result;
    result.title = object.value("title").toString().trimmed().left(160);
    if (object.contains("metadata") && !object.value("metadata").isObject()) {
        error = QStringLiteral("工程 metadata 字段必须是对象。");
        return false;
    }
    result.metadata = object.value("metadata").toObject();
    if (!validMetadata(result.metadata, error)) return false;
    if ((version == 4 || object.contains("playback_speed")) &&
        !readPlaybackSpeed(object.value("playback_speed"), result.playbackSpeed)) {
        error = QStringLiteral("播放倍速或倍速区间无效，请检查区间顺序、重叠与倍率。");
        return false;
    }
    if ((version == 2 || version == 3 || object.contains("annotations")) &&
        !readAnnotations(object["annotations"].toObject(), result.annotations)) {
        error = QStringLiteral("工程中的手绘标记数据无效。");
        return false;
    }
    const QDir directory = QFileInfo(path).absoluteDir();
    for (const auto &entry : object["clips"].toArray()) {
        const auto item = entry.toObject();
        const auto mediaPath = item["path"].toString();
        if (mediaPath.isEmpty()) {
            error = QStringLiteral("工程中的素材缺少路径。");
            return false;
        }
        ClipSettings c;
        c.path = QDir::cleanPath(directory.absoluteFilePath(mediaPath));
        c.in = qMax(0, item["in"].toInt());
        c.out = item["out"].toInt(-1);
        c.offset = qBound(-100000000, item["offset"].toInt(), 100000000);
        c.phaseSeconds = qMax(0.0, item["phaseSeconds"].toDouble());
        const auto crop = item["crop"].toArray();
        if (crop.size() == 4)
            c.crop = QMargins(qMax(0, crop[0].toInt()), qMax(0, crop[1].toInt()), qMax(0, crop[2].toInt()),
                              qMax(0, crop[3].toInt()));
        const auto transform = item["transform"].toObject();
        c.transform.translation = {qBound(-10000.0, transform["x"].toDouble(), 10000.0),
                                   qBound(-10000.0, transform["y"].toDouble(), 10000.0)};
        c.transform.rotation = std::fmod(transform["rotation"].toDouble(), 360.0);
        c.transform.scale = qBound(ClipTransform::minScale, transform["scale"].toDouble(1.0),
                                   ClipTransform::maxScale);
        auto readPoint = [&](const QString &key, QPointF fallback, double bound, QPointF &point) {
            if (!transform.contains(key)) { point = fallback; return true; }
            const auto pair = transform.value(key).toArray();
            if (pair.size() != 2 || !pair[0].isDouble() || !pair[1].isDouble()) return false;
            point = {pair[0].toDouble(), pair[1].toDouble()};
            return ClipTransform::validPoint(point, bound);
        };
        if (!readPoint("pivot", {}, ClipTransform::maxPivot, c.transform.pivot) ||
            !readPoint("pivotAnchor", c.transform.pivot, ClipTransform::maxAnchor, c.transform.pivotAnchor)) {
            error = QStringLiteral("素材变换轴心必须是范围内的两个坐标。");
            return false;
        }
        c.transform.pivotAngle = std::remainder(transform["pivotAngle"].toDouble(), 360.);
        result.clips.push_back(c);
    }
    result.fps = object["fps"].toDouble(24);
    if (!isValidProjectRate(result.fps)) {
        error = QStringLiteral("工程帧率无效。");
        return false;
    }
    for (auto &clip : result.clips)
        clip.phaseSeconds = std::min(clip.phaseSeconds, std::nextafter(1.0 / result.fps, 0.0));
    result.frame = object["frame"].toInt();
    result.timelineStart = qBound(-100000000, object["timelineStart"].toInt(), 0);
    result.primary = qBound(0, object["primary"].toInt(), qMax(0, int(result.clips.size()) - 1));
    result.reference = qBound(0, object["reference"].toInt(1), qMax(0, int(result.clips.size()) - 1));
    result.mode = qBound(0, object["mode"].toInt(1), 3);
    result.mix = qBound(0., object["mix"].toDouble(0.5), 1.);
    result.loop = object["loop"].toBool(true);
    result.sound = object["sound"].toBool(true);
    result.overlapOnly = object["overlapOnly"].toBool(false);
    scene = std::move(result);
    return true;
}

} // namespace fv
