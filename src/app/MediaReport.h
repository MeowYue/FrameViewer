#pragma once

#include <QStringList>

namespace fv {
class ReviewWindow;

// Formats the project and its sources from metadata already published by the decoder workers.
QStringList mediaReport(const ReviewWindow &window, const QString &projectPath, int firstFrame);
} // namespace fv
