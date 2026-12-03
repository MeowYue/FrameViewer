#include "DragSpinBox.h"
#include "ReviewWindow.h"
#include "media/FrameCache.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace fv {
namespace {
constexpr qint64 mib = 1LL << 20;

// The spin box value is always in MiB, including when the user types a GiB amount.
class MemoryLimitBox : public QSpinBox {
  protected:
    QString textFromValue(int value) const override {
        return value >= 1024 && value % 1024 == 0 ? QString("%1 GiB").arg(value / 1024)
                                                   : QString("%1 MiB").arg(value);
    }
    int valueFromText(const QString &text) const override {
        const auto match = pattern().match(text.trimmed());
        return match.hasMatch() ? int(std::clamp(mebibytes(match), double(minimum()), double(maximum()))) : value();
    }
    QValidator::State validate(QString &text, int &) const override {
        const auto match = pattern().match(text.trimmed(), 0, QRegularExpression::PartialPreferCompleteMatch);
        if (!match.hasMatch())
            return match.hasPartialMatch() || text.isEmpty() ? QValidator::Intermediate : QValidator::Invalid;
        const double amount = mebibytes(match);
        return amount >= minimum() && amount <= maximum() ? QValidator::Acceptable : QValidator::Intermediate;
    }
  private:
    static const QRegularExpression &pattern() {
        static const QRegularExpression rx(QStringLiteral(R"(^([0-9]{1,7}(?:[.,][0-9]{1,6})?)\s*(MiB|GiB)?$)"),
                                           QRegularExpression::CaseInsensitiveOption);
        return rx;
    }
    static double mebibytes(const QRegularExpressionMatch &match) {
        const auto n = match.captured(1).replace(',', '.').toDouble();
        return std::round(match.captured(2).compare("GiB", Qt::CaseInsensitive) == 0 ? n * 1024 : n);
    }
};

QSpinBox *memoryLimit(const char *id, qint64 bytes) {
    auto *field = new DragSpinBox<MemoryLimitBox>;
    field->setObjectName(id);
    field->setRange(1, 1024 * 1024);
    field->setKeyboardTracking(false);
    field->setValue(int(std::clamp(bytes / mib, qint64(field->minimum()), qint64(field->maximum()))));
    field->setToolTip("可输入 24 GiB 或 400 MiB，纯数字按 MiB 计算");
    return field;
}
} // namespace

void ReviewWindow::showCacheSettings() {
    auto *dialog = new QDialog(this);
    dialog->setObjectName("cacheSettingsDialog");
    dialog->setWindowTitle("缓存设置");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto *layout = new QVBoxLayout(dialog);
    auto *form = new QFormLayout;
    const auto limits = m_cachePool->limits();
    auto *application = memoryLimit("applicationCacheMiB", limits.applicationBytes);
    auto *project = memoryLimit("projectCacheMiB", limits.projectBytes);
    auto *file = memoryLimit("fileCacheMiB", limits.fileBytes);
    form->addRow("应用内存目标", application);
    form->addRow("单工程帧缓存上限", project);
    form->addRow("单文件帧缓存上限", file);

    auto *before = new DragSpinBox<QSpinBox>;
    before->setObjectName("cacheBeforePercent");
    before->setAccessibleName("播放头之前的预读预算比例");
    before->setRange(1, 99);
    before->setValue(limits.beforePercent);
    before->setSuffix("%");
    auto *after = new QLabel;
    after->setObjectName("cacheAfterPercent");
    const auto updateAfter = [after](int value) { after->setText(QString("之后 %1%").arg(100 - value)); };
    updateAfter(before->value());
    connect(before, &QSpinBox::valueChanged, after, updateAfter);
    auto *ratio = new QHBoxLayout;
    ratio->addWidget(new QLabel("之前"));
    ratio->addWidget(before);
    ratio->addWidget(after);
    ratio->addStretch();
    form->addRow("播放头预读分配", ratio);
    layout->addLayout(form);
    auto *explanation = new QLabel("一侧到达片头或片尾后，剩余额度用于另一侧。");
    explanation->setProperty("role", "muted");
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->setObjectName("cacheSettingsButtons");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::accepted, this, [this, application, project, file, before] {
        FrameCacheLimits updated;
        updated.applicationBytes = application->value() * mib;
        updated.projectBytes = project->value() * mib;
        updated.fileBytes = file->value() * mib;
        updated.beforePercent = before->value();
        setCacheLimits(updated);
    });
    dialog->open();
}
} // namespace fv
