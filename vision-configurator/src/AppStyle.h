/**
 * @file AppStyle.h
 * @brief 现代 Slate/Blue 视觉主题，对齐 SerialLink 上位机风格。
 *
 * 微浅灰底、白色卡片、微软雅黑 UI、紧凑输入高度与暗色控制台；本工程不携带图标资源，
 * 下拉箭头保留系统原生绘制。
 */
#pragma once

#include <QApplication>
#include <QFont>
#include <QString>

class AppStyle {
public:
    static void apply(QApplication *app) {
        if (app == nullptr) return;
        QFont font(QStringLiteral("Microsoft YaHei UI"));
        font.setStyleHint(QFont::SansSerif);
        font.setPointSize(9);
        font.setStyleStrategy(QFont::PreferAntialias);
        app->setFont(font);
        app->setStyleSheet(styleSheet());
    }

    static QString styleSheet() {
        return QStringLiteral(R"(
            QWidget {
                color: #1E293B;
                background-color: transparent;
                selection-background-color: #3B82F6;
                selection-color: #FFFFFF;
                font-family: 'Microsoft YaHei UI', 'Segoe UI', sans-serif;
            }
            QMainWindow, QDialog { background-color: #F8FAFC; }
            MainWindow { background-color: #F6F8FB; }
            QLabel { color: #334155; font-size: 9pt; }

            /* 日志分组：与上方参数卡片明确分层（参考图 2/图 3 的“标题栏 + 独立内容区”） */
            QGroupBox#logGroup {
                border: 1px solid #DFE6EF; border-radius: 8px;
                margin-top: 12px; padding: 12px 10px 10px 10px; background-color: #FFFFFF;
            }
            QGroupBox#logGroup::title {
                subcontrol-origin: margin; subcontrol-position: top left;
                left: 12px; top: 1px; padding: 0 6px;
                background-color: #FFFFFF; color: #0F172A; font-weight: 700; font-size: 9.5pt;
            }
            QWidget#paramCard { background-color: transparent; }
            QScrollArea#paramScroll { background-color: transparent; border: none; }
            QScrollArea#paramScroll > QWidget > QWidget { background-color: transparent; }
            QLabel#hintLabel { color: #94A3B8; font-size: 8pt; }

            QGroupBox {
                font-weight: 600; font-size: 9pt; color: #0F172A;
                border: 1px solid #E2E8F0; border-radius: 6px;
                margin-top: 8px; padding: 10px 6px 4px 6px; background-color: #FFFFFF;
            }
            QGroupBox::title {
                subcontrol-origin: margin; subcontrol-position: top left;
                left: 8px; top: 0px; padding: 0 4px; background-color: #FFFFFF; color: #1E293B;
            }

            QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox {
                background-color: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 4px;
                padding: 2px 6px; font-size: 9pt; color: #0F172A; min-height: 24px;
            }
            QLineEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover, QComboBox:hover { border-color: #94A3B8; }
            QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus {
                border: 1.5px solid #2563EB; background-color: #FFFFFF;
            }
            QSpinBox::up-button, QSpinBox::down-button,
            QDoubleSpinBox::up-button, QDoubleSpinBox::down-button { width: 0px; height: 0px; border: none; background: transparent; }

            QPushButton {
                background-color: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 4px;
                color: #1E293B; padding: 3px 10px; font-size: 9pt; font-weight: 500; min-height: 24px;
            }
            QPushButton:hover { background-color: #F1F5F9; border-color: #94A3B8; color: #0F172A; }
            QPushButton:pressed { background-color: #E2E8F0; }
            QPushButton:disabled { background-color: #F8FAFC; border-color: #E2E8F0; color: #94A3B8; }

            QPushButton#primaryButton {
                background-color: #2563EB; border: 1px solid #1D4ED8; color: #FFFFFF; font-weight: 600;
            }
            QPushButton#primaryButton:hover { background-color: #1D4ED8; }
            QPushButton#primaryButton:pressed { background-color: #1E40AF; }
            QPushButton#accentButton {
                background-color: #EFF6FF; border: 1px solid #BFDBFE; color: #1D4ED8; font-weight: 600;
            }
            QPushButton#accentButton:hover { background-color: #DBEAFE; border-color: #93C5FD; }
            QPushButton#dangerButton {
                background-color: #FFF1F2; border: 1px solid #FECDD3; color: #E11D48; font-weight: 600;
            }
            QPushButton#dangerButton:hover { background-color: #FFE4E6; border-color: #FDA4AF; color: #BE123C; }

            QLabel#badgeLabel {
                background-color: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 4px;
                padding: 2px 6px; font-size: 8.5pt; font-weight: 500; color: #334155;
            }
            QLabel#badgeLabel[state="on"] { background-color: #ECFDF5; border-color: #A7F3D0; color: #047857; }
            QLabel#badgeLabel[state="off"] { background-color: #F1F5F9; border-color: #E2E8F0; color: #64748B; }
            QLabel#badgeLabel[state="warn"] { background-color: #FFFBEB; border-color: #FDE68A; color: #B45309; }
            QLabel#badgeLabel[state="err"]  { background-color: #FEF2F2; border-color: #FECACA; color: #B91C1C; }

            QCheckBox { color: #1E293B; font-size: 9pt; font-weight: 500; spacing: 4px; }

            QPlainTextEdit#logTextEdit {
                background-color: #0F172A; color: #E2E8F0; border: 1px solid #1E293B; border-radius: 4px;
                font-family: 'Consolas', 'Cascadia Code', 'Courier New', monospace;
                font-size: 8.5pt; padding: 4px; selection-background-color: #334155; selection-color: #F8FAFC;
            }

            QScrollBar:vertical { border: none; background-color: #F8FAFC; width: 6px; margin: 0; border-radius: 3px; }
            QScrollBar::handle:vertical { background-color: #CBD5E1; min-height: 20px; border-radius: 3px; }
            QScrollBar::handle:vertical:hover { background-color: #94A3B8; }
            QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
            QScrollBar:horizontal { border: none; background-color: #F8FAFC; height: 6px; margin: 0; border-radius: 3px; }
            QScrollBar::handle:horizontal { background-color: #CBD5E1; min-width: 20px; border-radius: 3px; }
            QScrollBar::handle:horizontal:hover { background-color: #94A3B8; }
            QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }

            QToolTip {
                background-color: #0F172A; color: #F8FAFC; border: 1px solid #334155;
                border-radius: 4px; padding: 3px 6px; font-size: 8.5pt;
            }
        )");
    }
};
