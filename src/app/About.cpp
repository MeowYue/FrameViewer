#include "GraphicsAdapters.h"
#include "Icons.h"
#include "MediaReport.h"
#include "ReviewWindow.h"
#include "ReviewExchange.h"
#include <QCheckBox>
#include "mcp/McpServer.h"
#include <QComboBox>
#include <QLineEdit>

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSysInfo>
#include <QTabWidget>
#include <QVBoxLayout>

namespace fv {
namespace {
class ReportView final : public QPlainTextEdit {
public:
    QString snapshot;

    void display(QString value) {
        if (value == snapshot) return;
        snapshot = std::move(value);
        const auto previous = textCursor();
        const int anchor = previous.anchor(), position = previous.position();
        const int top = verticalScrollBar()->value();
        setPlainText(snapshot);
        auto cursor = textCursor();
        const int last = document()->characterCount() - 1;
        cursor.setPosition(qMin(anchor, last));
        cursor.setPosition(qMin(position, last), QTextCursor::KeepAnchor);
        setTextCursor(cursor);
        verticalScrollBar()->setValue(top);
    }
};

QWidget *exchangeSettings(ReviewExchange &exchange) {
    auto *page = new QWidget;
    auto *form = new QFormLayout(page);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto *enabled = new QCheckBox("从交换服务器接收审阅");
    enabled->setObjectName("exchangeEnabled");
    enabled->setChecked(exchange.enabled());
    form->addRow({}, enabled);

    auto *address = new QLineEdit(exchange.origin().toString());
    address->setObjectName("exchangeAddress");
    address->setPlaceholderText("192.168.1.10 或 https://192.168.1.10:8443");
    form->addRow("服务器地址", address);
    auto *name = new QLineEdit(exchange.displayName());
    name->setObjectName("exchangeDisplayName");
    name->setMaxLength(160);
    name->setPlaceholderText("留空使用本机电脑名");
    form->addRow("接收端名称", name);
    auto *token = new QLineEdit(QString::fromUtf8(exchange.token()));
    token->setObjectName("exchangeToken");
    token->setEchoMode(QLineEdit::Password);
    token->setMaxLength(1024);
    form->addRow("服务器令牌", token);
    auto *apply = new QPushButton("应用设置");
    apply->setObjectName("applyExchange");
    form->addRow({}, apply);

    auto *status = new QLabel;
    status->setObjectName("exchangeStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    form->addRow("连接状态", status);
    auto *ip = new QLineEdit;
    ip->setObjectName("exchangeTargetIp");
    ip->setReadOnly(true);
    ip->setPlaceholderText("连接后显示");
    auto *copy = new QPushButton("复制目标 IP");
    auto *ipRow = new QHBoxLayout;
    ipRow->addWidget(ip, 1);
    ipRow->addWidget(copy);
    form->addRow("本机收件 IP", ipRow);
    auto *hint = new QLabel("发送方可在交换服务器上按名称选择这台电脑。播放器离线期间收到的审阅会在下次连接时取回。");
    hint->setWordWrap(true);
    form->addRow(hint);
    auto update = [&exchange, ip, status, copy] {
        status->setText(exchange.status());
        ip->setText(exchange.targetIp());
        copy->setEnabled(!exchange.targetIp().isEmpty());
    };
    QObject::connect(&exchange, &ReviewExchange::statusChanged, page, update);
    update();
    QObject::connect(copy, &QPushButton::clicked, ip, [ip] {
        QApplication::clipboard()->setText(ip->text());
    });
    QObject::connect(apply, &QPushButton::clicked, page, [&exchange, enabled, address, token, name, status] {
        QString error;
        if (!exchange.configure(enabled->isChecked(), address->text(), token->text().toUtf8(), name->text(), error))
            status->setText(error);
        else {
            address->setText(exchange.origin().toString());
            name->setText(exchange.displayName());
        }
    });
    if (exchange.environmentConfigured()) {
        enabled->setEnabled(false);
        address->setReadOnly(true);
        token->setReadOnly(true);
        name->setReadOnly(true);
        apply->setEnabled(false);
        hint->setText("当前连接由启动环境设置。可通过 FRAMEVIEWER_EXCHANGE_NAME 指定接收端名称。");
    }
    return page;
}

void exportReport(QDialog *parent, const QString &snapshot) {
    auto *picker = new QFileDialog(parent, "导出诊断报告");
    picker->setObjectName("diagnosticsExportDialog");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setAcceptMode(QFileDialog::AcceptSave);
    picker->setNameFilter("文本文件 (*.txt)");
    picker->setDefaultSuffix("txt");
    picker->selectFile("FrameViewer-诊断报告.txt");
    QObject::connect(picker, &QFileDialog::fileSelected, parent, [parent, snapshot](const QString &path) {
        QSaveFile file(path);
        const QByteArray bytes = snapshot.toUtf8();
        if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit()) return;
        qWarning() << "Could not export diagnostic report:" << path << file.errorString();
        auto *notice = new QMessageBox(QMessageBox::Warning, "导出失败", file.errorString(), QMessageBox::Ok, parent);
        notice->setAttribute(Qt::WA_DeleteOnClose);
        notice->open();
    });
    picker->open();
}
} // namespace

void ReviewWindow::showAbout() {
    if (auto *open = findChild<QDialog *>("aboutDialog", Qt::FindDirectChildrenOnly)) {
        open->raise();
        open->activateWindow();
        return;
    }

    auto *dialog = new QDialog(this);
    dialog->setObjectName("aboutDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("关于 FrameViewer");
    auto *body = new QVBoxLayout(dialog);
    body->setContentsMargins(22, 20, 22, 18);
    body->setSpacing(14);
    auto *header = new QHBoxLayout;
    auto *mark = new QLabel;
    mark->setPixmap(brandIcon().pixmap(QSize(48, 48), devicePixelRatioF()));
    header->addWidget(mark);
    auto *titles = new QVBoxLayout;
    auto *title = new QLabel("FrameViewer");
    title->setProperty("role", "brand");
    titles->addWidget(title);
    const QString version = QStringLiteral("版本 " FRAMEVIEWER_VERSION);
    auto *subtitle = new QLabel(version);
    subtitle->setProperty("role", "muted");
    titles->addWidget(subtitle);
    header->addLayout(titles, 1);
    body->addLayout(header);

    auto *tabs = new QTabWidget;
    body->addWidget(tabs, 1);
    auto *summary = new QWidget;
    auto *summaryScroll = new QScrollArea;
    summaryScroll->setWidgetResizable(true);
    summaryScroll->setWidget(summary);
    tabs->addTab(summaryScroll, "运行环境");
    auto *form = new QFormLayout(summary);
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(9);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    QList<QPair<QString, QLabel *>> rows;
    auto addRow = [&](const QString &key, const QString &value, const char *id) {
        auto *name = new QLabel(key);
        name->setProperty("role", "muted");
        auto *field = new QLabel(value);
        field->setTextFormat(Qt::PlainText);
        field->setWordWrap(true);
        field->setTextInteractionFlags(Qt::TextSelectableByMouse);
        field->setObjectName(id);
        form->addRow(name, field);
        rows.append({key, field});
        return field;
    };
    addRow("运行环境", QString("%1 · %2 程序").arg(QSysInfo::prettyProductName(), QSysInfo::buildCpuArchitecture()),
           "aboutSystem");
    const auto inventory = graphicsAdapters();
    QStringList devices;
    for (const auto &adapter : inventory.adapters)
        devices.append(adapter.name + (adapter.software ? "（软件适配器）" : ""));
    if (!inventory.error.isEmpty()) devices.append(inventory.error);
    addRow("系统显示适配器", devices.isEmpty() ? QStringLiteral("未检测到显示适配器") : devices.join('\n'),
           "aboutAdapters");
    auto *canvas = addRow("当前画布", {}, "aboutCanvas");
    auto *driver = addRow("OpenGL 驱动", {}, "aboutDriver");
    addRow("视频解码", "FFmpeg · CPU 多线程解码", "aboutDecoder");
    auto updateRenderer = [this, canvas, driver, form] {
        const auto info = m_canvas->graphicsInfo();
        const bool gl = info.backend == GraphicsBackend::OpenGL;
        if (gl) {
            canvas->setText("OpenGL · " + (info.renderer.isEmpty() ? QStringLiteral("设备名称未知") : info.renderer));
            QStringList details;
            if (!info.vendor.isEmpty()) details << info.vendor;
            if (!info.version.isEmpty()) details << info.version;
            driver->setText(details.isEmpty() ? QStringLiteral("驱动未返回版本信息") : details.join(" · "));
        } else if (info.backend == GraphicsBackend::Software) {
            canvas->setText("CPU 软件渲染" + (info.reason.isEmpty() ? QString() : "\n" + info.reason));
        } else {
            canvas->setText("等待视口初始化");
        }
        form->setRowVisible(driver, gl);
    };
    auto *network = new QWidget;
    auto *connectionForm = new QFormLayout(network);
    connectionForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    if (auto *server = McpServer::instance(); server && server->errorString().isEmpty()) {
        auto *addresses = new QComboBox;
        addresses->setObjectName("mcpAddresses");
        addresses->addItems(server->urls());
        auto *copyAddress = new QPushButton("复制地址");
        auto *addressRow = new QHBoxLayout;
        addressRow->addWidget(addresses, 1);
        addressRow->addWidget(copyAddress);
        connectionForm->addRow("MCP 地址", addressRow);
        connect(copyAddress, &QPushButton::clicked, dialog, [addresses] {
            QApplication::clipboard()->setText(addresses->currentText());
        });
        auto *credential = new QLineEdit(server->token());
        credential->setObjectName("mcpToken");
        credential->setReadOnly(true);
        credential->setEchoMode(QLineEdit::Password);
        auto *reveal = new QPushButton("显示");
        reveal->setCheckable(true);
        connect(reveal, &QPushButton::toggled, dialog, [credential, reveal](bool show) {
            credential->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
            reveal->setText(show ? "隐藏" : "显示");
        });
        auto *copyToken = new QPushButton("复制令牌");
        connect(copyToken, &QPushButton::clicked, dialog, [credential] {
            QApplication::clipboard()->setText(credential->text());
        });
        auto *tokenRow = new QHBoxLayout;
        tokenRow->addWidget(credential, 1);
        tokenRow->addWidget(reveal);
        tokenRow->addWidget(copyToken);
        connectionForm->addRow("访问令牌", tokenRow);
        auto *hint = new QLabel("本机使用回环地址，其他机器使用可达的局域网地址。通过可信局域网或加密 VPN 连接。");
        hint->setWordWrap(true);
        connectionForm->addRow(hint);
    } else {
        auto *reason = new QLabel(McpServer::instance() ? McpServer::instance()->errorString() : QStringLiteral("服务未启动"));
        reason->setTextFormat(Qt::PlainText);
        reason->setWordWrap(true);
        connectionForm->addRow("连接状态", reason);
    }
    tabs->addTab(network, "MCP 连接");
    if (auto *exchange = ReviewExchange::instance())
        tabs->addTab(exchangeSettings(*exchange), "审阅交换服务器");

    auto *report = new ReportView;
    report->setObjectName("aboutReport");
    report->setAccessibleName("完整诊断报告");
    report->setReadOnly(true);
    report->setUndoRedoEnabled(false);
    tabs->addTab(report, "完整诊断报告");
    if (!m_scene.clips.isEmpty()) tabs->setCurrentWidget(report);

    auto refresh = [this, version, rows, driver, report, updateRenderer] {
        updateRenderer();
        QStringList lines{"FrameViewer " + version};
        for (const auto &[name, value] : rows) {
            if (value == driver && m_canvas->graphicsInfo().backend != GraphicsBackend::OpenGL) continue;
            lines << name + "  " + value->text();
        }
        lines << "";
        lines.append(mediaReport(*this, m_path, m_first));
        report->display(lines.join('\n'));
    };
    refresh();
    connect(m_canvas, &VideoCanvas::graphicsInfoChanged, dialog, refresh);
    auto *timer = new QTimer(dialog);
    timer->setInterval(1000);
    connect(timer, &QTimer::timeout, dialog, refresh);
    timer->start();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    auto *copy = buttons->addButton("复制诊断报告", QDialogButtonBox::ActionRole);
    copy->setObjectName("copyAbout");
    connect(copy, &QPushButton::clicked, dialog, [refresh, report] {
        refresh();
        QApplication::clipboard()->setText(report->snapshot);
    });
    auto *save = buttons->addButton("导出 .txt…", QDialogButtonBox::ActionRole);
    save->setObjectName("exportAbout");
    connect(save, &QPushButton::clicked, dialog, [dialog, refresh, report] {
        refresh();
        exportReport(dialog, report->snapshot);
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    body->addWidget(buttons);
    dialog->resize(QSize(690, 520).boundedTo(screen()->availableGeometry().size() - QSize(24, 54)));
    dialog->show();
}
} // namespace fv
