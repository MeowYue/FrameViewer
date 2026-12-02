#pragma once

#include <QHash>
#include <QJsonObject>
#include <functional>

namespace fv {
class ReviewControl;
class ReviewInbox;

// Empty JSON on a 202 reply denotes a notification with no response body.
using HttpReply = std::function<void(int, const QJsonObject &)>;
void processMcpMessage(QObject &request, const QByteArray &body, const QHash<QByteArray, QByteArray> &headers,
                       ReviewControl &control, ReviewInbox &inbox, HttpReply reply);
} // namespace fv
