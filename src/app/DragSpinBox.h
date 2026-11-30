#pragma once

#include <QLineEdit>
#include <QMouseEvent>
#include <QStyleOptionSpinBox>
#include <algorithm>
#include <cmath>

namespace fv {

// Keep native text selection, keyboard input and step buttons. A vertical drag
// starting in the numeric field adjusts the value from the original press.
template<class SpinBox>
class DragSpinBox final : public SpinBox {
public:
    DragSpinBox() {
        this->lineEdit()->installEventFilter(this);
        this->installEventFilter(this);
        this->setAccessibleDescription("按住数值上下拖动调整，或直接输入数值");
    }

protected:
    bool eventFilter(QObject *target, QEvent *event) override {
        if (event->type() == QEvent::Hide || event->type() == QEvent::WindowDeactivate ||
            event->type() == QEvent::UngrabMouse) {
            stopDrag();
        } else if (event->type() == QEvent::MouseButtonPress) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && !this->isReadOnly()) {
                stopDrag();
                if (target == this->lineEdit() || inEditField(mouse->position().toPoint())) {
                    state_ = Pending;
                    press_ = mouse->globalPosition();
                }
            }
        } else if (state_ != Idle && (event->type() == QEvent::MouseMove ||
                                      event->type() == QEvent::MouseButtonRelease)) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            const bool release = event->type() == QEvent::MouseButtonRelease;
            if ((release && mouse->button() == Qt::LeftButton) ||
                (!release && mouse->buttons().testFlag(Qt::LeftButton))) {
                updateDrag(mouse->globalPosition() - press_);
                if (release)
                    stopDrag(); // Let the editor receive the release from its original press.
                else if (state_ == Dragging)
                    return true;
            } else if (!release) {
                stopDrag();
            }
        }
        return SpinBox::eventFilter(target, event);
    }

private:
    enum { Idle, Pending, Dragging } state_ = Idle;
    QPointF press_;
    double originalValue_ = 0;
    QCursor savedCursor_;

    bool inEditField(QPoint point) const {
        QStyleOptionSpinBox option;
        this->initStyleOption(&option);
        return this->style()->subControlRect(QStyle::CC_SpinBox, &option, QStyle::SC_SpinBoxEditField, this)
            .contains(point);
    }
    void updateDrag(QPointF delta) {
        constexpr double pixelsPerStep = 6;
        if (state_ == Pending) {
            if (std::abs(delta.x()) >= pixelsPerStep && std::abs(delta.x()) >= std::abs(delta.y())) {
                state_ = Idle;
                return;
            }
            if (std::abs(delta.y()) < pixelsPerStep)
                return;
            this->interpretText();
            originalValue_ = this->value();
            savedCursor_ = this->lineEdit()->cursor();
            this->lineEdit()->setCursor(Qt::SizeVerCursor);
            this->lineEdit()->deselect();
            state_ = Dragging;
        }
        const double steps = std::trunc(-delta.y() / pixelsPerStep);
        const double next = std::clamp(originalValue_ + steps * this->singleStep(),
                                       double(this->minimum()), double(this->maximum()));
        if (this->value() != next)
            this->setValue(next);
    }
    void stopDrag() {
        if (state_ == Dragging)
            this->lineEdit()->setCursor(savedCursor_);
        state_ = Idle;
    }
};

} // namespace fv
