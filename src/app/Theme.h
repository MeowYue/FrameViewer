#pragma once
#include "ThemeColors.h"
#include <QApplication>
#include <QFontDatabase>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QToolTip>

namespace fv {
inline void applyTheme(QApplication &app) {
    app.styleHints()->setColorScheme(Qt::ColorScheme::Light);
    app.setStyle(QStyleFactory::create("Fusion"));
    QPalette p = app.style()->standardPalette();
    p.setColor(QPalette::Window, theme::paper);
    p.setColor(QPalette::WindowText, theme::ink);
    p.setColor(QPalette::Base, theme::card);
    p.setColor(QPalette::AlternateBase, theme::wash);
    p.setColor(QPalette::Text, theme::ink);
    p.setColor(QPalette::Button, theme::card);
    p.setColor(QPalette::ButtonText, theme::ink);
    p.setColor(QPalette::Light, theme::white);
    p.setColor(QPalette::Midlight, QColor(236, 227, 217));
    p.setColor(QPalette::Mid, theme::line);
    p.setColor(QPalette::Dark, theme::muted);
    p.setColor(QPalette::Shadow, QColor(69, 54, 43));
    p.setColor(QPalette::BrightText, theme::white);
    p.setColor(QPalette::Accent, theme::accent);
    p.setColor(QPalette::Highlight, theme::accent);
    p.setColor(QPalette::HighlightedText, theme::white);
    p.setColor(QPalette::Link, theme::accent);
    p.setColor(QPalette::LinkVisited, QColor(113, 70, 88));
    p.setColor(QPalette::PlaceholderText, theme::muted);
    p.setColor(QPalette::ToolTipBase, theme::card);
    p.setColor(QPalette::ToolTipText, theme::ink);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::PlaceholderText})
        p.setColor(QPalette::Disabled, role, QColor(132, 121, 110));
    p.setColor(QPalette::Disabled, QPalette::Button, theme::paper);
    p.setColor(QPalette::Disabled, QPalette::Highlight, theme::line);
    p.setColor(QPalette::Disabled, QPalette::HighlightedText, theme::muted);
    app.setPalette(p);
    QToolTip::setPalette(p);
#ifdef Q_OS_WIN
    QApplication::setEffectEnabled(Qt::UI_FadeTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, false);
#endif
    app.setStyleSheet(QStringLiteral(R"(
QWidget {font-size:13px;}
QWidget#root {background:palette(window);}
#header,#sidebar,#transport,#empty {background:palette(base);} #footer {background:palette(window);}
#sidebar {border-left:1px solid palette(mid);} #rule {background:palette(mid);}
QLabel[role="heading"] {font-size:14px;font-weight:650;}
QLabel[role="brand"] {font-weight:650;font-size:20px;}
QLabel[role="muted"] {font-size:12px;color:palette(dark);}
QLabel[role="mono"] {font-family:"%1";font-size:11px;color:palette(dark);}
QLabel[role="subtle"] {font-size:22px;color:palette(mid);}
QLabel[role="accent"] {color:palette(link);font-size:10px;}
QLabel[role="emptyTitle"] {font-size:20px;font-weight:600;} QLabel[role="error"] {color:palette(link);}
QPushButton {border:1px solid palette(mid);border-radius:5px;background:palette(button);padding:5px 9px;color:palette(button-text);}
QPushButton:hover {background:palette(window);border-color:palette(dark);}
QPushButton:pressed {background:palette(alternate-base);}
QPushButton:checked {background:palette(alternate-base);border-color:palette(link);color:palette(link);}
QPushButton[role="primary"],QPushButton[role="play"] {background:palette(highlight);border-color:palette(highlight);color:palette(highlighted-text);font-weight:600;}
QPushButton[role="primary"]:hover,QPushButton[role="play"]:hover {background:#932f1e;}
QPushButton[role="primary"]:pressed,QPushButton[role="play"]:pressed {background:#7c2719;}
QPushButton[role="mode"],QPushButton[role="flat"],QPushButton[role="disclosure"] {border-color:transparent;background:transparent;}
QPushButton[role="scope"] {padding:3px 5px;font-size:11px;}
QPushButton[role="mode"] {padding:4px 8px;color:palette(dark);}
QPushButton[role="mode"]:hover:!checked,QPushButton[role="flat"]:hover {background:palette(midlight);}
QPushButton[role="mode"]:checked {background:palette(alternate-base);border-color:palette(link);color:palette(link);}
QPushButton[role="inspectorTool"] {font-size:12px;padding:0;}
QPushButton[role="disclosure"] {text-align:left;padding-left:0;}
QPushButton:disabled,QPushButton[role="primary"]:disabled,QPushButton[role="play"]:disabled {color:#84796e;background:palette(window);border-color:palette(mid);}
QComboBox,QAbstractSpinBox {border:1px solid palette(mid);border-radius:4px;background:palette(base);color:palette(text);padding:4px 6px;min-height:17px;}
QAbstractSpinBox {font-family:"%1";font-size:12px;}
QSpinBox[role="counter"] {font-weight:bold;font-size:16px;color:palette(link);background:palette(alternate-base);}
QPushButton:focus,QComboBox:focus,QAbstractSpinBox:focus {border-color:palette(link);}
QPushButton[role="primary"]:focus,QPushButton[role="play"]:focus {border-color:palette(shadow);}
QListWidget#sources {background:palette(base);border:0;outline:0;}
QListWidget#sources::item {border-left:3px solid transparent;}
QListWidget#sources::item:selected {background:palette(alternate-base);border-left-color:palette(link);}
QListWidget#sources::item:hover:!selected {background:palette(window);}
QScrollArea {border:0;} QScrollBar:vertical {width:8px;}
QSlider::groove:horizontal {height:3px;background:palette(mid);}
QSlider::sub-page:horizontal {background:palette(highlight);}
QSlider::handle:horizontal {background:palette(highlight);width:9px;margin:-4px 0;border-radius:4px;}
QMenu {background:palette(base);color:palette(text);}
QMenu::item:selected {background:palette(highlight);color:palette(highlighted-text);}
QTabBar#projectTabs::tab {background:palette(window);color:palette(dark);border:0;border-bottom:2px solid transparent;padding:6px 10px;max-width:230px;}
QTabBar#projectTabs::tab:selected {background:palette(alternate-base);color:palette(link);border-bottom-color:palette(link);}
QTabBar#projectTabs::tab:hover:!selected {background:palette(midlight);}
QLabel#reviewUnreadBadge {background:palette(link);border:1px solid palette(window);border-radius:4px;}
QToolTip {color:palette(tooltip-text);background-color:palette(tooltip-base);border:1px solid palette(dark);padding:4px 6px;opacity:255;}
)").arg(QFontDatabase::systemFont(QFontDatabase::FixedFont).family()));
}
} // namespace fv
