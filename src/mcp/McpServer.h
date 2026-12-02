#pragma once

#include <QStringList>
#include <QTcpServer>

namespace fv {
class ReviewControl;
class ReviewInbox;

class McpServer final : public QObject {
  public:
    McpServer(ReviewControl &control, ReviewInbox &inbox);
    ~McpServer() override;
    static McpServer *instance();
    QString token() const { return bearer; }
    QStringList urls() const;
    QString errorString() const { return error; }

  private:
    QTcpServer listener;
    QString bearer;
    QString error;
};
} // namespace fv
