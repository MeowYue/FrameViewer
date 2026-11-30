#include "GraphicsAdapters.h"
#include "Icons.h"
#include "ReviewWindow.h"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSysInfo>
#include <QVBoxLayout>

namespace fv {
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

    auto *form = new QFormLayout;
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(9);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    body->addLayout(form);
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
    connect(m_canvas, &VideoCanvas::graphicsInfoChanged, dialog, updateRenderer);
    updateRenderer();

    body->addStretch();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    auto *copy = buttons->addButton("复制信息", QDialogButtonBox::ActionRole);
    copy->setObjectName("copyAbout");
    connect(copy, &QPushButton::clicked, dialog, [rows, version] {
        QStringList lines{"FrameViewer " + version};
        for (const auto &[name, value] : rows) {
            if (!value->isHidden()) lines.append(name + "  " + value->text());
        }
        QApplication::clipboard()->setText(lines.join('\n'));
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    body->addWidget(buttons);
    dialog->resize(480, dialog->sizeHint().height());
    dialog->show();
}
} // namespace fv
