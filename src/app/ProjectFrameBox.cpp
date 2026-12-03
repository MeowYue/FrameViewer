#include "ProjectFrameBox.h"

#include <QLineEdit>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace fv {
namespace {
const QRegularExpression &timePattern() {
    static const QRegularExpression pattern(QStringLiteral(R"(^(-?)([0-9]{1,12}):([0-5][0-9]):([0-5][0-9])(?:\.([0-9]{1,3}))?$)"));
    return pattern;
}

double nearestFrame(const QRegularExpressionMatch &match, double fps) {
    const qint64 seconds = (match.captured(2).toLongLong() * 60 + match.captured(3).toInt()) * 60
                           + match.captured(4).toInt();
    const qint64 millis = seconds * 1000 + match.captured(5).leftJustified(3, '0').toInt();
    return std::round((match.captured(1).isEmpty() ? millis : -millis) * (fps / 1000.));
}
} // namespace

QString ProjectFrameBox::timeText(int frame, double fps) {
    const qint64 ms = qRound64(std::abs(double(frame)) * 1000. / fps);
    return QStringLiteral("%1%2:%3:%4.%5")
        .arg(frame < 0 ? "-" : "").arg(ms / 3600000, 2, 10, QChar('0'))
        .arg(ms / 60000 % 60, 2, 10, QChar('0')).arg(ms / 1000 % 60, 2, 10, QChar('0'))
        .arg(ms % 1000, 3, 10, QChar('0'));
}

void ProjectFrameBox::setDisplay(bool time, double fps) {
    if (time != m_time || fps != m_fps) {
        m_time = time;
        m_fps = fps;
        lineEdit()->setText(textFromValue(value()));
    }
    const int chars = m_time ? qMax(timeText(minimum(), fps).size(), timeText(maximum(), fps).size()) : 0;
    setFixedWidth(m_time ? fontMetrics().horizontalAdvance(QString(chars, '8')) + 14 : 66);
}

QString ProjectFrameBox::textFromValue(int frame) const {
    return m_time ? timeText(frame, m_fps) : QSpinBox::textFromValue(frame);
}

int ProjectFrameBox::valueFromText(const QString &text) const {
    if (!m_time) return QSpinBox::valueFromText(text);
    const auto match = timePattern().match(text.trimmed());
    return match.hasMatch() ? int(std::clamp(nearestFrame(match, m_fps), double(minimum()), double(maximum()))) : value();
}

QValidator::State ProjectFrameBox::validate(QString &text, int &pos) const {
    if (!m_time) return QSpinBox::validate(text, pos);
    const auto match = timePattern().match(text.trimmed(), 0, QRegularExpression::PartialPreferCompleteMatch);
    if (!match.hasMatch()) return match.hasPartialMatch() || text.isEmpty() ? QValidator::Intermediate : QValidator::Invalid;
    const double frame = nearestFrame(match, m_fps);
    return frame >= minimum() && frame <= maximum() ? QValidator::Acceptable : QValidator::Intermediate;
}
} // namespace fv
