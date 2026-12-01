#pragma once

#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QPointer>
#include <memory>

namespace fv {
class ReviewWindow;

// The GUI owns all review state. Each local connection carries one request.
class ReviewControl final : public QObject {
public:
    explicit ReviewControl(ReviewWindow &window);

private:
    void listen();
    void accept();
    void dispatch(QLocalSocket &socket, const QString &tool, const QJsonObject &args);
    void positionForRequest(QLocalSocket &socket, const QJsonObject &args, bool capture);
    QJsonObject state() const;
    QJsonObject captureViewport(int frame, int maxWidth, const QString &pencilMode) const;

    ReviewWindow &window;
    std::unique_ptr<QLockFile> lease;
    QLocalServer server;
    QPointer<QLocalSocket> positioning;
};
} // namespace fv
