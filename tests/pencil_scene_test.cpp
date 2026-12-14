#include "app/Scene.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <array>
#include <limits>

using namespace fv;

class PencilSceneTest : public QObject {
    Q_OBJECT
    QTemporaryDir directory;
    QString path() const { return directory.filePath("review.frameview"); }

private slots:
    void playbackSpeedRoundTrip() {
        Scene scene;
        scene.playbackSpeed = {2., {{-2, 0, .5}, {1, 1, 3.}}};
        const auto &speed = scene.playbackSpeed;
        QCOMPARE(speed.effectiveAt(-3), 2.);
        QCOMPARE(speed.effectiveAt(-2), 1.);
        QCOMPARE(speed.effectiveAt(0), 1.);
        QCOMPARE(speed.effectiveAt(1), 6.);
        QCOMPARE(speed.effectiveAt(2), 2.);

        QString error;
        QVERIFY2(saveScene(path(), scene, error), qPrintable(error));
        QFile file(path());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto rated = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QCOMPARE(rated["version"].toInt(), 4);
        QVERIFY(!rated.contains("annotations"));
        Scene loaded;
        QVERIFY2(loadScene(path(), loaded, error), qPrintable(error));
        QVERIFY(loaded.playbackSpeed == speed);
        QJsonObject doc{{"format", "FrameViewer"}, {"version", 1}, {"clips", QJsonArray{}}};
        auto invalid = [&](const QJsonValue &value) {
            doc["playback_speed"] = value;
            return !readSceneDocument(doc, path(), loaded, error) && loaded.playbackSpeed == speed;
        };
        const QJsonObject segment{{"first", -2}, {"last", 0}, {"rate", .5}};
        QVERIFY(invalid(QJsonValue::Null));
        QVERIFY(invalid(QJsonObject{{"ranges", QJsonArray{}}}));
        QVERIFY(invalid(QJsonObject{{"global", 1}}));
        for (const QJsonValue &bad : {QJsonValue(0.), QJsonValue(8.1), QJsonValue(true), QJsonValue("1")})
            QVERIFY(invalid(QJsonObject{{"global", bad}, {"ranges", QJsonArray{}}}));
        for (const QJsonObject &bad : {QJsonObject{{"first", 0}, {"last", 2}, {"rate", 3}},   // shared frame
                                      QJsonObject{{"first", -5}, {"last", -3}, {"rate", 1}}, // unsorted
                                      QJsonObject{{"first", 4}, {"last", 3}, {"rate", 1}},
                                      QJsonObject{{"first", 1.5}, {"last", 3}, {"rate", 1}},
                                      QJsonObject{{"first", 1}, {"last", 2147483648.}, {"rate", 1}},
                                      QJsonObject{{"first", true}, {"last", 3}, {"rate", 1}},
                                      QJsonObject{{"first", 1}, {"last", 3}, {"rate", false}},
                                      QJsonObject{{"first", 1}, {"last", 3}}}) {
            QVERIFY(invalid(QJsonObject{{"global", 1}, {"ranges", QJsonArray{segment, bad}}}));
        }
        doc.remove("playback_speed");
        doc["version"] = 4;
        QVERIFY(!readSceneDocument(doc, path(), loaded, error));
        doc["version"] = 1;
        QVERIFY(readSceneDocument(doc, path(), loaded, error));
        QVERIFY(loaded.playbackSpeed == PlaybackSpeed{});
        loaded.playbackSpeed.global = std::numeric_limits<double>::quiet_NaN();
        QVERIFY(!saveScene(path(), loaded, error));
        QVERIFY(loadScene(path(), loaded, error));
        QVERIFY(loaded.playbackSpeed == speed);
        loaded.playbackSpeed = {};
        QVERIFY(saveScene(path(), loaded, error));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto plain = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(plain["version"].toInt(), 1);
        QVERIFY(!plain.contains("playback_speed"));
    }

    void playbackSpeedBoundariesAndRetime() {
        PlaybackSpeed speed{2., {{-3, -2, .5}, {-1, -1, 3.}, {2, 4, 2.}}};
        for (const auto &[frame, forward, reverse] : {
                 std::array{-5, -3, -10}, std::array{-3, -1, -4}, std::array{-2, -1, -4},
                 std::array{-1, 0, -2}, std::array{0, 2, -1}, std::array{2, 5, 1},
                 std::array{4, 5, 1}, std::array{5, 10, 4}}) {
            QCOMPARE(speed.nextBoundary(frame, 1, 10), forward);
            QCOMPARE(speed.nextBoundary(frame, -1, -10), reverse);
        }
        QCOMPARE(speed.nextBoundary(-5, 1, -4), -4);
        QCOMPARE(speed.nextBoundary(0, -1, 0), 0);
        const int lo = std::numeric_limits<int>::min(), hi = std::numeric_limits<int>::max();
        const PlaybackSpeed extremes{8., {{lo, hi, 8.}}};
        QCOMPARE(extremes.nextBoundary(0, 1, hi), hi);
        QCOMPARE(extremes.nextBoundary(0, -1, lo), lo);
        QCOMPARE(extremes.effectiveAt(hi), 64.);
        QVERIFY(speed.retime(24000./1001, 60000./1001));
        // [-3, -2] maps from [-7.5, -2.5) to project ticks -7 through -3.
        const PlaybackSpeed converted{2., {{-7, -3, .5}, {-2, -1, 3.}, {5, 12, 2.}}};
        QVERIFY(speed == converted);
        speed = {2., {{1, 1, 3.}, {2, 3, .5}}};
        QVERIFY(speed.retime(48, 24));
        const PlaybackSpeed reduced{2., {{1, 1, .5}}};
        QVERIFY(speed == reduced);
        speed = {2., {{5, 10, 4.}, {1000000000, 1000000000, 2.}}};
        const auto before = speed;
        QVERIFY(!speed.retime(24, 48));
        QVERIFY(speed == before);
    }

    void projectMetadata() {
        const QString note = QStringLiteral("🐈").repeated(Scene::maxNoteLength / 2);
        const QJsonObject meta{{"note", note}, {"external", QJsonArray{1, 2}}};
        QJsonObject doc{{"format", "FrameViewer"}, {"version", 1}, {"clips", QJsonArray{}}, {"metadata", meta}};
        Scene scene;
        QString error;
        QVERIFY2(readSceneDocument(doc, path(), scene, error), qPrintable(error));
        QCOMPARE(scene.metadata, meta);
        QVERIFY2(saveScene(path(), scene, error), qPrintable(error));
        Scene restored;
        QVERIFY2(loadScene(path(), restored, error), qPrintable(error));
        QCOMPARE(restored.metadata, meta);
        for (const QJsonValue &bad : {QJsonValue(note + "a"), QJsonValue(12), QJsonValue(QJsonValue::Null)}) {
            doc["metadata"] = QJsonObject{{"note", bad}};
            QVERIFY(!readSceneDocument(doc, path(), scene, error));
            QCOMPARE(scene.note(), note);
        }
        doc.remove("metadata");
        QVERIFY(readSceneDocument(doc, path(), scene, error));
        QVERIFY(scene.note().isEmpty());
    }

    void legacyAndSettingsOnly() {
        // This project predates annotations.
        QFile file(path());
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(R"({"format":"FrameViewer","version":1,"fps":24,"clips":[]})") > 0);
        file.close();
        Scene scene;
        scene.annotations.settings.ghosting = true;
        QString error;
        QVERIFY2(loadScene(path(), scene, error), qPrintable(error));
        QVERIFY(scene.annotations.settings == PencilSettings{});
        QVERIFY(scene.annotations.frames.isEmpty());

        auto &settings = scene.annotations.settings;
        settings = {QColor(5, 6, 7, 128), 8.25, true, 0, 12, false};
        QVERIFY2(saveScene(path(), scene, error), qPrintable(error));
        Scene restored;
        QVERIFY2(loadScene(path(), restored, error), qPrintable(error));
        QVERIFY(restored.annotations.settings == settings);
        QVERIFY(restored.annotations.frames.isEmpty());
    }

    void markerRoundTrip() {
        Scene scene, restored;
        scene.annotations.referenceSize = QSizeF(640, 480);
        scene.annotations.settings.markerWidth = 31.25;
        PencilStroke pen{QColor(12, 34, 56, 102), 3., {{10, 10}}};
        PencilStroke marker{Qt::red, 17., {{10, 10}, {40, 40}}};
        marker.setMarker();
        scene.annotations.frames[0] = {pen, marker};
        QString error;
        QVERIFY2(saveScene(path(), scene, error), qPrintable(error));
        QFile file(path());
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto doc = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(doc["version"].toInt(), 2);
        auto annotations = doc["annotations"].toObject();
        const auto strokes = annotations["frames"].toArray().first().toObject()["strokes"].toArray();
        QVERIFY(!strokes.first().toObject().contains("marker"));
        auto mark = strokes.last().toObject();
        QVERIFY(mark["marker"].toBool());
        QCOMPARE(mark["color"].toString(), QStringLiteral("#66ff0000"));
        QVERIFY2(readSceneDocument(doc, path(), restored, error), qPrintable(error));
        QVERIFY(restored.annotations.settings == scene.annotations.settings);
        const auto marks = restored.annotations.frames.value(0);
        QVERIFY(!std::get<PencilStroke>(marks[0]).marker);
        QCOMPARE(std::get<PencilStroke>(marks[0]).color, pen.color);
        const auto &loaded = std::get<PencilStroke>(marks[1]);
        QVERIFY(loaded.marker);
        QCOMPARE(loaded.width, marker.width);
        QCOMPARE(loaded.points, marker.points);

        // The explicit tool tag controls the alpha, even for third-party projects.
        auto read = [&] {
            annotations["frames"] = QJsonArray{QJsonObject{{"frame", 0}, {"strokes", QJsonArray{mark}}}};
            doc["annotations"] = annotations;
            return readSceneDocument(doc, path(), restored, error);
        };
        mark["color"] = "#00112233";
        QVERIFY(read());
        QCOMPARE(std::get<PencilStroke>(restored.annotations.frames[0][0]).color, QColor(17, 34, 51, 102));
        mark["marker"] = "true";
        QVERIFY(!read());
        mark["marker"] = false;
        for (const auto bad : {0., 257.}) {
            annotations["marker_width"] = bad;
            QVERIFY(!read());
        }
    }

    void signedFramesAndRetime() {
        Scene scene, restored;
        scene.frame = -1;
        scene.timelineStart = -3;
        auto &marks = scene.annotations;
        marks.referenceSize = QSizeF(854, 480);
        const PencilStroke line{QColor(11, 22, 33, 127), 2.25, {{-7.5, 1.125}, {20, 45.75}}};
        const PencilStroke dot{Qt::cyan, 5, {{17, 29}}};
        marks.frames[-3] = {line};
        marks.frames[-2] = {dot};
        marks.frames[-1] = {dot, line};
        QString error;
        QVERIFY2(saveScene(path(), scene, error), qPrintable(error));
        QVERIFY2(loadScene(path(), restored, error), qPrintable(error));
        const auto &loaded = restored.annotations;
        QCOMPARE(restored.frame, -1);
        QCOMPARE(loaded.referenceSize, marks.referenceSize);
        QCOMPARE(loaded.frames.keys(), marks.frames.keys());
        for (auto it = marks.frames.cbegin(); it != marks.frames.cend(); ++it) {
            const auto &strokes = loaded.frames.constFind(it.key()).value();
            QCOMPARE(strokes.size(), it.value().size());
            for (qsizetype i = 0; i < strokes.size(); ++i) {
                QCOMPARE(std::get<PencilStroke>(strokes[i]).points, std::get<PencilStroke>(it.value()[i]).points);
                QCOMPARE(std::get<PencilStroke>(strokes[i]).color, std::get<PencilStroke>(it.value()[i]).color);
                QCOMPARE(std::get<PencilStroke>(strokes[i]).width, std::get<PencilStroke>(it.value()[i]).width);
            }
        }
        restored.annotations.retime(24, 6);
        QCOMPARE(loaded.frames.keys(), QList<int>({-1, 0}));
        QCOMPARE(loaded.frames[-1].size(), 2);
        QCOMPARE(std::get<PencilStroke>(loaded.frames[-1][0]).color, line.color);
        QCOMPARE(std::get<PencilStroke>(loaded.frames[-1][1]).color, dot.color);
        QCOMPARE(loaded.frames[0].size(), 2);
    }

    void textAndMixedPaintOrder() {
        Scene source, loaded;
        const PencilText note{QColor(12, 40, 230, 190), 20.5, {-1.25, 12.75}, QStringLiteral("抬手\n<hold> & ↗"), -26.75};
        const PencilStroke stroke{Qt::red, 2.5, {{1, 2}, {3, 4}}};
        source.annotations.referenceSize = QSizeF(640, 480);
        source.annotations.frames[-2] = {note, stroke, note};
        source.annotations.frames[-1] = {stroke};
        source.annotations.settings.fontSize = 22.5;
        QString error;
        QVERIFY2(saveScene(path(), source, error), qPrintable(error));
        QFile file(path());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto json = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(json["version"].toInt(), 3);
        QCOMPARE(json["annotations"].toObject()["frames"].toArray().first().toObject()["texts"].toArray().first().toObject()["text"], note.text);
        QVERIFY2(loadScene(path(), loaded, error), qPrintable(error));
        QCOMPARE(loaded.annotations.settings.fontSize, 22.5);
        loaded.annotations.retime(60, 10);
        const auto marks = loaded.annotations.frames.value(0);
        QCOMPARE(marks.size(), 4);
        QVERIFY(std::holds_alternative<PencilStroke>(marks[1]) && std::holds_alternative<PencilStroke>(marks[3]));
        for (auto i : {0, 2}) {
            const auto &restored = std::get<PencilText>(marks[i]);
            QCOMPARE(restored.color, note.color);
            QCOMPARE(restored.fontSize, note.fontSize);
            QCOMPARE(restored.position, note.position);
            QCOMPARE(restored.text, note.text);
            QCOMPARE(restored.rotation, note.rotation);
        }
    }

    void rejectDamagedOrFutureProject() {
        // Fail partway through reading a path. Opening another file must preserve the active project on error.
        Scene active;
        active.frame = 11;
        active.annotations.frames[11] = {PencilStroke{Qt::red, 4, {{3, 5}}}};
        for (int version : {2, 5}) {
            const QJsonArray points = version == 2 ? QJsonArray{20, 40, 60} : QJsonArray{20, 40};
            const QJsonObject stroke{{"color", "#ff112233"}, {"width", 3}, {"points", points}};
            const QJsonObject frame{{"frame", -1}, {"strokes", QJsonArray{stroke}}};
            const QJsonObject marks{{"color", "#ff112233"}, {"width", 3}, {"ghosting", false}, {"before", 1},
                                    {"after", 2}, {"fade", true}, {"referenceSize", QJsonArray{640, 480}},
                                    {"frames", QJsonArray{frame}}};
            const QJsonObject project{{"format", "FrameViewer"}, {"version", version},
                                      {"clips", QJsonArray{}}, {"annotations", marks}};
            QFile file(path());
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(QJsonDocument(project).toJson()) > 0);
            file.close();
            QString error;
            QVERIFY(!loadScene(path(), active, error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(active.frame, 11);
            QCOMPARE(active.annotations.frames.keys(), QList<int>{11});
            QCOMPARE(std::get<PencilStroke>(active.annotations.frames[11][0]).color, QColor(Qt::red));
        }
    }
};

QTEST_APPLESS_MAIN(PencilSceneTest)
#include "pencil_scene_test.moc"
