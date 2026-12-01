#pragma once
#include <QApplication>
#include <QFontDatabase>
#include <QPalette>
#include <QStyleFactory>
#include <QToolTip>
namespace fv {
inline void applyTheme(QApplication &app) {
    app.setStyle(QStyleFactory::create("Fusion"));
    QPalette p;
    p.setColor(QPalette::Window, QColor("#1c2126"));
    p.setColor(QPalette::WindowText, QColor("#e5e9e9"));
    p.setColor(QPalette::Base, QColor("#181d22"));
    p.setColor(QPalette::AlternateBase, QColor("#20272b"));
    p.setColor(QPalette::Text, QColor("#e4e9e8"));
    p.setColor(QPalette::Button, QColor("#293038"));
    p.setColor(QPalette::ButtonText, QColor("#e4e9e8"));
    p.setColor(QPalette::Highlight, QColor("#34574b"));
    p.setColor(QPalette::HighlightedText, QColor("#ddf6e9"));
    p.setColor(QPalette::ToolTipBase, QColor("#333c41"));
    p.setColor(QPalette::ToolTipText, QColor("#edf1ef"));
    app.setPalette(p);
    QToolTip::setPalette(p);
#ifdef Q_OS_WIN
    QApplication::setEffectEnabled(Qt::UI_FadeTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, false);
#endif
    app.setStyleSheet(QStringLiteral(R"(
QWidget {font-size:13px;}
QWidget#root, QWidget#sidebar {background:#1c2126;}
#header {background:#20262b;} #footer,#transport {background:#191e23;}
#sidebar {border-left:1px solid #343b40;} #rule {background:#333a40;}
#empty {background:#101418;}
QLabel[role="heading"] {font-size:14px;font-weight:650;color:#e5eae8;}
QLabel[role="brand"] {font-weight:650;font-size:20px;color:#f3f6f4;}
QLabel[role="muted"] {font-size:12px;color:#a6b0b5;}
QLabel[role="mono"] {font-family:"%1";font-size:11px;color:#a8b4b9;}
QLabel[role="subtle"] {font-size:22px;color:#525c61;} QLabel[role="accent"] {color:#8addb6;font-size:10px;}
QLabel[role="emptyTitle"] {font-size:20px;font-weight:600;color:#d6e0df;} QLabel[role="error"] {color:#ecc3a1;}
QPushButton {border:1px solid #3b444a;border-radius:5px;background:#282f35;padding:5px 9px;color:#d9dfdf;}
QPushButton:hover {background:#333e44;border-color:#61716f;}
QPushButton:pressed {background:#202c28;}
QPushButton:checked {background:#284338;border-color:#3b6551;color:#a8e3c5;}
QPushButton:disabled {color:#687379;border-color:#333a40;background:#272c30;}
QPushButton[role="primary"],QPushButton[role="play"] {background:#94dcb5;border:1px solid #a1e5c1;color:#16291e;font-weight:600;}
QPushButton[role="primary"]:hover,QPushButton[role="play"]:hover {background:#adf0c9;}
QPushButton[role="mode"],QPushButton[role="flat"],QPushButton[role="disclosure"] {border-color:transparent;background:transparent;}
QPushButton[role="scope"] {padding:3px 5px;color:#a9bcb4;font-size:11px;}
QPushButton[role="mode"] {padding:4px 8px;color:#a5b1b6;}
QPushButton[role="mode"]:checked {color:#bef2d4;background:#2a3e36;border:1px solid #3c594a;}
QPushButton[role="mode"]:hover,QPushButton[role="flat"]:hover {background:#2b343a;}
QPushButton[role="disclosure"] {text-align:left;padding-left:0;color:#d0d9da;}
QPushButton:focus,QComboBox:focus,QAbstractSpinBox:focus {border-color:#79bda1;}
QComboBox,QAbstractSpinBox {border:1px solid #394248;border-radius:4px;background:#171c21;color:#e1e7e5;padding:4px 6px;min-height:17px;}
QAbstractSpinBox {font-family:"%1";font-size:12px;}
QSpinBox[role="counter"] {font-weight:bold;font-size:16px;color:#b6f0ce;background:#222b2a;}
QListWidget#sources {background:#1c2126;border:0;outline:0;}
QListWidget#sources::item {border-left:3px solid transparent;}
QListWidget#sources::item:selected {background:#283a34;border-left-color:#8fdfb1;}
QListWidget#sources::item:hover:!selected {background:#262e33;}
QScrollArea {border:0;} QScrollBar:vertical {width:8px;}
QSlider::groove:horizontal {height:3px;background:#435047;}
QSlider::sub-page:horizontal {background:#8cc8a3;}
QSlider::handle:horizontal {background:#b2e7c8;width:9px;margin:-4px 0;border-radius:4px;}
QMenu {background:#252c32;color:#e2e8e6;} QMenu::item:selected {background:#345044;}
QToolTip {color:#edf1ef;background-color:#263138;border:1px solid #62726e;padding:4px 6px;opacity:255;}
)").arg(QFontDatabase::systemFont(QFontDatabase::FixedFont).family()));
}
} // namespace fv
