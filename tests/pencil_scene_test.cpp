#include "app/Scene.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

using namespace fv;

class PencilSceneTest : public QObject {
    Q_OBJECT
    QTemporaryDir directory;
    QString path() const { return directory.filePath("review.frameview"); }

private slots:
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
        const PencilText note{QColor(12, 40, 230, 190), 20.5, {-1.25, 12.75}, QStringLiteral("抬手\n<hold> & ↗")};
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
        }
    }

    void rejectDamagedOrFutureProject() {
        // Fail partway through reading a path. Opening another file must preserve the active project on error.
        Scene active;
        active.frame = 11;
        active.annotations.frames[11] = {PencilStroke{Qt::red, 4, {{3, 5}}}};
        for (int version : {2, 4}) {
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
