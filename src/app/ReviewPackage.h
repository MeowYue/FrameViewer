#pragma once

#include <QString>

namespace fv {
struct Scene;
inline constexpr qint64 maxReviewPackageBytes = 1024LL * 1024 * 1024 * 1024;

bool isReviewPackage(const QString &path);
bool isProjectFile(const QString &path);
bool saveReviewPackage(const QString &path, const Scene &scene, QString &error);
bool loadReviewPackage(const QString &path, Scene &scene, QString &error);
// Unpack into a private staging directory. Only generated media paths and the
// specified project file can be created. The caller publishes it on success.
bool extractReviewPackage(const QString &path, const QString &projectPath, QByteArray &digest, QString &error,
                          bool *invalidPackage = nullptr);
QString reviewFileName(const QString &displayName);
}
