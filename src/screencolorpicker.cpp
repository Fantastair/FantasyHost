#include "screencolorpicker.h"

#include <QApplication>
#include <QCursor>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QWidget>
#include <algorithm>
#include <memory>
#include <vector>

namespace {
constexpr QSize previewSize(171, 150);

class ScreenPickerOverlay final : public QWidget {
public:
    ScreenPickerOverlay(QWidget *owner, QScreen *screen, QImage image, std::function<void(const QColor &)> finish)
        : QWidget(owner, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
          screenshot(std::move(image)), complete(std::move(finish))
    {
        setObjectName("screenColorPicker");
        setWindowTitle("屏幕取色");
        setScreen(screen);
        setGeometry(screen->geometry());
        setCursor(Qt::CrossCursor);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_OpaquePaintEvent);
    }

    void movePreview(QPointF point)
    {
        update(previewRect(pointer).adjusted(-2, -2, 2, 2));
        pointer = point;
        update(previewRect(pointer).adjusted(-2, -2, 2, 2));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.drawImage(rect(), screenshot);
        const QRect panel = previewRect(pointer);
        if (panel.isEmpty())
            return;

        constexpr int side = 9;
        constexpr int cell = 11;
        const QPoint corner = panel.topLeft();
        const QPoint center = pixelAt(pointer);
        const QColor selected = screenshot.pixelColor(center);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor("#535D70")));
        painter.setBrush(QColor("#212632"));
        painter.drawRoundedRect(panel, 7, 7);
        painter.setRenderHint(QPainter::Antialiasing, false);
        const QPoint grid = corner + QPoint((previewSize.width() - side * cell) / 2, 8);
        for (int y = 0; y < side; ++y) {
            for (int x = 0; x < side; ++x) {
                const QPoint source(std::clamp(center.x() + x - side / 2, 0, screenshot.width() - 1),
                                    std::clamp(center.y() + y - side / 2, 0, screenshot.height() - 1));
                painter.fillRect(QRect(grid + QPoint(x * cell, y * cell), QSize(cell, cell)), screenshot.pixelColor(source));
            }
        }
        const QPoint middle = grid + QPoint((side / 2) * cell, (side / 2) * cell);
        painter.setPen(Qt::black);
        painter.drawRect(QRect(middle - QPoint(1, 1), QSize(cell + 1, cell + 1)));
        painter.setPen(Qt::white);
        painter.drawRect(QRect(middle, QSize(cell - 1, cell - 1)));
        painter.fillRect(QRect(corner + QPoint(14, 115), QSize(18, 15)), selected);
        painter.drawText(QRect(corner + QPoint(41, 112), QSize(110, 19)), Qt::AlignVCenter, selected.name().toUpper());
        painter.drawText(QRect(corner + QPoint(8, 132), QSize(155, 14)), Qt::AlignCenter, QStringLiteral("单击取色 · Esc 取消"));
    }

    void mouseMoveEvent(QMouseEvent *event) override { movePreview(event->position()); }
    void leaveEvent(QEvent *) override { movePreview({-1, -1}); }
    void mousePressEvent(QMouseEvent *event) override { event->accept(); }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && QRectF(rect()).contains(event->position()))
            complete(screenshot.pixelColor(pixelAt(event->position())));
        else if (event->button() == Qt::RightButton)
            complete({});
        event->accept();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape) {
            complete({});
            event->accept();
        } else {
            QWidget::keyPressEvent(event);
        }
    }

    void closeEvent(QCloseEvent *) override { complete({}); }

private:
    QRect previewRect(QPointF position) const
    {
        if (!QRectF(rect()).contains(position))
            return {};
        const QPoint point = position.toPoint();
        QPoint corner = point + QPoint(21, 22);
        if (corner.x() + previewSize.width() > width())
            corner.setX(point.x() - previewSize.width() - 21);
        if (corner.y() + previewSize.height() > height())
            corner.setY(point.y() - previewSize.height() - 22);
        return {QPoint(std::max(0, corner.x()), std::max(0, corner.y())), previewSize};
    }

    QPoint pixelAt(QPointF point) const
    {
        return {std::clamp(int(point.x() * screenshot.width() / width()), 0, screenshot.width() - 1),
                std::clamp(int(point.y() * screenshot.height() / height()), 0, screenshot.height() - 1)};
    }

    QImage screenshot;
    std::function<void(const QColor &)> complete;
    QPointF pointer{-1, -1};
};

class ScreenPickerSession final : public QObject {
public:
    ScreenPickerSession(QWidget *owner, std::function<void(const QColor &)> onPicked)
        : QObject(owner), picked(std::move(onPicked))
    {
        for (QScreen *screen : QGuiApplication::screens()) {
            QImage screenshot = screen->grabWindow().toImage();
            if (screenshot.isNull())
                continue;
            overlays.push_back(std::make_unique<ScreenPickerOverlay>(owner, screen, std::move(screenshot),
                [this](const QColor &color) { finish(color); }));
            connect(screen, &QScreen::geometryChanged, this, [this] { finish({}); });
        }
        connect(qApp, &QGuiApplication::screenRemoved, this, [this] { finish({}); });
    }

    bool show()
    {
        if (overlays.empty())
            return false;
        ScreenPickerOverlay *active = overlays.front().get();
        const QPoint pointer = QCursor::pos();
        for (const auto &overlay : overlays) {
            overlay->show();
            if (overlay->geometry().contains(pointer))
                active = overlay.get();
        }
        active->raise();
        active->activateWindow();
        active->setFocus(Qt::OtherFocusReason);
        active->movePreview(active->mapFromGlobal(pointer));
        return true;
    }

private:
    void finish(const QColor &color)
    {
        if (finished)
            return;
        finished = true;
        for (const auto &overlay : overlays)
            overlay->hide();
        if (color.isValid())
            picked(color);
        deleteLater();
    }

    std::vector<std::unique_ptr<ScreenPickerOverlay>> overlays;
    std::function<void(const QColor &)> picked;
    bool finished = false;
};
}

bool pickScreenColor(QWidget *owner, std::function<void(const QColor &)> onPicked)
{
    auto session = std::make_unique<ScreenPickerSession>(owner, std::move(onPicked));
    if (!session->show())
        return false;
    session.release();
    return true;
}
