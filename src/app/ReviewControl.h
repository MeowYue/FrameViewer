#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <functional>

namespace fv {
class ReviewWindow;
class ProjectTabs;

// The GUI owns all review state. Each local connection carries one request.
class ReviewControl final : public QObject {
public:
    explicit ReviewControl(ProjectTabs &tabs);

    using Reply = std::function<void(QJsonObject)>;
    void dispatch(QObject &request, const QString &tool, const QJsonObject &args, Reply reply);

private:
    void positionForRequest(ReviewWindow &window, QObject &request, const QJsonObject &args, bool capture, Reply reply);
    QJsonObject tabList() const;
    QJsonObject state(const ReviewWindow &window) const;
    QJsonObject captureViewport(ReviewWindow &window, int frame, int maxWidth, const QString &pencilMode) const;

    ProjectTabs &tabs;
    int pendingDeliveries = 0;
    QHash<QString, QPointer<QObject>> positioning;
};
} // namespace fv
