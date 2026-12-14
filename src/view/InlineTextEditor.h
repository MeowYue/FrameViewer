#pragma once

#include <QGraphicsView>

class QGraphicsTextItem;

namespace fv {

// A transparent overlay with a single editable text item. Its document uses
// the same logical font and transform as a saved annotation.
class InlineTextEditor final : public QGraphicsView {
    Q_OBJECT
public:
    InlineTextEditor(QWidget *parent, const QFont &font, const QColor &color, const QString &text);
    void setPlacement(const QTransform &placement);
    void begin(QPointF point);
    QString text() const;
    QString end(bool commit);

signals:
    void finished(bool commit);
    void clickedOutside(QPointF point);

protected:
    bool event(QEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void drawBackground(QPainter *painter, const QRectF &) override;

private:
    bool canInsert(qsizetype size, int replacement = 0);
    void revealCursor();
    void positionCursor(QPointF point);
    QGraphicsTextItem *m_item{};
    bool m_active = false;
};

} // namespace fv
