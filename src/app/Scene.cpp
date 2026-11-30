#include "Scene.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <cmath>

namespace fv {
bool isValidProjectRate(double fps) {
    return std::isfinite(fps) && fps >= 0.001 && fps <= 1000.;
}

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
    const QJsonObject object{{"format", "FrameViewer"},
                             {"version", 1},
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
    QSaveFile file(path);
    const auto data = QJsonDocument(object).toJson();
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
    if (parser.error != QJsonParseError::NoError || object.value("format") != "FrameViewer" ||
        object.value("version").toInt() != 1 || !object.value("clips").isArray()) {
        error = QStringLiteral("无法识别此工程文件或工程版本。");
        return false;
    }
    Scene result;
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
