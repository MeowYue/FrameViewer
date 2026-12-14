#include "app/UpdateArchive.h"

#include <QtCore/private/qzipwriter_p.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtEndian>

#include <stdexcept>

namespace {
void check(bool ok, const QString &message) {
    if (!ok) throw std::runtime_error(message.toStdString());
}

void checkArchives(const QStringList &args) {
    QTemporaryDir work;
    check(work.isValid(), "Cannot create test folder");
    const auto archive = work.filePath("release.zip");
    int serial = 0;
    const auto fresh = [&] { return work.filePath(QString("更新 test %1").arg(++serial)); };
    QString error;
    auto reject = [&](const QString &dir) {
        check(!fv::stageUpdateArchive(archive, dir, "1.2.3", error) && !error.isEmpty(), "Accepted invalid ZIP");
    };
#ifdef Q_OS_MACOS
    const QString root = "FrameViewer.app/Contents/Resources/";
#else
    const QString root = "diagnostics/";
#endif
    const auto member = root + "测试.txt";
    const QByteArray content(1024, 'x');
    auto write = [&](const QString &name) {
        QZipWriter writer(archive);
        writer.addFile(name, content);
        writer.close();
        check(writer.status() == QZipWriter::NoError, "Cannot create test zip");
    };
    write(member);
    const auto good = fresh();
    reject(good); // Missing the actual player, but a valid UTF-8 member should be intact.
    QFile extracted(good + "/" + member);
    check(extracted.open(QIODevice::ReadOnly) && extracted.readAll() == content, "UTF-8 file did not round-trip");
    reject(good); // Never reuse a preexisting output folder.
    for (const QString &path : QStringList{"../escape", root + "../escape", root + "C:foreign",
                                           root + "NUL.txt", root + "a//b", root + "b. "}) {
        write(path);
        const auto dir = fresh();
        reject(dir);
        check(!QFileInfo::exists(work.filePath("escape")) && QDir(dir).isEmpty(),
              "Unsafe member was written: " + path);
    }
    {
        QZipWriter writer(archive);
        writer.addFile(member, content);
        writer.addFile(member, QByteArray("second"));
    }
    const auto duplicate = fresh();
    reject(duplicate);
    QFile first(duplicate + "/" + member);
    check(first.open(QIODevice::ReadOnly) && first.readAll() == content, "Overwrote duplicate member");
    {
        QZipWriter writer(archive);
        writer.addSymLink("FrameViewer.app/Contents/Frameworks/bad", "../../../../escape");
    }
    const auto dir = fresh();
    reject(dir);
    check(!QFileInfo(dir + "/FrameViewer.app/Contents/Frameworks/bad").isSymLink(), "Extracted external symlink");

    // Corrupt CRC, then metadata that claims a smaller or excessively large output.
    for (quint32 size : {0u, 10u, 0xffffffffu}) {
        write(member);
        QFile file(archive);
        check(file.open(QIODevice::ReadWrite), "Open test zip");
        auto bytes = file.readAll();
        const auto index = bytes.lastIndexOf("PK\x01\x02");
        check(index >= 0, "Missing ZIP index");
        if (!size) bytes[index + 16] ^= 1;
        else qToLittleEndian<quint32>(size, bytes.data() + index + 24);
        check(file.seek(0) && file.write(bytes) == bytes.size(), "Cannot edit test zip");
        file.close();
        const auto out = fresh();
        reject(out);
        check(!QFileInfo::exists(out + "/" + member), "Published a corrupt entry");
    }

    if (args.size() == 3) {
        const auto payload = fresh();
        check(fv::stageUpdateArchive(args[1], payload, args[2], error), error);
        check(!fv::stageUpdateArchive(args[1], fresh(), args[2] + ".1", error), "Ignored version mismatch");
    }
}
} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (argc != 1 && argc != 3) return 2;
    try {
        checkArchives(app.arguments());
    } catch (const std::exception &error) {
        qCritical("%s", error.what());
        return 1;
    }
    return 0;
}
