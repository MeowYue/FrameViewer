#include "InlineTextEditor.h"
#include "app/Annotations.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QGraphicsTextItem>
#include <QGuiApplication>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleOptionGraphicsItem>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolTip>
#include <cmath>

namespace fv {
namespace {
class TextItem final : public QGraphicsTextItem {
    void paint(QPainter *p, const QStyleOptionGraphicsItem *option, QWidget *widget) override {
        // We draw a padded focus box so the outline never covers the caret.
        auto style = *option;
        style.state &= ~QStyle::State_HasFocus;
        QGraphicsTextItem::paint(p, &style, widget);
    }
};
}

InlineTextEditor::InlineTextEditor(QWidget *parent, const QFont &font, const QColor &color, const QString &text)
    : QGraphicsView(parent) {
    setObjectName("pencilTextEditor");
    setAccessibleName("编辑画面文字");
    setAccessibleDescription("回车换行，⌘ / Ctrl + 回车完成，Esc 取消");
    setFrameShape(QFrame::NoFrame);
    setStyleSheet("QGraphicsView { background: transparent; border: 0; }");
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setAlignment(Qt::AlignLeft | Qt::AlignTop);
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(false);
    viewport()->setAutoFillBackground(false);
    viewport()->setCursor(Qt::IBeamCursor);
    setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
    setScene(new QGraphicsScene(this));
    m_item = new TextItem;
    scene()->addItem(m_item);
    m_item->setFont(font);
    m_item->setPlainText(text);
    m_item->setDefaultTextColor(color);
    m_item->setTextInteractionFlags(Qt::TextEditorInteraction);
    m_item->setTabChangesFocus(false);
    m_item->setAcceptDrops(false);
    auto *document = m_item->document();
    document->setDocumentMargin(0);
    document->setTextWidth(-1);
    connect(document, &QTextDocument::contentsChanged, this, [this, document] {
        // Catch edits originating from the native context menu.
        if (document->characterCount() - 1 > PencilSettings::maxTextLength) {
            document->undo();
            QToolTip::showText(mapToGlobal(m_item->mapToScene(QPointF()).toPoint()), "每段标注最多 4096 个字符", this);
        }
        revealCursor();
    });
    connect(document, &QTextDocument::cursorPositionChanged, this, &InlineTextEditor::revealCursor);
}

void InlineTextEditor::setPlacement(const QTransform &placement) {
    setGeometry(parentWidget()->rect());
    setSceneRect(QRectF(rect()));
    m_item->setTransform(placement);
    m_item->setPos({});
    revealCursor();
}

void InlineTextEditor::begin(QPointF point) {
    show();
    raise();
    setFocus(Qt::MouseFocusReason);
    m_item->setFocus(Qt::MouseFocusReason);
    m_active = true;
    positionCursor(point);
}

void InlineTextEditor::positionCursor(QPointF point) {
    auto cursor = m_item->textCursor();
    const auto local = m_item->mapFromScene(point);
    const int hit = m_item->document()->documentLayout()->hitTest(local, Qt::FuzzyHit);
    cursor.setPosition(hit < 0 ? m_item->document()->characterCount() - 1 : hit);
    m_item->setTextCursor(cursor);
    revealCursor();
}

void InlineTextEditor::revealCursor() {
    if (!m_active) return;
    // Keep typing visible near the viewport edges without changing the saved anchor.
    const auto caret = inputMethodQuery(Qt::ImCursorRectangle).toRectF();
    if (!caret.isValid()) return;
    const auto fit = [](qreal start, qreal end, int extent) {
        return start < 4 ? 4 - start : qMin(0., extent - 4 - end);
    };
    const QPointF shift(fit(caret.left(), caret.right(), width()), fit(caret.top(), caret.bottom(), height()));
    if (!shift.isNull()) m_item->moveBy(shift.x(), shift.y());
}

QString InlineTextEditor::text() const {
    return m_item->document()->toRawText().replace(QChar::ParagraphSeparator, u'\n')
        .replace(QChar::LineSeparator, u'\n');
}

QString InlineTextEditor::end(bool commit) {
    m_active = false;
    if (hasFocus()) {
        if (commit) QGuiApplication::inputMethod()->commit();
        else QGuiApplication::inputMethod()->reset();
    }
    const auto result = text();
    hide();
    setObjectName({});
    deleteLater();
    return result;
}

bool InlineTextEditor::event(QEvent *event) {
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (!(key->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) ||
            key->key() == Qt::Key_Enter || key->key() == Qt::Key_Return ||
            key->matches(QKeySequence::Undo) || key->matches(QKeySequence::Redo) ||
            key->matches(QKeySequence::Paste) || key->matches(QKeySequence::Cut) ||
            key->matches(QKeySequence::Copy) || key->matches(QKeySequence::SelectAll)) {
            key->accept();
            return true;
        }
    }
    return QGraphicsView::event(event);
}

bool InlineTextEditor::canInsert(qsizetype size, int replacement) {
    const auto cursor = m_item->textCursor();
    const int kept = m_item->document()->characterCount() - 1 -
                     (cursor.selectionEnd() - cursor.selectionStart()) - replacement;
    if (kept + size <= PencilSettings::maxTextLength) return true;
    QToolTip::showText(mapToGlobal(m_item->mapToScene(QPointF()).toPoint()), "每段标注最多 4096 个字符", this);
    return false;
}

void InlineTextEditor::inputMethodEvent(QInputMethodEvent *event) {
    if (canInsert(event->commitString().size(), event->replacementLength())) QGraphicsView::inputMethodEvent(event);
    else event->accept();
}

void InlineTextEditor::keyPressEvent(QKeyEvent *event) {
    const auto key = event->key();
    if (key == Qt::Key_Escape || ((key == Qt::Key_Enter || key == Qt::Key_Return) &&
                                  (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)))) {
        event->accept();
        emit finished(key != Qt::Key_Escape);
        return;
    }
    if (event->matches(QKeySequence::Paste)) {
        const auto content = QGuiApplication::clipboard()->text();
        if (!content.isEmpty() && canInsert(content.size())) {
            auto cursor = m_item->textCursor();
            cursor.insertText(content);
            m_item->setTextCursor(cursor);
        }
    } else {
        const bool typing = !(event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) &&
            !event->text().isEmpty() && (event->text().front().isPrint() || key == Qt::Key_Enter ||
                                          key == Qt::Key_Return || key == Qt::Key_Tab);
        if (!typing || canInsert(event->text().size())) QGraphicsView::keyPressEvent(event);
    }
    event->accept();
    revealCursor();
}

void InlineTextEditor::focusOutEvent(QFocusEvent *event) {
    QGraphicsView::focusOutEvent(event);
    if (m_active && event->reason() != Qt::PopupFocusReason)
        emit finished(true);
}

void InlineTextEditor::mousePressEvent(QMouseEvent *event) {
    const auto point = event->position();
    if (event->button() == Qt::LeftButton && !m_item->contains(m_item->mapFromScene(point))) {
        event->accept();
        if (m_item->sceneBoundingRect().adjusted(-5, -5, 5, 5).contains(point))
            positionCursor(point);
        else
            emit clickedOutside(point);
        return;
    }
    QGraphicsView::mousePressEvent(event);
}

void InlineTextEditor::drawBackground(QPainter *painter, const QRectF &) {
    const auto t = m_item->sceneTransform();
    const auto unit = 1 / std::hypot(t.m11(), t.m12());
    auto bounds = m_item->boundingRect();
    bounds.setWidth(qMax(bounds.width(), 12 * unit));
    const auto polygon = t.map(bounds.adjusted(-4 * unit, -2 * unit, 4 * unit, 2 * unit));
    painter->save();
    painter->setPen(QPen(QColor(255, 217, 116), 1, Qt::DashLine));
    painter->setBrush(QColor(18, 18, 22, 82));
    painter->drawPolygon(polygon);
    painter->restore();
}

} // namespace fv
