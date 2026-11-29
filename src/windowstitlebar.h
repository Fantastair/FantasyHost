#pragma once

#include <QRect>
#include <QtGui/qwindowdefs.h>
#include <memory>

struct IInspectable;

class WindowsTitleBar {
public:
    struct Metrics { int height; int leftInset; int rightInset; };

    static std::unique_ptr<WindowsTitleBar> create(WId window);
    ~WindowsTitleBar();

    Metrics updateLayout();
    void setTheme(bool dark);
    void setDragRegions(const QRect &left, const QRect &right);

private:
    struct HeightAdjustment;

    WindowsTitleBar(WId window, IInspectable *titleBar);
    IInspectable *const titleBar;
    std::unique_ptr<HeightAdjustment> heightAdjustment;
};
