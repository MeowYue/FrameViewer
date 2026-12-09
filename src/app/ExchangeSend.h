#pragma once

#include <QJsonObject>
#include <functional>

class QObject;

namespace fv {
struct Scene;

void listExchangeReceivers(QObject &owner, const QJsonObject &args, std::function<void(QJsonObject)> done);

// Snapshot and enqueue a tab without changing the editor's saved file or dirty state.
void sendExchangeReview(QObject &owner, const Scene &scene, const QString &name, const QJsonObject &args,
                        std::function<void(QJsonObject)> done);
}
