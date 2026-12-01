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
#include <limits>

namespace fv {
bool isValidProjectRate(double fps) {
    return std::isfinite(fps) && fps >= 0.001 && fps <= 1000.;
}

void Annotations::retime(double oldRate, double newRate) {
    if (oldRate == newRate || frames.isEmpty() || !isValidProjectRate(oldRate) || !isValidProjectRate(newRate))
        return;
    const double scale = newRate / oldRate;
    QMap<int, QVector<PencilStroke>> converted;
    for (auto it = frames.begin(); it != frames.end(); ++it) {
        const double frame = std::round(it.key() * scale);
        const int key = int(std::clamp(frame, double(std::numeric_limits<int>::min()),
                                       double(std::numeric_limits<int>::max())));
        // When several source frames land on one tick, retain all strokes in time order.
        converted[key] += std::move(it.value());
    }
    frames = std::move(converted);
}

QJsonArray pencilStrokesJson(const QVector<PencilStroke> &strokes) {
    QJsonArray result;
    for (const auto &stroke : strokes) {
        QJsonArray points;
        for (const auto &point : stroke.points) {
            points.append(point.x());
            points.append(point.y());
        }
        result.append(QJsonObject{{"color", stroke.color.name(QColor::HexArgb)}, {"width", stroke.width},
                                  {"points", points}});
    }
    return result;
}

namespace {
QJsonObject writeAnnotations(const Annotations &annotations) {
    const auto &settings = annotations.settings;
    QJsonObject object{{"color", settings.color.name(QColor::HexArgb)}, {"width", settings.width},
                       {"ghosting", settings.ghosting}, {"before", settings.before},
                       {"after", settings.after}, {"fade", settings.fade}};
    if (!annotations.referenceSize.isEmpty())
        object.insert("referenceSize", QJsonArray{annotations.referenceSize.width(), annotations.referenceSize.height()});
    QJsonArray frames;
    for (auto it = annotations.frames.cbegin(); it != annotations.frames.cend(); ++it) {
        if (it.value().isEmpty())
            continue;
        frames.append(QJsonObject{{"frame", it.key()}, {"strokes", pencilStrokesJson(it.value())}});
    }
    object.insert("frames", frames);
    return object;
}

bool readBrush(const QJsonObject &item, QColor &color, double &width) {
    color = QColor::fromString(item["color"].toString());
    width = item["width"].toDouble(-1);
    return color.isValid() && width >= PencilSettings::minWidth && width <= PencilSettings::maxWidth;
}

bool readAnnotations(const QJsonObject &object, Annotations &annotations) {
    auto &settings = annotations.settings;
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
        auto &strokes = annotations.frames[int(key)];
        const auto entries = item["strokes"].toArray();
        strokes.reserve(entries.size());
        for (const auto &value : entries) {
            const auto json = value.toObject();
            PencilStroke stroke;
            const auto xy = json["points"].toArray();
            if (!readBrush(json, stroke.color, stroke.width) || xy.isEmpty() || xy.size() % 2 != 0)
                return false;
            stroke.points.reserve(xy.size() / 2);
            for (qsizetype i = 0; i < xy.size(); i += 2) {
                if (!xy[i].isDouble() || !xy[i + 1].isDouble())
                    return false;
                stroke.points.append({xy[i].toDouble(), xy[i + 1].toDouble()});
            }
            strokes.append(std::move(stroke));
        }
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
    const QDir directory = QFileInfo(path).absoluteDir();
    QJsonArray clips;
    for (const auto &clip : scene.clips) {
        clips.append(QJsonObject{
            {"path", directory.relativeFilePath(clip.path)},
            {"in", clip.in},
            {"out", clip.out},
            {"offset", clip.offset},
            {"phaseSeconds", clip.phaseSeconds},
            {"crop", QJsonArray{clip.crop.left(), clip.crop.top(), clip.crop.right(), clip.crop.bottom()}},
            {"transform", QJsonObject{{"x", clip.transform.translation.x()},
                                      {"y", clip.transform.translation.y()},
                                      {"rotation", clip.transform.rotation},
                                      {"scale", clip.transform.scale}}}});
    }
    const bool withAnnotations = !scene.annotations.frames.isEmpty() || !scene.annotations.referenceSize.isEmpty() ||
                                 scene.annotations.settings != PencilSettings{};
    QJsonObject object{{"format", "FrameViewer"},
                       {"version", withAnnotations ? 2 : 1},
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
    QJsonParseError parser;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parser);
    const auto object = document.object();
    const int version = object.value("version").toInt();
    if (parser.error != QJsonParseError::NoError || object.value("format") != "FrameViewer" ||
        (version != 1 && version != 2) || !object.value("clips").isArray()) {
        error = QStringLiteral("无法识别此工程文件或工程版本。");
        return false;
    }
    Scene result;
    if ((version == 2 || object.contains("annotations")) &&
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
