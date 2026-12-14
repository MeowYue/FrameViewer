#pragma once

#include <QString>

namespace fv {

// Extract a verified release into a new directory in a private staging area.
// The caller owns the staging area and removes it on any failure.
bool stageUpdateArchive(const QString &zipPath, const QString &payloadDir, const QString &version, QString &error);

} // namespace fv
