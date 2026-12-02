#pragma once
#include <QLocalServer>
#include <QLockFile>
#include <QStringList>
#include <memory>

namespace fv {
// The only messages on this per-user endpoint are desktop launches and file opens.
class SingleInstance final : public QObject {
    Q_OBJECT
public:
    enum Result { Primary, Forwarded, Failed };
    Result start(const QStringList &files, QString &error);
signals:
    void openRequested(const QStringList &files);
private:
    std::unique_ptr<QLockFile> lock;
    QLocalServer server;
    void accept();
};
}
