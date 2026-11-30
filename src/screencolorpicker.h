#pragma once

#include <functional>

class QColor;
class QWidget;

bool pickScreenColor(QWidget *owner, std::function<void(const QColor &)> onPicked);
