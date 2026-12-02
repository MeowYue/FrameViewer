#include "ReviewPackage.h"
#include "Scene.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <zlib.h>

namespace fv {
namespace {
const QByteArray magic("FVPK\r\n\x1a\n", 8);
constexpr quint32 archiveVersion = 1;
constexpr quint32 blockSize = 1024 * 1024;
constexpr quint32 rawFlag = 0x80000000;
constexpr quint32 maxManifest = 32 * 1024 * 1024;
constexpr int maxAssets = 4096;

bool fail(QString &error, const QString &message) {
    error = message;
    return false;
}
bool putWord(QIODevice &out, quint32 value) {
    const quint32 little = qToLittleEndian(value);
    return out.write(reinterpret_cast<const char *>(&little), sizeof(little)) == sizeof(little);
}
bool getWord(QIODevice &in, quint32 &value) {
    quint32 little;
    if (in.read(reinterpret_cast<char *>(&little), sizeof(little)) != sizeof(little)) return false;
    value = qFromLittleEndian(little);
    return true;
}
QString memberPath(int ordinal, const QString &name) {
    return "media/" + QString::number(ordinal) + "/" + name;
}
bool putAsset(QFile &source, qint64 count, QIODevice &out, QString &error) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray compressed(qsizetype(compressBound(blockSize)), Qt::Uninitialized);
    while (count > 0) {
        if (QThread::currentThread()->isInterruptionRequested()) return fail(error, "审阅打包已取消。");
        const auto wanted = qMin<qint64>(count, blockSize);
        const auto data = source.read(wanted);
        if (data.size() != wanted) return fail(error, "读取素材时文件发生变化：" + source.fileName());
        hash.addData(data);
        uLongf bytes = static_cast<uLongf>(compressed.size());
        if (compress2(reinterpret_cast<Bytef *>(compressed.data()), &bytes,
                      reinterpret_cast<const Bytef *>(data.constData()), uLong(data.size()), Z_BEST_SPEED) != Z_OK)
            return fail(error, "无法压缩素材。");
        const bool raw = bytes >= uLong(data.size());
        const quint32 length = raw ? quint32(data.size()) : quint32(bytes);
        if (!putWord(out, length | (raw ? rawFlag : 0)) ||
            out.write(raw ? data.constData() : compressed.constData(), length) != length)
            return fail(error, out.errorString());
        count -= wanted;
    }
    if (!source.atEnd()) return fail(error, "素材大小已改变：" + source.fileName());
    return out.write(hash.result()) == 32 || fail(error, out.errorString());
}

bool invalidData(QFile &input, bool *invalidPackage, QString &error, const QString &message) {
    if (input.error() != QFileDevice::NoError) return fail(error, input.errorString());
    if (invalidPackage) *invalidPackage = true;
    return fail(error, message);
}

bool getAsset(QFile &in, const QString &path, qint64 count, QCryptographicHash &identity,
              QString &error, bool *invalidPackage) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return fail(error, "无法创建审阅素材目录。");
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail(error, out.errorString());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray decoded(blockSize, Qt::Uninitialized);
    while (count > 0) {
        const quint32 wanted = quint32(qMin<qint64>(count, blockSize));
        quint32 word;
        if (!getWord(in, word)) return invalidData(in, invalidPackage, error, "审阅包数据不完整。");
        const bool raw = (word & rawFlag) != 0;
        const quint32 length = word & ~rawFlag;
        if (raw ? length != wanted : length == 0 || length >= wanted)
            return invalidData(in, invalidPackage, error, "审阅包中的数据块长度无效。");
        const auto block = in.read(length);
        if (block.size() != length) return invalidData(in, invalidPackage, error, "审阅包数据不完整。");
        const char *bytes = block.constData();
        if (!raw) {
            uLongf output = wanted;
            uLong input = length;
            if (uncompress2(reinterpret_cast<Bytef *>(decoded.data()), &output,
                            reinterpret_cast<const Bytef *>(block.constData()), &input) != Z_OK ||
                output != wanted || input != length)
                return invalidData(in, invalidPackage, error, "审阅包中的压缩数据无效。");
            bytes = decoded.constData();
        }
        hash.addData(QByteArrayView(bytes, wanted));
        if (out.write(bytes, wanted) != wanted) return fail(error, out.errorString());
        count -= wanted;
    }
    if (!out.flush()) return fail(error, out.errorString());
    const auto checksum = hash.result();
    if (in.read(32) != checksum) return invalidData(in, invalidPackage, error, "素材校验失败：" + QFileInfo(path).fileName());
    identity.addData(checksum);
    return true;
}
}

bool isReviewPackage(const QString &path) {
    return path.endsWith(".frameviewpkg", Qt::CaseInsensitive);
}
bool isProjectFile(const QString &path) {
    return path.endsWith(".frameview", Qt::CaseInsensitive) || isReviewPackage(path);
}

QString reviewFileName(const QString &displayName) {
    // One portable path component, including on NTFS. Each asset gets a numbered folder.
    QString name = displayName.left(256).normalized(QString::NormalizationForm_C).trimmed();
    static const QRegularExpression forbidden(R"([\x00-\x1f\x7f<>:"/\\|?*])");
    static const QRegularExpression devices(R"(^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[1-9¹²³]|LPT[1-9¹²³])(?:[ .]|$))",
                                             QRegularExpression::CaseInsensitiveOption);
    name.replace(forbidden, "_");
    if (devices.match(name).hasMatch()) name.prepend('_');
    while (name.toUtf8().size() > 160) name.chop(name.back().isLowSurrogate() ? 2 : 1);
    while (name.endsWith('.') || name.endsWith(' ')) name.chop(1);
    if (name.isEmpty()) name = "review";
    return name;
}

bool saveReviewPackage(const QString &path, const Scene &scene, QString &error) {
    if (scene.clips.size() > maxAssets) return fail(error, "审阅包的素材数量超出支持范围。");
    QTemporaryDir temp;
    if (!temp.isValid()) return fail(error, temp.errorString());
    Scene portable = scene;
    QHash<QString, QString> mapped;
    QStringList sources;
    QJsonArray assets;
    qint64 total = 0;
    for (auto &clip : portable.clips) {
        const QFileInfo info(clip.path);
        const QString key = info.canonicalFilePath();
        if (!info.isFile() || !info.isReadable() || key.isEmpty())
            return fail(error, "审阅包缺少可读取的原始素材：" + clip.path);
        if (QFileInfo(path) == info) return fail(error, "审阅包不能覆盖原始素材。");
        if (!mapped.contains(key)) {
            if (assets.size() >= maxAssets || info.size() < 0 || info.size() > maxReviewPackageBytes - total)
                return fail(error, "审阅包的素材数量或大小超出支持范围。");
            const QString name = reviewFileName(info.fileName());
            mapped.insert(key, memberPath(assets.size(), name));
            sources << key;
            assets.append(QJsonObject{{"name", name}, {"bytes", info.size()}});
            total += info.size();
        }
        clip.path = temp.filePath(mapped.value(key));
    }
    const auto projectPath = temp.filePath("scene.frameview");
    if (!saveScene(projectPath, portable, error)) return false;
    QFile project(projectPath);
    if (!project.open(QIODevice::ReadOnly)) return fail(error, project.errorString());
    if (project.size() > maxManifest) return fail(error, "工程数据过大。");
    const auto document = QJsonDocument::fromJson(project.readAll()).object();
    const auto manifest = QJsonDocument(QJsonObject{{"scene", document}, {"assets", assets}}).toJson(QJsonDocument::Compact);
    if (manifest.size() > maxManifest) return fail(error, "审阅包清单过大。");
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) return fail(error, output.errorString());
    if (output.write(magic) != magic.size() || !putWord(output, archiveVersion) || !putWord(output, quint32(manifest.size())) ||
        output.write(manifest) != manifest.size() || output.write(QCryptographicHash::hash(manifest, QCryptographicHash::Sha256)) != 32)
        return fail(error, output.errorString());
    for (int i = 0; i < sources.size(); ++i) {
        QFile source(sources[i]);
        if (!source.open(QIODevice::ReadOnly)) return fail(error, source.fileName() + " — " + source.errorString());
        const auto modified = source.fileTime(QFileDevice::FileModificationTime);
        if (!putAsset(source, assets[i].toObject()["bytes"].toInteger(), output, error)) return false;
        if (source.fileTime(QFileDevice::FileModificationTime) != modified)
            return fail(error, "素材在打包过程中已改变：" + source.fileName());
    }
    return output.commit() || fail(error, output.errorString());
}

bool extractReviewPackage(const QString &path, const QString &projectPath, QByteArray &digest, QString &error,
                          bool *invalidPackage) {
    if (invalidPackage) *invalidPackage = false;
    QFile archive(path);
    if (!archive.open(QIODevice::ReadOnly)) return fail(error, archive.errorString());
    quint32 version, length;
    if (archive.read(magic.size()) != magic || !getWord(archive, version) || version != archiveVersion ||
        !getWord(archive, length) || length == 0 || length > maxManifest)
        return invalidData(archive, invalidPackage, error, "无法识别审阅包格式或版本。");
    const auto manifest = archive.read(length);
    if (manifest.size() != length || archive.read(32) != QCryptographicHash::hash(manifest, QCryptographicHash::Sha256))
        return invalidData(archive, invalidPackage, error, "审阅包清单校验失败。");
    const auto root = QJsonDocument::fromJson(manifest).object();
    if (!root["assets"].isArray() || !root["scene"].isObject()) return invalidData(archive, invalidPackage, error, "审阅包清单无效。");
    const auto assets = root["assets"].toArray();
    if (assets.size() > maxAssets) return invalidData(archive, invalidPackage, error, "审阅包包含过多素材。");
    QStringList paths;
    QSet<QString> allowed;
    qint64 total = 0;
    const QDir directory = QFileInfo(projectPath).absoluteDir();
    for (const auto &value : assets) {
        const auto asset = value.toObject();
        const auto name = asset["name"].toString();
        const auto bytes = asset["bytes"].toInteger(-1);
        if (name.isEmpty() || name != reviewFileName(name) || bytes < 0 || bytes > maxReviewPackageBytes - total)
            return invalidData(archive, invalidPackage, error, "审阅包中的素材信息无效。");
        total += bytes;
        const auto member = memberPath(paths.size(), name);
        paths << directory.filePath(member);
        allowed.insert(member);
    }
    QSet<QString> referenced;
    const auto scene = root["scene"].toObject();
    const auto clips = scene["clips"].toArray();
    if (clips.size() > maxAssets) return invalidData(archive, invalidPackage, error, "审阅包包含过多素材。");
    for (const auto &clip : clips) {
        const auto member = clip.toObject()["path"].toString();
        if (!allowed.contains(member)) return invalidData(archive, invalidPackage, error, "工程引用了包外素材。");
        referenced.insert(member);
    }
    if (referenced != allowed) return invalidData(archive, invalidPackage, error, "审阅包中存在未使用的素材。");
    const QStorageInfo storage(directory);
    if (storage.isValid() && storage.bytesAvailable() >= 0 && total > storage.bytesAvailable())
        return fail(error, "磁盘空间不足，无法展开审阅素材。");
    Scene validated;
    if (!readSceneDocument(scene, projectPath, validated, error)) {
        if (invalidPackage) *invalidPackage = true;
        return false;
    }
    QFile project(projectPath);
    const auto json = QJsonDocument(scene).toJson(QJsonDocument::Compact);
    if (!project.open(QIODevice::WriteOnly | QIODevice::NewOnly) || project.write(json) != json.size() || !project.flush())
        return fail(error, project.errorString());
    project.close();
    QCryptographicHash identity(QCryptographicHash::Sha256);
    identity.addData(manifest);
    for (int i = 0; i < paths.size(); ++i) {
        if (!getAsset(archive, paths[i], assets[i].toObject()["bytes"].toInteger(), identity, error, invalidPackage)) return false;
    }
    if (!archive.atEnd()) return invalidData(archive, invalidPackage, error, "审阅包末尾存在无效数据。");
    digest = identity.result().toHex();
    return true;
}

bool loadReviewPackage(const QString &path, Scene &scene, QString &error) {
    // Persistent extracted originals also remain valid if the user subsequently
    // saves as a regular .frameview and closes this tab.
    const auto root = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("PackageMedia");
    if (!QDir().mkpath(root)) return fail(error, "无法创建审阅包素材目录。");
    QTemporaryDir temp(QDir(root).filePath(".open-XXXXXX"));
    if (!temp.isValid()) return fail(error, temp.errorString());
    QByteArray digest;
    if (!extractReviewPackage(path, temp.filePath("scene.frameview"), digest, error)) return false;
    const auto destination = QDir(root).filePath(QString::fromLatin1(digest));
    if (QDir().rename(temp.path(), destination)) temp.setAutoRemove(false);
    else if (!QDir(destination).exists()) return fail(error, "无法保存展开的审阅素材。");
    return loadScene(QDir(destination).filePath("scene.frameview"), scene, error);
}
}
