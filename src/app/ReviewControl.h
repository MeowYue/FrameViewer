#pragma once

#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QPointer>
#include <memory>

namespace fv {
class ReviewWindow;
class ProjectTabs;

// The GUI owns all review state. Each local connection carries one request.
class ReviewControl final : public QObject {
public:
    explicit ReviewControl(ProjectTabs &tabs);

private:
    void listen();
    void accept();
    void dispatch(QLocalSocket &socket, const QString &tool, const QJsonObject &args);
    void positionForRequest(ReviewWindow &window, QLocalSocket &socket, const QJsonObject &args, bool capture);
    QJsonObject tabList() const;
    QJsonObject state(const ReviewWindow &window) const;
    QJsonObject captureViewport(ReviewWindow &window, int frame, int maxWidth, const QString &pencilMode) const;

    ProjectTabs &tabs;
    std::unique_ptr<QLockFile> lease;
    QLocalServer server;
    QHash<QString, QPointer<QLocalSocket>> positioning;
};
} // namespace fv
