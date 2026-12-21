#pragma once

#include <QColor>
#include <QIcon>
#include <QPalette>

class QPainter;
class QPainterPath;
class QPen;
class QRectF;

struct ThemeColors {
    QColor surface;         // Toolbars and side panels
    QColor canvas;
    QColor card;
    QColor border;
    QColor grid;
    QColor text;
    QColor muted;
    QColor disabled;
    QColor accent;
    QColor onAccent;
    QColor accentHover;
    QColor hover;
    QColor selection;
    QColor number;
    QColor bytes;
    QColor error;
    QColor plot;
    QColor shadow;
    QColor control;
    QColor image;
};

enum class WorkspaceIcon {
    New, Open, Save, Undo, Redo, Fit, Float, Close,
    Serial, Camera, Image, Waveform, Recorder, Spectrum, Filter, Text, Control, Color, Play, Pause, Stop, File,
    Add, Settings, WebApi, Module, Template, Lock,
};

const ThemeColors &themeColors(bool dark);
QPalette themePalette(const ThemeColors &colors);
QString workspaceStyle(const ThemeColors &colors);
QIcon workspaceIcon(WorkspaceIcon symbol, const QColor &color);
void strokeCanvasCurve(QPainter &painter, const QPainterPath &path, const QPen &pen);
void paintWorkspaceIcon(QPainter &painter, WorkspaceIcon symbol, const QRectF &rect, const QColor &color);
