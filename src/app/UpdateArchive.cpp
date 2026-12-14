#include "UpdateArchive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QtEndian>
#include <zlib.h>
#include <utility>

#ifdef Q_OS_MACOS
#include <unistd.h>
#endif

namespace fv {
namespace {
constexpr qint64 MiB = 1024 * 1024;

bool fail(QString &error, const QString &text) {
    error = text;
    return false;
}

quint16 word(QByteArrayView data, int offset) {
    return qFromLittleEndian<quint16>(data.data() + offset);
}
quint32 dword(QByteArrayView data, int offset) {
    return qFromLittleEndian<quint32>(data.data() + offset);
}

bool safePath(const QString &name) {
    // Validate the original path before any platform cleanup or normalization.
    static const QRegularExpression invalid(R"([\\:*?"<>|\x00-\x1f]|^(?:con|prn|aux|nul|com[0-9¹²³]|lpt[0-9¹²³]|conin\$|conout\$)(?:\.|$))",
                                            QRegularExpression::CaseInsensitiveOption);
    for (const auto part : QStringView(name).split(u'/'))
        if (part.isEmpty() || part.startsWith(u'.') || part.endsWith(u'.') || part.endsWith(u' ') ||
            part.size() > 255 || invalid.matchView(part).hasMatch())
            return false;
    return true;
}

// The two release jobs emit single-disk ZIP32 archives with stored or raw
// deflate entries. Bound actual inflation, not just the advertised file size.
bool readMember(QFile &zip, QByteArrayView header, const QByteArray &name, qint64 limit, QByteArray &data) {
    const auto flags = word(header, 8), method = word(header, 10);
    const auto packed = dword(header, 20), size = dword(header, 24);
    if ((flags & ~0x080e) || (method != 0 && method != 8) || packed > 128 * MiB ||
        !zip.seek(dword(header, 42))) return false;
    const auto local = zip.read(30);
    if (local.size() != 30 || dword(local, 0) != 0x04034b50 || word(local, 6) != flags ||
        word(local, 8) != method || word(local, 26) != name.size() || zip.read(name.size()) != name ||
        !zip.seek(zip.pos() + word(local, 28)) || zip.pos() + packed > limit) return false;
    if (method == 0) {
        if (packed != size) return false;
        data = zip.read(packed);
        if (data.size() != size) return false;
    } else {
        auto compressed = zip.read(packed);
        if (compressed.size() != packed) return false;
        data.resize(size + 1); // One extra byte to detect an oversized stream.
        z_stream stream{};
        stream.next_in = reinterpret_cast<Bytef *>(compressed.data());
        stream.avail_in = packed;
        stream.next_out = reinterpret_cast<Bytef *>(data.data());
        stream.avail_out = size + 1;
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return false;
        const bool ok = inflate(&stream, Z_FINISH) == Z_STREAM_END &&
                        stream.total_out == size && stream.total_in == packed;
        inflateEnd(&stream);
        if (!ok) return false;
        data.resize(size);
    }
    return crc32(0, reinterpret_cast<const Bytef *>(data.constData()), size) == dword(header, 16);
}

#ifdef Q_OS_MACOS
bool armExecutable(const QString &path) {
    QFile file(path);
    if (!QFileInfo(path).isExecutable() || !file.open(QIODevice::ReadOnly)) return false;
    const auto h = file.read(32);
    return h.size() == 32 && dword(h, 0) == 0xfeedfacf && dword(h, 4) == 0x0100000c && dword(h, 12) == 2;
}

bool runTool(const QString &tool, const QStringList &args, const QString &expected = {}) {
    QProcess check;
    check.start(tool, args);
    return check.waitForFinished(30000) && check.exitStatus() == QProcess::NormalExit && check.exitCode() == 0 &&
           (expected.isEmpty() || QString::fromUtf8(check.readAllStandardOutput()).trimmed() == expected);
}

bool validateApp(const QDir &payload, const QString &version, QString &error) {
    const auto app = payload.filePath("FrameViewer.app");
    const auto plist = app + "/Contents/Info.plist";
    auto property = [&](const QString &key, const QString &value) {
        return runTool("/usr/bin/plutil", {"-extract", key, "raw", "-o", "-", plist}, value);
    };
    if (!armExecutable(app + "/Contents/MacOS/FrameViewer") ||
        !armExecutable(app + "/Contents/Helpers/FrameViewerUpdater") ||
        !property("CFBundleExecutable", "FrameViewer") || !property("CFBundleIdentifier", "local.frameviewer.player") ||
        !property("CFBundleShortVersionString", version) || !property("CFBundleVersion", version))
        return fail(error, "更新包的应用标识、版本或 Apple Silicon 程序不匹配。");
    return runTool("/usr/bin/codesign", {"--verify", "--deep", "--strict", app}) ||
           fail(error, "更新包的 macOS 代码签名校验失败。");
}
#elif defined(Q_OS_WIN)
bool x64Executable(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto header = file.read(64);
    if (header.size() != 64 || !header.startsWith("MZ") || !file.seek(dword(header, 60))) return false;
    const auto pe = file.read(26);
    return pe.size() == 26 && dword(pe, 0) == 0x4550 && word(pe, 4) == 0x8664 &&
           !(word(pe, 22) & 0x2000) && word(pe, 24) == 0x020b;
}

bool validateApp(const QDir &payload, const QString &version, QSet<QString> files, QString &error) {
    QFile tag(payload.filePath("FrameViewer-version.txt"));
    if (!x64Executable(payload.filePath("FrameViewer.exe")) ||
        !x64Executable(payload.filePath("FrameViewerUpdater.exe")) ||
        !tag.open(QIODevice::ReadOnly) || tag.size() > 128 || tag.readAll().trimmed() != version.toUtf8())
        return fail(error, "更新包的版本或 Windows x64 程序不匹配。");
    QFile manifest(payload.filePath("FrameViewer-files.txt"));
    if (!manifest.open(QIODevice::ReadOnly) || manifest.size() > MiB)
        return fail(error, "无法读取更新包的文件清单。");
    while (!manifest.atEnd()) {
        auto line = manifest.readLine();
        if (line.endsWith('\n')) line.chop(line.endsWith("\r\n") ? 2 : 1);
        if (!line.isValidUtf8() || line.startsWith("\xef\xbb\xbf") || !files.remove(QString::fromUtf8(line)))
            return fail(error, "更新包的文件清单有误。");
    }
    return files.isEmpty() || fail(error, "更新包中存在清单之外的文件。");
}
#endif
} // namespace

bool stageUpdateArchive(const QString &zipPath, const QString &payloadDir, const QString &version, QString &error) {
    error.clear();
    QFile zip(zipPath);
    const QString invalid = "更新 ZIP 文件损坏或格式不受支持。";
    if (version.isEmpty() || !zip.open(QIODevice::ReadOnly) || zip.size() < 22 || zip.size() > 512 * MiB ||
        !zip.seek(zip.size() - 22)) return fail(error, invalid);
    const auto end = zip.read(22);
    if (end.size() != 22 || dword(end, 0) != 0x06054b50 || dword(end, 4) || word(end, 20))
        return fail(error, invalid);
    const auto count = word(end, 10);
    const qint64 indexSize = dword(end, 12), indexStart = dword(end, 16);
    if (!count || count > 4096 || word(end, 8) != count || indexSize > 4 * MiB ||
        indexStart + indexSize != zip.size() - 22 || !zip.seek(indexStart)) return fail(error, invalid);
    const auto directory = zip.read(indexSize);
    if (directory.size() != indexSize) return fail(error, invalid);
    if (!QDir().mkdir(payloadDir)) return fail(error, "无法创建更新暂存目录。");

    const QDir payload(payloadDir);
    QByteArrayView index(directory);
    QSet<QString> names;
    qint64 total = 0;
#ifdef Q_OS_MACOS
    QList<std::pair<QString, QString>> links;
#elif defined(Q_OS_WIN)
    QSet<QString> files;
#endif
    for (int i = 0; i < count; ++i) {
        if (QThread::currentThread()->isInterruptionRequested()) return fail(error, "更新已取消。");
        if (index.size() < 46 || dword(index, 0) != 0x02014b50 || word(index, 34)) return fail(error, invalid);
        const auto length = word(index, 28);
        const int entrySize = 46 + length + word(index, 30) + word(index, 32);
        if (length > 1024 || entrySize > index.size()) return fail(error, invalid);
        const auto raw = index.sliced(46, length).toByteArray();
        if (!raw.isValidUtf8() || raw.startsWith("\xef\xbb\xbf")) return fail(error, invalid);
        QString name = QString::fromUtf8(raw);
        const bool folder = name.endsWith('/');
        if (folder) name.chop(1);
        const auto identity = name.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (!safePath(name) || names.contains(identity)) return fail(error, "更新包中含有不安全或重复的路径。");
        names.insert(identity);
        const auto mode = word(index, 40);
        const int kind = mode & 0170000;
        const bool link = kind == 0120000;
        const auto size = dword(index, 24);
        total += size;
        if ((kind && kind != (folder ? 0040000 : link ? 0120000 : 0100000)) || (folder && size) ||
            size > 128 * MiB || total > 512 * MiB || (link && size > 1024)) return fail(error, invalid);
#ifdef Q_OS_MACOS
        if (!name.startsWith("FrameViewer.app/") && !(folder && name == "FrameViewer.app")) return fail(error, invalid);
#else
        if (link || (word(index, 38) & 0x400)) return fail(error, "更新包中含有不支持的链接。");
#endif
        QByteArray data;
        if (!readMember(zip, index, raw, indexStart, data)) return fail(error, "更新包内文件校验失败。");
        index = index.sliced(entrySize);
        const QString path = payload.filePath(name);
        if (!payload.mkpath(folder ? name : QFileInfo(path).absolutePath())) return fail(error, "无法创建更新目录。");
        if (folder) continue;
#ifdef Q_OS_MACOS
        if (link) {
            const auto target = QString::fromUtf8(data);
            if (!name.startsWith("FrameViewer.app/Contents/Frameworks/") || !data.isValidUtf8() || !safePath(target))
                return fail(error, "更新包中的框架链接无效。");
            links.append({path, target});
            continue;
        }
#elif defined(Q_OS_WIN)
        files.insert(name);
#endif
        QFile output(path);
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
            output.write(data) != data.size() || !output.flush()) return fail(error, output.errorString());
#ifdef Q_OS_MACOS
        if ((mode & 0111) && !output.setPermissions(output.permissions() | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther))
            return fail(error, "无法设置更新程序的运行权限。");
#endif
    }
    if (!index.isEmpty()) return fail(error, invalid);
#ifdef Q_OS_MACOS
    // Write links last. No archive member can ever be written through a link.
    for (const auto &[path, target] : std::as_const(links))
        if (::symlink(QFile::encodeName(target).constData(), QFile::encodeName(path).constData()) != 0)
            return fail(error, "无法创建更新包中的框架链接。");
    const auto root = payload.canonicalPath() + '/';
    for (const auto &link : std::as_const(links))
        if (!QFileInfo(link.first).canonicalFilePath().startsWith(root))
            return fail(error, "更新包中的框架链接无法解析。");
    return validateApp(payload, version, error);
#elif defined(Q_OS_WIN)
    return validateApp(payload, version, std::move(files), error);
#else
    return fail(error, "当前平台不支持自动更新。");
#endif
}
} // namespace fv
