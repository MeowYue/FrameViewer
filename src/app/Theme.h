#pragma once

#include <QApplication>
#include <QStyleHints>
#ifdef Q_OS_WIN
#include <QPalette>
#include <QToolTip>
#endif

namespace fv {
inline void applyTheme(QApplication &app) {
    app.styleHints()->setColorScheme(Qt::ColorScheme::Light);
#ifdef Q_OS_WIN
    // Paint opaque tooltip text and background together during remote display changes.
    QApplication::setEffectEnabled(Qt::UI_FadeTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, false);
    QPalette tooltip = app.palette();
    tooltip.setColor(QPalette::ToolTipBase, QColor("#fafafa"));
    tooltip.setColor(QPalette::ToolTipText, QColor("#202124"));
    QToolTip::setPalette(tooltip);
    app.setStyleSheet(QStringLiteral(
        "QToolTip {color:#202124;background-color:#fafafa;border:1px solid #858585;"
        "padding:4px 6px;opacity:255;}"));
#endif
}
} // namespace fv
