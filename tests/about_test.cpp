#include "app/ReviewWindow.h"
#include "app/ReviewExchange.h"
#include "app/ReviewInbox.h"
#include <QCheckBox>
#include "app/Theme.h"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDataStream>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <cstdio>

using namespace fv;

static bool createAudioClip(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.writeRawData("RIFF", 4);
    const QByteArray pcm(16384, 0);
    stream << quint32(36 + pcm.size());
    stream.writeRawData("WAVEfmt ", 8);
    stream << quint32(16) << quint16(1) << quint16(2) << quint32(48000)
           << quint32(192000) << quint16(4) << quint16(16);
    stream.writeRawData("data", 4);
    stream << quint32(pcm.size());
    stream.writeRawData(pcm.constData(), int(pcm.size()));
    return stream.status() == QDataStream::Ok;
}

int main(int argc, char **argv) {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    applyTheme(app);
    if (app.arguments().size() != 2) return 1;
    QTemporaryDir settingsDir;
    app.setOrganizationName("FrameViewerTests");
    app.setApplicationName("AboutTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    qputenv("FRAMEVIEWER_PROFILE_DIR", QFile::encodeName(settingsDir.path()));
    qunsetenv("FRAMEVIEWER_EXCHANGE_URL");
    qunsetenv("FRAMEVIEWER_EXCHANGE_TOKEN");
    ReviewInbox inbox(nullptr, settingsDir.filePath("inbox"));
    ReviewExchange exchange(inbox);
    ReviewWindow window;
    window.show();
    auto *action = window.findChild<QAction *>("aboutFrameViewer");
    if (!action || action->menuRole() != QAction::AboutRole) return 1;
    action->trigger();
    auto *dialog = window.findChild<QDialog *>("aboutDialog");
    if (!dialog || !dialog->isVisible()) return 1;
    auto *address = dialog->findChild<QLineEdit *>("exchangeAddress");
    auto *name = dialog->findChild<QLineEdit *>("exchangeDisplayName");
    if (!name || name->text().isEmpty() || name->text() != exchange.displayName()) return 1;
    name->setText("审阅工作站");
    auto *token = dialog->findChild<QLineEdit *>("exchangeToken");
    auto *enabled = dialog->findChild<QCheckBox *>("exchangeEnabled");
    auto *apply = dialog->findChild<QPushButton *>("applyExchange");
    if (!address || !token || !enabled || !apply || token->echoMode() != QLineEdit::Password || enabled->isChecked())
        return 1;
    address->setText("127.0.0.1");
    token->setText("synthetic-test-credential");
    enabled->setChecked(true);
    apply->click();
    if (!exchange.enabled() || exchange.displayName() != "审阅工作站" || exchange.origin().toString() != "http://127.0.0.1:45782") return 1;
    enabled->setChecked(false);
    apply->click();
    QFile config(settingsDir.filePath("review-exchange.json"));
    if (exchange.enabled() || !config.open(QIODevice::ReadOnly) ||
        QJsonDocument::fromJson(config.readAll()).object()["enabled"].toBool(true)) return 1;
#ifndef Q_OS_WIN
    if (config.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)) return 1;
#endif
    auto *adapters = dialog->findChild<QLabel *>("aboutAdapters");
    auto *renderer = dialog->findChild<QLabel *>("aboutCanvas");
    auto *driver = dialog->findChild<QLabel *>("aboutDriver");
    auto *decoder = dialog->findChild<QLabel *>("aboutDecoder");
    auto *report = dialog->findChild<QPlainTextEdit *>("aboutReport");
    auto *copy = dialog->findChild<QPushButton *>("copyAbout");
    auto *save = dialog->findChild<QPushButton *>("exportAbout");
    auto *tabs = dialog->findChild<QTabWidget *>();
    auto *canvas = window.findChild<VideoCanvas *>("videoCanvas");
    if (!canvas || !adapters || adapters->text().isEmpty() || !renderer || !driver ||
        !decoder || !decoder->text().contains("CPU") || !copy || !save || !tabs || !report ||
        !report->toPlainText().contains("素材数量  0")) return 1;
    action->trigger();
    if (window.findChildren<QDialog *>("aboutDialog").size() != 1) return 1;
    window.openPaths({app.arguments().at(1)});
    if (!QTest::qWaitFor([&] { return window.source(0)->info().ready && window.presentedFrame() == 0 &&
                                      canvas->graphicsInfo().backend != GraphicsBackend::Pending; }, 20000))
        return 1;
    const auto info = canvas->graphicsInfo();
    if (info.backend == GraphicsBackend::OpenGL) {
        if (info.renderer.isEmpty() || !renderer->text().contains(info.renderer) || !driver->isVisible()) return 1;
    } else if (!renderer->text().contains("软件渲染") || driver->isVisible()) {
        return 1;
    }
    const QString audio = settingsDir.filePath("双声道.wav");
    if (!createAudioClip(audio)) return 1;
    window.addMedia({audio, settingsDir.filePath("missing-video.mkv")});
    tabs->setCurrentWidget(report);
    if (!QTest::qWaitFor([&] {
        const QString text = report->toPlainText();
        return text.contains("960 × 540 px") && text.contains("24/1（24 fps）") &&
               text.contains("文件总码率") && text.contains("bit/s）") && text.contains("FFmpeg") &&
               text.contains("容器格式  ISO 基础媒体（MP4 家族）") && text.contains("0（无音轨）") &&
               text.contains("素材 B · 双声道.wav") && text.contains("音频流 #0") && text.contains("音轨数量  1") &&
               text.contains("采样率  48000 Hz") && text.contains("读取状态  读取失败") &&
               text.contains("素材 C · missing-video.mkv") && text.contains("读取状态  文件缺失");
    }, 15000)) {
        qWarning().noquote() << report->toPlainText();
        return 1;
    }
    copy->click();
    const QString shown = report->toPlainText();
    if (QApplication::clipboard()->text() != shown) {
        qWarning() << "Copied report differs from displayed report. Copied/displayed characters:"
                   << QApplication::clipboard()->text().size() << shown.size();
        return 1;
    }
    if (shown.contains(token->text()) || shown.contains(settingsDir.path()) || !shown.contains("系统显示适配器") || !shown.contains("工程帧率")) {
        qWarning().noquote() << "Report path privacy or hardware/project section check failed:" << shown;
        return 1;
    }
    save->click();
    auto *picker = dialog->findChild<QFileDialog *>("diagnosticsExportDialog");
    if (!picker || !picker->isVisible()) {
        qWarning() << "Export did not open a visible QFileDialog";
        return 1;
    }
    // A visible QFileDialog deliberately ignores selectFile() while its filename
    // editor has focus. Enter a filename just as a user would in the save sheet.
    const QString path = settingsDir.filePath("导出的诊断.txt");
    picker->setDirectory(settingsDir.path());
    auto *filename = picker->findChild<QLineEdit *>("fileNameEdit");
    if (!filename) {
        qWarning() << "No filename editor in the non-native export dialog for" << path;
        return 1;
    }
    filename->setText(QFileInfo(path).fileName());
    const QStringList selected = picker->selectedFiles();
    QSignalSpy chosen(picker, &QFileDialog::fileSelected);
    static_cast<QDialog *>(picker)->accept();
    QFile saved(path);
    if (!QTest::qWaitFor([&] { return saved.exists(); }) || !saved.open(QIODevice::ReadOnly)) {
        qWarning() << "Export file unavailable" << path << "selected" << selected
                   << "fileSelected" << chosen << "file status" << saved.errorString();
        return 1;
    }
    const auto bytes = saved.readAll();
    if (bytes != shown.toUtf8()) {
        qWarning() << "UTF-8 export differs at" << path << "bytes exported/expected:" << bytes.size() << shown.toUtf8().size();
        return 1;
    }
    std::printf("Adapters: %s\nCanvas: %s\n", qUtf8Printable(adapters->text()), qUtf8Printable(renderer->text()));
    dialog->close();
    return 0;
}
