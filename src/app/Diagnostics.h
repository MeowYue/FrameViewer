#pragma once

#include <QFile>
#include <QLockFile>
#include <QString>
#include <QtLogging>
#include <memory>

namespace fv {

QString logDirectory();

// Install before QApplication so platform-plugin startup failures are recorded.
class Diagnostics final {
  public:
    explicit Diagnostics(const QString &directory);
    ~Diagnostics();
    Diagnostics(const Diagnostics &) = delete;
    Diagnostics &operator=(const Diagnostics &) = delete;

  private:
    static void qtMessage(QtMsgType type, const QMessageLogContext &context, const QString &message);
    void append(const char *level, const char *category, const QString &message);
    static Diagnostics *active;
    QtMessageHandler previous = nullptr;
    std::unique_ptr<QLockFile> lease;
    QFile file;
};

} // namespace fv
