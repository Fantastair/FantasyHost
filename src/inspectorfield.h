#pragma once

#include <QComboBox>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <QWheelEvent>
#include <QWidget>

// Scrolling through a long inspector must not change a port layout under the pointer.
template<class Editor>
class InspectorField : public Editor {
public:
    explicit InspectorField(QWidget *parent) : Editor(parent) { this->setFocusPolicy(Qt::StrongFocus); }

protected:
    void wheelEvent(QWheelEvent *event) override
    {
        if (this->hasFocus())
            Editor::wheelEvent(event);
        else
            event->ignore();
    }
};

class WorkspaceComboBox : public InspectorField<QComboBox> {
public:
    explicit WorkspaceComboBox(QWidget *parent) : InspectorField(parent)
    {
        setProperty("workspaceChevron", true);
        setSizeAdjustPolicy(AdjustToMinimumContentsLengthWithIcon);
        setMinimumContentsLength(7);
        connect(this, &QComboBox::currentTextChanged, this, [this](const QString &text) {
            setToolTip(accessibleName().isEmpty() ? text : accessibleName() + " · " + text);
        });
    }

    QSize sizeHint() const override
    {
        QSize size = QComboBox::sizeHint();
        if (sizeAdjustPolicy() == AdjustToContents) {
            // Table columns need enough space for both the widest option and the styled arrow.
            QStyleOptionComboBox option;
            initStyleOption(&option);
            option.rect.setSize(size);
            const QRect field = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
            int width = 0;
            for (int i = 0; i < count(); ++i)
                width = qMax(width, option.fontMetrics.horizontalAdvance(itemText(i)));
            size.rwidth() += qMax(0, width + 6 - field.width());
        }
        return size;
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionComboBox option;
        initStyleOption(&option);
        const QRect arrow = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        QStylePainter painter(this);
        // Keep the native hit target and label layout while drawing our own indicator.
        option.subControls = QStyle::SC_ComboBoxFrame;
        painter.drawComplexControl(QStyle::CC_ComboBox, option);
        if (!option.editable) {
            const QRect field = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
            option.currentText = fontMetrics().elidedText(option.currentText, Qt::ElideRight, field.width() - 4);
        }
        painter.drawControl(QStyle::CE_ComboBoxLabel, option);

        const QPointF center = QRectF(arrow).center();
        const qreal direction = (option.state & QStyle::State_On) ? -1 : 1;
        const QColor color = option.palette.color(isEnabled() ? QPalette::PlaceholderText : QPalette::ButtonText);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF{center + QPointF(-4, -2 * direction), center + QPointF(0, 2 * direction),
                                      center + QPointF(4, -2 * direction)});
    }
};
